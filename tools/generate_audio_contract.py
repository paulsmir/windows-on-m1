#!/usr/bin/env python3
"""Generate the Apple-silicon audio machine tables for Windows, Mu (ACPI) and m1n1.

One source per machine: config/<machine>-audio.json.  Outputs (all inside this
repository; the mu and m1n1_windows gitlinks are integrated separately, see
docs/drivers/audio/DESIGN.md "Build and install"):

* drivers/audio/common/src/apple_audio_machines.generated.c - every machine's
  `struct aa_machine` (SoC data, MMIO, routing, parts, protection parameters);
* drivers/audio/acpi/<MACHINE>AppleAudio.asl.inc - the ACPI device per machine;
* drivers/audio/acpi/<MACHINE>AppleAudioAmpBus.asl.inc - the same device plus the optional
  amplifier I2C range (P1), only for machines whose contract has mmio.amp_i2c;
* drivers/audio/acpi/<MACHINE>AppleAudioSpeakerPrereq.asl.inc - the same device plus both
  optional ranges, amplifier I2C (P1) and the SDZ guard page (P2), for machines with both;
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
# Optional roles after the six required ones (aa_mmio_role AA_MMIO_AMP_I2C = 6).  They are kept
# out of MMIO_ORDER on purpose: the six required ranges are what the m1n1 A1 platform check
# compares (HV_AUDIO_MMIO_COUNT) and what the installed driver demands in _CRS, so an optional
# role can neither refuse the headphone platform nor change the default ACPI table.  amp_i2c
# appears only in the AmpBus / SpeakerPrereq ACPI variants and in the m1n1 APPLE_AUDIO_AMP_BUS check.
# sdz_guard (P2) is synthetic: the m1n1 EL2 guard page at an IPA outside /arm-io (HV_SDZG_IPA /
# HV_SDZG_SIZE in m1n1 src/hv_apple_audio_guard.h), so it has no ADT node: one 4 KiB page on a
# 16 KiB aligned base (alone in its stage-2 granule) instead of the 16 KiB block rule.
OPTIONAL_MMIO_ORDER = ["amp_i2c", "sdz_guard"]
SYNTHETIC_PAGE = 0x1000
# ACPI variants: file suffix -> the optional roles they add (in _CRS order after the six).
ASL_VARIANTS = {"": (), "AmpBus": ("amp_i2c",), "SpeakerPrereq": ("amp_i2c", "sdz_guard")}
IRQ_ORDER = ["admac", "codec_i2c"]
CODECS = {"cs42l83": "AA_CODEC_CS42L83"}
AMPS = {"tas2770": "AA_AMP_TAS2770"}
DARTS = {"t8020": "AA_DART_GEN1"}
# Per amp family: amp gain register -> dBV (datasheet TLV), part maximum step.
AMP_GAIN = {"tas2770": (11.0, 0.5, 0x14)}
# The one amp capacity: AA_MAX_AMPS in drivers/audio/common/include/apple_audio_machine.h (contract test).
MAX_AMPS = 2
STAGE_H = ROOT / "drivers" / "audio" / "common" / "include" / "speaker_stage.h"


def max_amps():
    return MAX_AMPS


def stage_s_cdb():
    """S, the compile-time first-sound ceiling in centi-dB below full scale (speaker_stage.h AA_SPK_STAGE_S_CDB)."""
    return int(re.search(r"#define AA_SPK_STAGE_S_CDB \((-?\d+)\)", STAGE_H.read_text()).group(1))


def stage_s_worst_mw(c):
    """Power into the lowest-impedance speaker of the machine for a full-scale square at S, at the machine's
    amp gain cap: (V_fs(cap) * 10^(S/20))^2 / Z_min * 2 (a square carries twice a sine's power), in mW.
    The gate caps the gain at the same amp_gain_cap_step, so this bounds every build's output at S."""
    v = 10 ** (amp_gain_dbv(c) / 20) * 10 ** (stage_s_cdb() / 2000)
    z = min(s["z_nominal"] for s in c["speakers"]["protection"]["speakers"])
    return v * v / z * 2 * 1000


def _int(v):
    return int(v, 0) if isinstance(v, str) else int(v)


DART_PAGE = 0x4000
DART_L2_SPAN = 0x2000000  # the driver has one L2 table: 2048 pages of 16 KiB
IOVA_SLOTS_PER_WINDOW = 2  # window_bytes holds the headphone link's 4 slots; the speaker ring and the sense chunks have 4 more


def iova_span(dma):
    """Device address space of every audio buffer from iova_base on (AaRtIovaOffset, four directions)."""
    return IOVA_SLOTS_PER_WINDOW * _int(dma["window_bytes"])


def lowest_iova_base(vm_base, firmware, span):
    """The lowest window on a multiple of its own size that the OS may use and no firmware segment (base, size) reaches."""
    end = max([vm_base] + [base + size for base, size in firmware])
    return (end + span - 1) // span * span


def iova_window_problem(iova_base, span, vm_base, firmware):
    """Why the audio buffers may not lie at iova_base, or None.  vm-base is the first device address the ADT leaves to the
    OS; a coprocessor's firmware segment has its device address for every user of that DART (EXP3314)."""
    if iova_base % DART_PAGE or iova_base // DART_L2_SPAN != (iova_base + span - 1) // DART_L2_SPAN:
        return "not whole pages inside one L2 table"
    if iova_base < vm_base:
        return f"below the DART's vm-base 0x{vm_base:x}"
    for base, size in firmware:
        if iova_base < base + size and base < iova_base + span:
            return f"on the firmware segment 0x{base:x}..0x{base + size:x}"
    return None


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
    if not set(MMIO_ORDER) <= set(c["mmio"]) <= set(MMIO_ORDER + OPTIONAL_MMIO_ORDER) \
            or set(c["interrupts"]) != set(IRQ_ORDER):
        raise ValueError(f"{path}: unexpected audio resource set")
    spans = []
    for name in mmio_roles(c):
        m = c["mmio"][name]
        base, size = _int(m["base"]), _int(m["size"])
        if "adt_path" in m:
            if base % 0x4000 or size % 0x4000 or size == 0:
                raise ValueError(f"{path}: {name}: MMIO must be 16 KiB aligned")
        elif name != "sdz_guard" or not m.get("synthetic") or base % 0x4000 or size != SYNTHETIC_PAGE:
            raise ValueError(f"{path}: {name}: a role without an ADT node must be the synthetic guard page "
                             "(one 4 KiB page, 16 KiB aligned base)")
        if (name in OPTIONAL_MMIO_ORDER) != ("optional" in m):
            raise ValueError(f"{path}: {name}: only the optional roles carry 'optional'")
        spans.append((base, base + size, name))
    spans.sort()
    for (b0, e0, n0), (b1, e1, n1) in zip(spans, spans[1:]):
        if b1 < e0:  # the driver identifies each _CRS range by its exact base and size
            raise ValueError(f"{path}: MMIO roles {n0} and {n1} overlap")
    if "sdz_guard" in c["mmio"] and c["mmio"]["sdz_guard"]["optional"] != "sdz_guard":
        raise ValueError(f"{path}: sdz_guard belongs to the sdz_guard option")
    if "amp_i2c" in c["mmio"]:
        amp_bus_amp(c, path)
    vints = [c["interrupts"][n]["guest_vintid"] for n in IRQ_ORDER]
    if len(set(vints)) != len(vints) or any(v < 32 or v > 1019 for v in vints):
        raise ValueError(f"{path}: guest vINTIDs must be unique SPIs")
    init = c["m1n1_platform_init"]
    guard = init.get("sta_guard_ps")
    if not guard or not init.get("sta_guard_source") or not set(guard) <= set(init["power_domains"]) \
            or any(_int(v) % 4 for v in guard.values()):
        raise ValueError(f"{path}: sta_guard_ps names PMGR words of domains m1n1 powers (with sta_guard_source)")
    dma = c["dma"]
    if not dma["dart_firmware"] or not dma["dart_firmware_source"]:
        raise ValueError(f"{path}: dma.dart_firmware lists the firmware segments of the DART's users (with its source)")
    problem = iova_window_problem(_int(dma["iova_base"]), iova_span(dma), _int(dma["dart_vm_base"]),
                                  [(_int(s["base"]), _int(s["size"])) for s in dma["dart_firmware"]])
    if problem:
        raise ValueError(f"{path}: the audio window at {dma['iova_base']} lies {problem}")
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
    if not 1 <= len(spk["amps"]) <= MAX_AMPS or not spk.get("amp_slots_source"):
        raise ValueError(f"{path}: 1-{MAX_AMPS} amplifiers with a slot source note")
    seen = set()
    for a in spk["amps"]:
        if not (0 <= a["rx_slot"] <= 15 and 0 <= a["vmon_slot"] <= 63 and 0 <= a["imon_slot"] <= 63) \
                or a["vmon_slot"] == a["imon_slot"]:
            raise ValueError(f"{path}: amp {a['name']} slots out of range")
        role, addr = amp_i2c_role(c, a, path), _int(a["addr"])
        if not 0x08 <= addr <= 0x77:
            raise ValueError(f"{path}: amp {a['name']} address is not a 7-bit device address")
        if role == "codec_i2c" and addr == _int(hp["codec_i2c_addr"]):
            raise ValueError(f"{path}: amp {a['name']} has the codec's address on the codec's bus")
        if role and (role, addr) in seen:
            raise ValueError(f"{path}: two amps at one address")
        # each amp bus's speed is a machine fact (review track A item 5); a shared controller has one speed
        if not 10000 <= a.get("i2c_bus_hz", 0) <= 1000000 or not spk.get("amp_i2c_hz_source"):
            raise ValueError(f"{path}: amp {a['name']} needs i2c_bus_hz (10 kHz..1 MHz) and amp_i2c_hz_source")
        if role == "codec_i2c" and a["i2c_bus_hz"] != hp["i2c_bus_hz"]:
            raise ValueError(f"{path}: amp {a['name']} shares the codec's controller: its speed is the codec's")
        seen.add((role, addr))
    # ADMAC TX channels by the SoC's channel rule (both links play from their FE cluster's TXA)
    if hp["admac_tx_channel"] != admac_channel(hp["fe_cluster"], "txa"):
        raise ValueError(f"{path}: headphone admac_tx_channel breaks admac_channel_rule")
    if spk["admac_tx_channel"] != admac_channel(spk["fe_cluster"], "txa"):
        raise ValueError(f"{path}: speakers admac_tx_channel must be 4*fe_cluster + 0 (TXA)")
    # Sense (stage 1): a capture FE of its own, a clock consumer of the speaker ports, on RXB (mca.c
    # USE_RXB_FOR_CAPTURE) -> rx<cluster>b; its 16 x 16-bit slots fill the speaker link's BCLK.
    sense_fe = spk["sense_fe_cluster"]
    if sense_fe in (hp["fe_cluster"], spk["fe_cluster"]) or not 0 <= sense_fe < c["soc"]["mca_nclusters"]:
        raise ValueError(f"{path}: speakers.sense_fe_cluster must be a cluster of its own")
    if spk["sense_admac_rx_channel"] != admac_channel(sense_fe, "rxb"):
        raise ValueError(f"{path}: speakers.sense_admac_rx_channel must be 4*sense_fe_cluster + 3 (RXB)")
    if spk["sense_slots"] * spk["sense_slot_width"] != spk["bclk_ratio"] or spk["sense_slot_width"] != 16 \
            or not spk.get("sense_source"):
        raise ValueError(f"{path}: sense slots x 16-bit width must fill the speaker BCLK ratio (with sense_source)")
    prot = spk["protection"]
    if len(prot["speakers"]) != len(spk["amps"]):
        raise ValueError(f"{path}: one protection entry per amplifier")
    # S (compile-time, speaker_stage.h) at this machine's gain cap and impedance (review track A item 6)
    if not spk.get("stage_s_source") or not 0 < spk["stage_s_max_mw"] <= 100:
        raise ValueError(f"{path}: speakers.stage_s_max_mw (mW, with stage_s_source) bounds the first-sound stage")
    if stage_s_worst_mw(c) > spk["stage_s_max_mw"]:
        raise ValueError(f"{path}: a full-scale square at S at amp_gain_cap_step is {stage_s_worst_mw(c):.1f} mW, "
                         f"above stage_s_max_mw {spk['stage_s_max_mw']}")
    return c


ADMAC_DIRECTIONS = {"txa": 0, "rxa": 1, "txb": 2, "rxb": 3}


AMP_I2C_ROLES = {"amp_i2c": "AA_MMIO_AMP_I2C", "codec_i2c": "AA_MMIO_CODEC_I2C", None: "AA_MMIO_MAX"}


def amp_i2c_role(c, amp, path="contract"):
    """The MMIO role of the I2C controller an amplifier sits on: the amp_i2c or codec_i2c range whose ADT
    path ends in the amp's i2c_bus (F3: the adapter addresses each amp only through this)."""
    for role in ("amp_i2c", "codec_i2c"):
        m = c["mmio"].get(role)
        if m and m.get("adt_path", "").rsplit("/", 1)[-1] == amp["i2c_bus"]:
            return role
    if "amp_i2c" not in c["mmio"] and amp["i2c_bus"] != c["mmio"]["codec_i2c"]["adt_path"].rsplit("/", 1)[-1]:
        return None  # its bus is the optional amp_i2c range, absent from this contract: unreachable
    raise ValueError(f"{path}: amp {amp['name']} bus {amp['i2c_bus']} is not an I2C controller of the contract")


def admac_channel(cluster, direction):
    """soc.admac_channel_rule: 4*cluster + {0 txa, 1 rxa, 2 txb, 3 rxb} (t8103.dtsi dma-names)."""
    return 4 * cluster + ADMAC_DIRECTIONS[direction]


def mmio_roles(c):
    """The contract's MMIO roles in _CRS order: the six required, then the optional ones present."""
    return MMIO_ORDER + [n for n in OPTIONAL_MMIO_ORDER if n in c["mmio"]]


def amp_bus_amp(c, path="contract"):
    """The one amplifier on the amp_i2c bus (P1).  m1n1 proves it on the live ADT through the SDZ
    node (HV_APPLE_AUDIO_SDZ_ADT_NODE, a child of that bus), so the node must sit on the bus and
    the bus must carry exactly one contract amplifier."""
    m = c["mmio"]["amp_i2c"]
    if m["optional"] != "amp_bus":
        raise ValueError(f"{path}: amp_i2c belongs to the amp_bus option")
    bus = m["adt_path"].rsplit("/", 1)[-1]
    amps = [a for a in c["speakers"]["amps"] if a["i2c_bus"] == bus]
    if len(amps) != 1 or not 0 < _int(amps[0]["addr"]) < 0x80:
        raise ValueError(f"{path}: amp_i2c bus {bus} must carry exactly one amplifier (7-bit address)")
    if c["speakers"]["sdz_adt_node"].rsplit("/", 1)[0] != m["adt_path"]:
        raise ValueError(f"{path}: the SDZ amp node must be a child of the amp_i2c bus")
    return amps[0]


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
                         if n in c["mmio"] else "{0x0ull, 0x0ull}"
                         for n in MMIO_ORDER + OPTIONAL_MMIO_ORDER)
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
                f"    {{1u, {spk['fe_cluster']}u, 0x{_port_mask(spk['ports']):x}u, {spk['admac_tx_channel']}u, 0u, "
                f"{spk['bclk_ratio'] // spk['slot_width']}u, {spk['slot_width']}u, "
                f"{spk['bclk_ratio']}u, {hp['max_bclk_hz']}u}},",
                f"    {{{AMPS[spk['amp']]}, {len(spk['amps'])}u, {spk['amp_gain_cap_step']}u, {{"
                + ", ".join(f"{{{a['rx_slot']}u, {a['vmon_slot']}u, {a['imon_slot']}u, "
                            f"{AMP_I2C_ROLES[amp_i2c_role(c, a)]}, 0x{_int(a['addr']):x}u, {a['i2c_bus_hz']}u}}" for a in spk["amps"]) + "}},",
                f"    &g_prot_{mid},",
                "    0u, /* speakers_enabled: never set by the generator */",
                f"    0x{_int(c['dma']['window_bytes']):x}u,",
                f"    {{{c['dma']['dart_stream']}u, 0x{_int(c['dma']['iova_base']):x}ull, "
                f"0x{_int(c['dma']['guest_ram_identity_base']):x}ull, 0x{_int(c['dma']['guest_ram_identity_end']):x}ull, "
                f"0x{_int(c['dma']['alias_pa']):x}ull, 0x{_int(c['dma']['alias_size']):x}ull}},",
                f"    {{1u, {spk['sense_fe_cluster']}u, 0x{_port_mask(spk['ports']):x}u, 0u, "
                f"{spk['sense_admac_rx_channel']}u, {spk['sense_slots']}u, {spk['sense_slot_width']}u, "
                f"{spk['bclk_ratio']}u, {hp['max_bclk_hz']}u}}, /* sense */", "};", ""]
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
    if "amp_i2c" in c["mmio"]:
        # P1 (APPLE_AUDIO_AMP_BUS): the left amp bus, proven from the live ADT at run time.
        v["AMP_I2C_BASE"] = _int(c["mmio"]["amp_i2c"]["base"])
        v["AMP_I2C_SIZE"] = _int(c["mmio"]["amp_i2c"]["size"])
        v["AMP_I2C_ADDR"] = _int(amp_bus_amp(c)["addr"])
    lines = [f"/* Generated by tools/generate_audio_contract.py from config/{c['machine_id']}-audio.json; do not edit. */",
             f"#ifndef {guard}", f"#define {guard}", ""]
    lines += [f"#define HV_APPLE_AUDIO_{k} 0x{val:x}ULL" for k, val in v.items()]
    lines.append(f'#define HV_APPLE_AUDIO_TARGET_TYPE "{c["machine_id"].upper()}" /* ADT target-type gate */')
    # The pins above are re-proven at run time from these ADT GPIO functions (refuse otherwise).
    lines.append(f'#define HV_APPLE_AUDIO_SDZ_ADT_NODE "{c["speakers"]["sdz_adt_node"]}"')
    lines.append(f'#define HV_APPLE_AUDIO_SDZ_ADT_FUNCTION "{c["speakers"]["sdz_adt_function"]}"')
    lines.append(f'#define HV_APPLE_AUDIO_CODEC_ADT_NODE "{c["headphone"]["codec_adt_node"]}"')
    lines.append(f'#define HV_APPLE_AUDIO_CODEC_RESET_ADT_FUNCTION "{c["headphone"]["codec_reset_adt_function"]}"')
    if "amp_i2c" in c["mmio"]:
        lines.append(f'#define HV_APPLE_AUDIO_AMP_I2C_ADT_PATH "{c["mmio"]["amp_i2c"]["adt_path"]}"')
    lines += ["", f"#endif /* {guard} */", ""]
    return "\n".join(lines)


def _qword(base, size):
    return f"""            QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                NonCacheable, ReadWrite, 0x0,
                0x{base:016X}, 0x{base + size - 1:016X}, 0x0,
                0x{size:016X}, ,, , AddressRangeMemory, TypeStatic)"""


_ASL_ORDER = {
    (): "// switch, 2 ADMAC, 3 NCO, 4 codec I2C, 5 audio DART; interrupt 0 ADMAC,\n// 1 codec I2C.",
    ("amp_i2c",): "// switch, 2 ADMAC, 3 NCO, 4 codec I2C, 5 audio DART, 6 amplifier I2C\n"
                  "// (AmpBus variant, P1: mapped by AppleAudio, never accessed without the speaker\n"
                  "// build); interrupt 0 ADMAC, 1 codec I2C (the amplifier bus is polled, no IRQ).",
    ("amp_i2c", "sdz_guard"): "// switch, 2 ADMAC, 3 NCO, 4 codec I2C, 5 audio DART, 6 amplifier I2C (P1),\n"
                              "// 7 SDZ guard page (P2, m1n1 EL2 page; SpeakerPrereq variant: both mapped by\n"
                              "// AppleAudio, never accessed without the speaker build); interrupt 0 ADMAC,\n"
                              "// 1 codec I2C (the amplifier bus is polled, no IRQ).",
}


# PMGR power-state word (Linux pmgr-pwrstate.c, m1n1 pmgr.c): bits 3:0 target, 7:4 actual (0xf = on), 10 device
# disabled, 31 reset.  Powered and out of reset = 0xff under this mask; an all-ones (unmapped) read is not.
PS_MASK, PS_POWERED = 0x800004FF, 0xFF


def render_sta(c):
    """_STA of AUDI.  Default: present.  With <MACHINE>_AUDIO_STA_GUARD (Mu build flag): present only while the
    domains m1n1's audio plan powers are on, so an m1n1 without the plan gives no APPL0006 instead of a driver
    touching unpowered blocks.  Reads only; nothing here changes a power state."""
    regs = sorted((_int(v), n) for n, v in c["m1n1_platform_init"]["sta_guard_ps"].items())
    regions = "\n".join(f"""    OperationRegion (RG{i}, SystemMemory, 0x{addr:016X}, 0x04) // {name}
    Field (RG{i}, DWordAcc, NoLock, Preserve) {{ PW{i}, 32 }}""" for i, (addr, name) in enumerate(regs))
    checks = "\n".join(f"        If (LNotEqual (And (PW{i}, 0x{PS_MASK:08X}), 0x{PS_POWERED:X})) {{ Return (Zero) }}"
                       for i in range(len(regs)))
    return f"""#ifdef {c['machine_id'].upper()}_AUDIO_STA_GUARD
    // Present only while m1n1 has powered the audio blocks: PMGR target and actual state 0xF, no reset, not disabled.
{regions}
    Method (_STA, 0, Serialized)
    {{
{checks}
        Return (0x0F)
    }}
#else
    Name (_STA, 0x0F)
#endif"""


def render_asl(c, optional=()):
    """The AUDI device: the six required ranges, then the optional roles named (an ASL_VARIANTS
    entry).  0.1.12.10 and earlier demand exactly six memory ranges; a variant with optional roles
    needs a driver that accepts them (AaMachineMemAccept)."""
    optional = tuple(optional)
    if optional not in _ASL_ORDER:
        raise ValueError(f"no ACPI variant for optional roles {optional}")
    missing = [n for n in optional if n not in c["mmio"]]
    if missing:
        raise ValueError(f"ACPI variant needs mmio {missing}")
    roles = MMIO_ORDER + list(optional)
    mem = "\n".join(_qword(_int(c["mmio"][n]["base"]), _int(c["mmio"][n]["size"])) for n in roles)
    order = _ASL_ORDER[optional]
    irqs = "\n".join(
        f"""        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )
        {{
            0x{c['interrupts'][n]['guest_vintid']:08X}
        }}""" for n in IRQ_ORDER)
    props = [("contract-version", c["contract_version"]), ("stage", 1), ("speakers-enabled", 0)]
    prop_lines = ",\n".join(f'            Package () {{ "{k}", {v} }}' for k, v in props)
    return f"""// Generated by tools/generate_audio_contract.py from config/{c['machine_id']}-audio.json; do not edit.
// Resource order is part of the contract: memory 0 MCA clusters, 1 MCA
{order}
// AMID selects the driver's machine table entry (unknown id = device fails).
// _CCA Zero: the ADMAC/DART path is not cache coherent (no dma-coherent in the DT).
Device (AUDI)
{{
    Name (_HID, "{c['acpi_hid']}")
    Name (_UID, Zero)
    Name (_CCA, Zero)
{render_sta(c)}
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
        for suffix, optional in ASL_VARIANTS.items():
            if all(n in c["mmio"] for n in optional):
                rendered[ACPI_DIR / f"{c['machine_id'].upper()}AppleAudio{suffix}.asl.inc"] = render_asl(c, optional)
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
