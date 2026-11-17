#!/usr/bin/env python3
"""Generate the Apple-silicon audio machine tables for Windows, Mu (ACPI) and m1n1.

One source per machine: config/<machine>-audio.json.  Outputs (all inside this
repository; the mu and m1n1_windows gitlinks are integrated separately, see
docs/drivers/audio/DESIGN.md "Build and install"):

* drivers/audio/common/src/apple_audio_machines.generated.c - every machine's
  `struct aa_machine` (SoC data, MMIO, routing, parts, protection parameters);
* drivers/audio/acpi/<MACHINE>AppleAudio.asl.inc - the ACPI device per machine;
* drivers/audio/m1n1/hv_apple_audio_<machine>.generated.h - m1n1 constants.

Porting to a new Mac = add config/<machine>-audio.json and rerun this tool.
"""

import argparse
import json
import math
from pathlib import Path
import re
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CONFIG_DIR = ROOT / "config"
C_TABLE = ROOT / "drivers" / "audio" / "common" / "src" / "apple_audio_machines.generated.c"
ACPI_DIR = ROOT / "drivers" / "audio" / "acpi"
M1N1_DIR = ROOT / "drivers" / "audio" / "m1n1"
DSD_UUID = "daffd814-6eba-4d8c-8a91-bc9bbf4aa301"  # ACPI device properties UUID
MMIO_ORDER = ["mca_cluster", "mca_switch", "admac", "nco", "codec_i2c", "dart"]
IRQ_ORDER = ["admac", "codec_i2c"]
CODECS = {"cs42l83": "AA_CODEC_CS42L83"}
AMPS = {"tas2770": "AA_AMP_TAS2770"}
DARTS = {"t8020": "AA_DART_GEN1"}
# Per amp family: amp gain register -> dBV (datasheet TLV), part maximum step.
AMP_GAIN = {"tas2770": (11.0, 0.5, 0x14)}


def _int(v):
    return int(v, 0) if isinstance(v, str) else int(v)


def contract_paths():
    return sorted(CONFIG_DIR.glob("*-audio.json"))


def load_contract(path):
    c = json.loads(Path(path).read_text())
    mid = c.get("machine_id", "")
    if c.get("contract_version") != 1:
        raise ValueError(f"{path}: unsupported audio contract version")
    if not re.fullmatch(r"[a-z][a-z0-9]{1,15}", mid) or Path(path).name != f"{mid}-audio.json":
        raise ValueError(f"{path}: machine_id must match the file name")
    if c["acpi_hid"] != "APPL0006":
        raise ValueError(f"{path}: audio _HID must be APPL0006 (side-session HID registry)")
    if c["speakers"]["enabled"]:
        raise ValueError(f"{path}: speakers must stay disabled until the protection review (DESIGN.md 4)")
    if set(c["mmio"]) != set(MMIO_ORDER) or set(c["interrupts"]) != set(IRQ_ORDER):
        raise ValueError(f"{path}: unexpected audio resource set")
    for name in MMIO_ORDER:
        base, size = _int(c["mmio"][name]["base"]), _int(c["mmio"][name]["size"])
        if base % 0x4000 or size % 0x4000 or size == 0:
            raise ValueError(f"{path}: {name}: MMIO must be 16 KiB aligned")
    vints = [c["interrupts"][n]["guest_vintid"] for n in IRQ_ORDER]
    if len(set(vints)) != len(vints) or any(v < 32 or v > 1019 for v in vints):
        raise ValueError(f"{path}: guest vINTIDs must be unique SPIs")
    soc = c["soc"]
    if len(soc["nco_for_cluster"]) != soc["mca_nclusters"]:
        raise ValueError(f"{path}: nco_for_cluster must list every MCA cluster")
    hp, spk = c["headphone"], c["speakers"]
    if hp["codec"] not in CODECS or spk["amp"] not in AMPS:
        raise ValueError(f"{path}: no backend for codec/amp part")
    if hp["be_port"] in spk["ports"]:
        raise ValueError(f"{path}: headphone port is a speaker port")
    hp = c["headphone"]
    if not (0 < hp["hsbias_ramp_ms"] <= 1000 and 0 < hp["hsdet_timeout_ms"] <= 2000):
        raise ValueError(f"{path}: headset bias/detect timing must be set (no code default)")
    if not (-63 <= hp["hp_max_db"] <= 0) or not hp.get("hp_max_db_source"):
        raise ValueError(f"{path}: headphone ceiling hp_max_db must be -63..0 dB with a source note")
    if not hp.get("hsbias_timing_source"):
        raise ValueError(f"{path}: headset timing needs a source note (value origin or NOT FROM SOURCE reason)")
    if not 1 <= len(spk["amps"]) <= 2 or not spk.get("amp_slots_source"):
        raise ValueError(f"{path}: 1-2 amplifiers with a slot source note")
    for a in spk["amps"]:
        if not (0 <= a["rx_slot"] <= 15 and 0 <= a["vmon_slot"] <= 63 and 0 <= a["imon_slot"] <= 63) \
                or a["vmon_slot"] == a["imon_slot"]:
            raise ValueError(f"{path}: amp {a['name']} slots out of range")
    prot = spk["protection"]
    if len(prot["speakers"]) != len(spk["amps"]):
        raise ValueError(f"{path}: one protection entry per amplifier")
    return c


def amp_gain_dbv(c):
    base, step, part_max = AMP_GAIN[c["speakers"]["amp"]]
    cap = c["speakers"]["amp_gain_cap_step"]
    if cap > part_max:
        raise ValueError("amp_gain_cap_step above the part maximum")
    return base + step * cap


def min_gain_cdb(c):
    """10*log10(P_max/P_peak) in centi-dB, rounded toward more attenuation."""
    prot = c["speakers"]["protection"]
    worst = 0
    for s in prot["speakers"]:
        p_max = (s["t_limit"] - prot["t_ambient_c"]) / (s["tr_magnet"] + s["tr_coil"])
        p_peak = 10 ** (amp_gain_dbv(c) / 10) / s["z_nominal"] * 2
        worst = min(worst, math.floor(min(10 * math.log10(p_max / p_peak), 0.0) * 100))
    return worst


def _m(x):
    return int(round(x * 1000))


def _port_mask(ports):
    mask = 0
    for p in ports:
        mask |= 1 << p
    return mask


def render_c(contracts):
    out = ["/* Generated by tools/generate_audio_contract.py from config/<machine>-audio.json files; do not edit. */",
           '#include "apple_audio_machine.h"', ""]
    socs = {}
    for c in contracts:
        soc = c["soc"]
        if soc["name"] in socs:
            if socs[soc["name"]] != soc:
                raise ValueError(f"conflicting data for SoC {soc['name']}")
            continue
        socs[soc["name"]] = soc
        ncos = ", ".join(str(n) for n in soc["nco_for_cluster"])
        out += [f"static const struct aa_soc_desc g_soc_{soc['name']} = {{",
                f'    "{soc["name"]}", {soc["nco_ref_hz"]}ull, {soc["i2c_ref_hz"]}u, {soc["mca_nclusters"]}u,',
                f"    {{{ncos}}}, {soc['admac_nchannels']}u, {soc['admac_irq_index']}u, {DARTS[soc['dart_type']]},",
                "};", ""]
    for c in contracts:
        mid = c["machine_id"]
        spk, prot, hp = c["speakers"], c["speakers"]["protection"], c["headphone"]
        rows = []
        for s in prot["speakers"]:
            rows.append(f"        {{{_m(s['tr_coil'])}, {_m(s['tr_magnet'])}, {_m(s['tau_coil'])}, "
                        f"{_m(s['tau_magnet'])}, {_m(s['t_limit'])}, {_m(s['t_headroom'])}, "
                        f"{_m(s['z_nominal'])}, {_m(s['is_scale'])}, {_m(s['vs_scale'])}, "
                        f"{s['is_chan']}u, {s['vs_chan']}u}}, /* {s['name']} */")
        out += [f"/* {mid}: protection parameters - {prot['source']} */",
                f"static const struct sp_model_params g_prot_{mid} = {{",
                f"    1u, {len(prot['speakers'])}u, {prot['sense_channels']}u, {prot['sense_rate']}u,",
                f"    {_m(prot['t_ambient_c'])}, {_m(prot['t_hysteresis_c'])}, {_m(prot['t_window_c'])},",
                f"    {spk['amp_gain_cap_step']}u, {spk['amp_gain_cap_step']}u, {min_gain_cdb(c)}, "
                f"{prot['lock_timeout_ms']}u,",
                "    {", *rows, "    },", "};", ""]
        mmio = ", ".join(f"{{0x{_int(c['mmio'][n]['base']):x}ull, 0x{_int(c['mmio'][n]['size']):x}ull}}"
                         for n in MMIO_ORDER)
        vints = ", ".join(f"{c['interrupts'][n]['guest_vintid']}u" for n in IRQ_ORDER)
        out += [f"static const struct aa_machine g_machine_{mid} = {{",
                f'    "{mid}", "{c["acpi_hid"]}", {c["contract_version"]}u, &g_soc_{c["soc"]["name"]},',
                f"    {{{mmio}}},",
                f"    {{{vints}}},",
                f"    {{1u, {hp['fe_cluster']}u, 0x{_port_mask([hp['be_port']]):x}u, {hp['admac_tx_channel']}u, "
                f"{hp['admac_rx_channel']}u, {hp['slots']}u, {hp['slot_width']}u, {hp['bclk_ratio']}u, "
                f"{hp['max_bclk_hz']}u}},",
                f"    {{{CODECS[hp['codec']]}, 0x{_int(hp['codec_i2c_addr']):x}u, {hp['i2c_bus_hz']}u, "
                f"{hp['jack_poll_ms']}u, {hp['codec_ts_inv']}u, {hp['hsbias_ramp_ms']}u, {hp['hsdet_timeout_ms']}u, {hp['hp_max_db']}}},",
                f"    {{1u, {spk['fe_cluster']}u, 0x{_port_mask(spk['ports']):x}u, 0u, 0u, "
                f"{spk['bclk_ratio'] // spk['slot_width']}u, {spk['slot_width']}u, "
                f"{spk['bclk_ratio']}u, {hp['max_bclk_hz']}u}},",
                f"    {{{AMPS[spk['amp']]}, {len(spk['amps'])}u, {spk['amp_gain_cap_step']}u, {{"
                + ", ".join(f"{{{a['rx_slot']}u, {a['vmon_slot']}u, {a['imon_slot']}u}}" for a in spk["amps"]) + "}},",
                f"    &g_prot_{mid},",
                "    0u, /* speakers_enabled: never set by the generator */",
                f"    0x{_int(c['dma']['window_bytes']):x}u,",
                f"    {{{c['dma']['dart_stream']}u, 0x{_int(c['dma']['iova_base']):x}ull, "
                f"0x{_int(c['dma']['guest_ram_identity_base']):x}ull, 0x{_int(c['dma']['guest_ram_identity_end']):x}ull, "
                f"0x{_int(c['dma']['alias_pa']):x}ull, 0x{_int(c['dma']['alias_size']):x}ull}},", "};", ""]
    names = ", ".join(f"&g_machine_{c['machine_id']}" for c in contracts)
    out += [f"const struct aa_machine *const g_aa_machines[] = {{{names}}};",
            f"const uint32_t g_aa_machine_count = {len(contracts)}u;", ""]
    return "\n".join(out)


def render_m1n1(c):
    guard = f"HV_APPLE_AUDIO_{c['machine_id'].upper()}_GENERATED_H"
    v = {"CONTRACT_VERSION": c["contract_version"]}
    for name in MMIO_ORDER:
        v[f"{name.upper()}_BASE"] = _int(c["mmio"][name]["base"])
        v[f"{name.upper()}_SIZE"] = _int(c["mmio"][name]["size"])
    for name in IRQ_ORDER:
        v[f"{name.upper()}_AIC_IRQ"] = c["interrupts"][name]["aic"]
        v[f"{name.upper()}_GUEST_VINTID"] = c["interrupts"][name]["guest_vintid"]
    v["SPEAKER_SDZ_AP_GPIO"] = c["speakers"]["sdz_ap_gpio"]
    v["CODEC_RESET_NUB_GPIO"] = c["headphone"]["codec_reset_nub_gpio"]
    v["DMA_DART_STREAM"] = c["dma"]["dart_stream"]
    v["DMA_WINDOW_BYTES"] = _int(c["dma"]["window_bytes"])
    lines = [f"/* Generated by tools/generate_audio_contract.py from config/{c['machine_id']}-audio.json; do not edit. */",
             f"#ifndef {guard}", f"#define {guard}", ""]
    lines += [f"#define HV_APPLE_AUDIO_{k} 0x{val:x}ULL" for k, val in v.items()]
    lines.append(f'#define HV_APPLE_AUDIO_TARGET_TYPE "{c["machine_id"].upper()}" /* ADT target-type gate */')
    # The pins above are re-proven at run time from these ADT GPIO functions (refuse otherwise).
    lines.append(f'#define HV_APPLE_AUDIO_SDZ_ADT_NODE "{c["speakers"]["sdz_adt_node"]}"')
    lines.append(f'#define HV_APPLE_AUDIO_SDZ_ADT_FUNCTION "{c["speakers"]["sdz_adt_function"]}"')
    lines.append(f'#define HV_APPLE_AUDIO_CODEC_ADT_NODE "{c["headphone"]["codec_adt_node"]}"')
    lines.append(f'#define HV_APPLE_AUDIO_CODEC_RESET_ADT_FUNCTION "{c["headphone"]["codec_reset_adt_function"]}"')
    lines += ["", f"#endif /* {guard} */", ""]
    return "\n".join(lines)


def _qword(base, size):
    return f"""            QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                NonCacheable, ReadWrite, 0x0,
                0x{base:016X}, 0x{base + size - 1:016X}, 0x0,
                0x{size:016X}, ,, , AddressRangeMemory, TypeStatic)"""


def render_asl(c):
    mem = "\n".join(_qword(_int(c["mmio"][n]["base"]), _int(c["mmio"][n]["size"])) for n in MMIO_ORDER)
    irqs = "\n".join(
        f"""        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
        {{
            0x{c['interrupts'][n]['guest_vintid']:08X}
        }}""" for n in IRQ_ORDER)
    props = [("contract-version", c["contract_version"]), ("stage", 1), ("speakers-enabled", 0)]
    prop_lines = ",\n".join(f'            Package () {{ "{k}", {v} }}' for k, v in props)
    return f"""// Generated by tools/generate_audio_contract.py from config/{c['machine_id']}-audio.json; do not edit.
// Resource order is part of the contract: memory 0 MCA clusters, 1 MCA
// switch, 2 ADMAC, 3 NCO, 4 codec I2C, 5 audio DART; interrupt 0 ADMAC,
// 1 codec I2C.
// AMID selects the driver's machine table entry (unknown id = device fails).
// _CCA Zero: the ADMAC/DART path is not cache coherent (no dma-coherent in the DT).
Device (AUDI)
{{
    Name (_HID, "{c['acpi_hid']}")
    Name (_UID, Zero)
    Name (_CCA, Zero)
    Name (_STA, 0x0F)
    Name (AMID, "{c['machine_id']}")
    Name (_CRS, ResourceTemplate ()
    {{
{mem}
{irqs}
    }})
    Name (_DSD, Package ()
    {{
        ToUUID ("{DSD_UUID}"),
        Package ()
        {{
{prop_lines}
        }}
    }})
}}
"""


def outputs():
    contracts = [load_contract(p) for p in contract_paths()]
    if not contracts:
        raise ValueError("no config/*-audio.json")
    rendered = {C_TABLE: render_c(contracts)}
    for c in contracts:
        rendered[ACPI_DIR / f"{c['machine_id'].upper()}AppleAudio.asl.inc"] = render_asl(c)
        rendered[M1N1_DIR / f"hv_apple_audio_{c['machine_id']}.generated.h"] = render_m1n1(c)
    return contracts, rendered


def _atomic_write(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile("w", dir=path.parent, delete=False) as handle:
        handle.write(content)
        temp = Path(handle.name)
    temp.replace(path)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    _, rendered = outputs()
    stale = [str(p.relative_to(ROOT)) for p, text in rendered.items() if not p.exists() or p.read_text() != text]
    if args.check:
        if stale:
            parser.error("generated audio contract is stale: " + ", ".join(stale))
        return
    for path, text in rendered.items():
        if not path.exists() or path.read_text() != text:
            _atomic_write(path, text)


if __name__ == "__main__":
    main()
