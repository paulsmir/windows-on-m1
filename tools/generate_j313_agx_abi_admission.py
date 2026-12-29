#!/usr/bin/env python3
"""Generate the synthetic-only J313 Full Graphics ABI admission contract."""

import argparse
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import re

try:
    from tools.generate_j313_agx_g2_contract import (
        G2ContractError,
        load_g2_contract,
    )
except ModuleNotFoundError:
    from generate_j313_agx_g2_contract import G2ContractError, load_g2_contract


ROOT = Path(__file__).resolve().parents[1]
CONTRACT_PATH = ROOT / "config" / "j313-agx-abi-admission.json"
G2_PATH = ROOT / "config" / "j313-agx-g2.json"
WINDOWS_HEADER = (
    ROOT
    / "drivers"
    / "apple-agx"
    / "render-admission"
    / "include"
    / "j313_agx_abi_admission.generated.h"
)
M1N1_HEADER = ROOT / "m1n1_windows" / "src" / "hv_agx_abi_admission.generated.h"
MU_ROOT = ROOT / "mu"
MU_PACKAGE = Path("Platform") / "MacBookAirMid2020Pkg"
MU_DSC = MU_PACKAGE / "MacBookAirMid2020.dsc"
MU_ASL_INCLUDE = MU_PACKAGE / "AcpiTables" / "J313AppleAgxAbiAdmission.asl.inc"
ASL_INCLUDE = MU_ROOT / MU_ASL_INCLUDE
OUTPUTS = {
    WINDOWS_HEADER: "windows",
    M1N1_HEADER: "m1n1",
    ASL_INCLUDE: "asl",
}

TOP_KEYS = {
    "contract_version",
    "platform",
    "acpi_hid",
    "source_g2_sha256",
    "synthetic_scanout_interrupt",
    "asc_mailbox_recv_interrupt",
}
INTERRUPT_KEYS = {"guest", "trigger", "polarity", "sharing"}
# IRQ-completion step 1 (KMD-IRQ-COMPLETION.md): the ASC mailbox
# recv-not-empty line (t8103.dtsi agx_mbox interrupt 3 = AIC 578), exposed to
# the guest only when the Mu build defines AGX_MAILBOX_IRQ.
MAILBOX_KEYS = {"physical", "trigger", "polarity", "sharing", "build_flag"}
MAILBOX_BUILD_FLAG = "AGX_MAILBOX_IRQ"
EXACT_SYNTHETIC_GUEST_INTID = 889
RESERVED_GUEST_INTIDS = {64, 865}


class AdmissionContractError(ValueError):
    """The candidate-only admission contract is malformed."""


@dataclass(frozen=True)
class AdmissionContract:
    contract_version: int
    platform: str
    acpi_hid: str
    source_g2_sha256: str
    memory_resources: tuple[tuple[str, int, int], ...]
    physical_guest_interrupts: tuple[int, ...]
    synthetic_scanout_guest_interrupt: int
    mailbox_recv_physical_interrupt: int
    mailbox_recv_guest_interrupt: int


def _exact(value, keys, where):
    if not isinstance(value, dict) or set(value) != set(keys):
        raise AdmissionContractError(
            f"{where} keys must be exactly {sorted(keys)}"
        )


def load_admission_contract(contract_path=CONTRACT_PATH, g2_path=G2_PATH):
    contract_path = Path(contract_path)
    g2_path = Path(g2_path)
    try:
        data = json.loads(contract_path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        raise AdmissionContractError(str(exc)) from exc
    _exact(data, TOP_KEYS, "admission contract")
    if data["contract_version"] != 1:
        raise AdmissionContractError("contract_version must be 1")
    if data["platform"] != "J313" or data["acpi_hid"] != "APPL0002":
        raise AdmissionContractError("platform/HID identity mismatch")

    expected_source = hashlib.sha256(g2_path.read_bytes()).hexdigest()
    if data["source_g2_sha256"] != expected_source:
        raise AdmissionContractError("source G2 SHA-256 mismatch")
    try:
        g2 = load_g2_contract(g2_path)
    except G2ContractError as exc:
        raise AdmissionContractError(str(exc)) from exc

    interrupt = data["synthetic_scanout_interrupt"]
    _exact(interrupt, INTERRUPT_KEYS, "synthetic_scanout_interrupt")
    if interrupt != {
        "guest": EXACT_SYNTHETIC_GUEST_INTID,
        "trigger": "edge",
        "polarity": "active_high",
        "sharing": "exclusive",
    }:
        raise AdmissionContractError("synthetic scanout interrupt mismatch")
    physical_guests = tuple(route.guest for route in g2.interrupt_routes)
    mailbox = data["asc_mailbox_recv_interrupt"]
    _exact(mailbox, MAILBOX_KEYS, "asc_mailbox_recv_interrupt")
    if mailbox["trigger"] != "level" or mailbox["polarity"] != "active_high" \
            or mailbox["sharing"] != "exclusive" \
            or mailbox["build_flag"] != MAILBOX_BUILD_FLAG:
        raise AdmissionContractError("asc mailbox interrupt mismatch")
    mailbox_routes = [route for route in g2.interrupt_routes
                      if route.physical == mailbox["physical"]]
    if len(mailbox_routes) != 1:
        raise AdmissionContractError("asc mailbox interrupt is not a routed G2 line")
    mailbox_guest = mailbox_routes[0].guest
    if (
        EXACT_SYNTHETIC_GUEST_INTID in physical_guests
        or EXACT_SYNTHETIC_GUEST_INTID in RESERVED_GUEST_INTIDS
    ):
        raise AdmissionContractError("synthetic scanout interrupt collides")

    # Admission retains the firmware handoff resource used by the accepted
    # R110 profile. G2 enumeration itself exposes only sgx_mmio and gpu.
    # Read the handoff from the G1 contract already authenticated by G2.
    try:
        from tools.agx_contract import load_contract
    except ModuleNotFoundError:
        from agx_contract import load_contract
    handoff = load_contract(ROOT / "config/j313-agx.json").regions["handoff"]
    memory = g2.acpi_mmio + (("handoff", handoff.base, handoff.size),) + g2.synthetic_mmio
    expected_memory = (
        ("sgx_mmio", 0x204000000, 0x4000000),
        ("gpu", 0x9FFFB8000, 0x4000),
        ("handoff", 0x9FFF70000, 0x4000),
        ("power_broker", 0x300000000, 0x1000),
    )
    if memory != expected_memory:
        raise AdmissionContractError("candidate memory geometry mismatch")
    return AdmissionContract(
        contract_version=1,
        platform="J313",
        acpi_hid="APPL0002",
        source_g2_sha256=expected_source,
        memory_resources=memory,
        physical_guest_interrupts=physical_guests,
        synthetic_scanout_guest_interrupt=EXACT_SYNTHETIC_GUEST_INTID,
        mailbox_recv_physical_interrupt=mailbox["physical"],
        mailbox_recv_guest_interrupt=mailbox_guest,
    )


def _render_header(contract, prefix, guard, mailbox=False):
    lines = [
        "/* Generated by tools/generate_j313_agx_abi_admission.py; do not edit. */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        f'#define {prefix}_PROFILE_IDENTITY "agx-abi-admission"',
        f'#define {prefix}_SOURCE_G2_SHA256 "{contract.source_g2_sha256}"',
        f"#define {prefix}_CONTRACT_VERSION 1u",
        f"#define {prefix}_SYNTHETIC_SCANOUT_GUEST_INTID 889u",
        f"#define {prefix}_SCANOUT_IRQ_STATUS_OFFSET 0x414u",
        f"#define {prefix}_SCANOUT_IRQ_ENABLE_OFFSET 0x418u",
        f"#define {prefix}_SCANOUT_IRQ_MASK 0x3u",
    ]
    if mailbox:
        lines.extend([
            f"#define {prefix}_MAILBOX_RECV_PHYSICAL_INTID "
            f"{contract.mailbox_recv_physical_interrupt}u",
            f"#define {prefix}_MAILBOX_RECV_GUEST_INTID "
            f"{contract.mailbox_recv_guest_interrupt}u",
            f'#define {prefix}_MAILBOX_IRQ_BUILD_FLAG "{MAILBOX_BUILD_FLAG}"',
        ])
    for name, base, size in contract.memory_resources:
        macro = name.upper()
        lines.append(f"#define {prefix}_{macro}_BASE 0x{base:x}ULL")
        lines.append(f"#define {prefix}_{macro}_SIZE 0x{size:x}ULL")
    lines.extend(["", f"#endif /* {guard} */", ""])
    return "\n".join(lines)


def render_windows_header(contract):
    return _render_header(
        contract,
        "J313_AGX_ABI_ADMISSION",
        "J313_AGX_ABI_ADMISSION_GENERATED_H",
        mailbox=True,
    )


def render_m1n1_header(contract):
    return _render_header(
        contract,
        "HV_AGX_ABI_ADMISSION",
        "HV_AGX_ABI_ADMISSION_GENERATED_H",
    )


def _qword_memory(base, size):
    maximum = base + size - 1
    return f"""        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
            NonCacheable, ReadWrite, 0x0,
            0x{base:016X}, 0x{maximum:016X}, 0x0,
            0x{size:016X}, ,, , AddressRangeMemory, TypeStatic)"""


@dataclass(frozen=True)
class MuBlock:
    """An optional part of the GPU device, there only in a Mu tree whose .dsc has its switch."""

    switch: str   # in the .dsc
    define: str   # the word that the switch gives to the ASL preprocessor
    wrapper: str  # the method that adds its resources in _CRS
    text: str     # its names and methods, in front of the resources


# In the order in which they stand in the device.  Only one of them can be on in a build; the
# last one is asked first.
MU_BLOCKS = (
    MuBlock("J313_AGX_DISPLAY_INSTANCES", "AGX_DISPLAY_INSTANCES", "ADIS", """\
    // TBX-S1p-b: the panel scan-out block of m1n1's broker page: magic,
    // ABI version, capabilities (bits 19:16 = displays, panel included).
    OperationRegion (DREG, SystemMemory, 0x0000000300000400, 0x0C)
    Field (DREG, DWordAcc, NoLock, Preserve)
    { DMAG, 32, DVER, 32, DCAP, 32 }
    Name (DISR, ResourceTemplate ()
    {
        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
            NonCacheable, ReadWrite, 0x0,
            0x0000000300030000, 0x000000030003FFFF, 0x0,
            0x0000000000010000, ,, , AddressRangeMemory, TypeStatic)
    })
    // The external display pages exist only when m1n1 counts more than the
    // panel; without them the resources are today's, byte for byte.
    Method (ADIS, 1, Serialized)
    {
        If ((DMAG == 0x53584741) && (And (ShiftRight (DCAP, 0x10), 0x0F) >= 0x02))
        {
            Return (ConcatenateResTemplate (Arg0, DISR))
        }
        Return (Arg0)
    }
"""),
    MuBlock("J313_EXT_DISPLAY", "J313_EXT_DISPLAY_ACPI", "XADD", """\
    // XADD (resources) and DRST (pipe) for the external display pipes that Windows owns.
    Include ("ExtPipes.asl.inc")
"""),
)


def mu_blocks(mu_root):
    """The optional blocks that this Mu tree has."""
    path = Path(mu_root) / MU_DSC
    try:
        dsc = path.read_text()
    except OSError as exc:
        raise AdmissionContractError(f"no Mu tree: {exc}") from exc
    return tuple(block for block in MU_BLOCKS
                 if re.search(rf"^\s*{block.switch}\s*=", dsc, re.M))


def _return(resources, blocks, indent):
    lines = []
    for block in reversed(blocks):
        lines.append(f"#elif defined ({block.define})" if lines else f"#ifdef {block.define}")
        lines.append(f"{indent}Return ({block.wrapper} ({resources}))")
    lines += ["#else"] * bool(blocks) + [f"{indent}Return ({resources})"] + ["#endif"] * bool(blocks)
    return "\n".join(lines)


def render_asl_include(contract, blocks=()):
    optional = "".join(f"#ifdef {block.define}\n{block.text}#endif\n" for block in blocks)
    memory = "\n".join(
        _qword_memory(base, size)
        for _name, base, size in contract.memory_resources
    )
    broker = next(base for name, base, _size in contract.memory_resources
                  if name == "power_broker")
    mailbox_irq = f"""#ifdef {MAILBOX_BUILD_FLAG}
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive)
        {{ {contract.mailbox_recv_guest_interrupt} }}
#endif"""
    base_resources = f"""{memory}
        Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive)
        {{ {contract.synthetic_scanout_guest_interrupt} }}
{mailbox_irq}"""
    return f"""// Generated by tools/generate_j313_agx_abi_admission.py; do not edit.
#ifdef AGX_LOCAL_RESERVE_V2
// M2-f2c (broker v3): the receipt carries the reserve size; AGXLR_BYTES is
// the maximum and the template length until _CRS patches it.
#define AGXLR_BYTES 0x40000000
#define AGXLR_MIN_BYTES 0x08800000
#define AGXLR_MAX 0x3FFFFFFF
#define AGXLR_VERSION 0x03
#else
#define AGXLR_BYTES 0x04000000
#define AGXLR_MAX 0x03FFFFFF
#define AGXLR_VERSION 0x01
#endif
Device (AGX0)
{{
    Name (_HID, "{contract.acpi_hid}")
    Name (_UID, Zero)
    Name (_CCA, One)
    Name (_STA, 0x0F)
    OperationRegion (LREG, SystemMemory, 0x{broker + 0xD00:016X}, 0x28)
    Field (LREG, DWordAcc, NoLock, Preserve)
    {{ LMAG, 32, LVER, 32, LVAL, 32,
      Offset (0x10), LIPL, 32, LIPH, 32, LHPL, 32, LHPH, 32,
      LBYL, 32, LBYH, 32 }}
{optional}    Name (BAS0, ResourceTemplate ()
    {{
{base_resources}
    }})
    Name (LOCR, ResourceTemplate ()
    {{
{memory}
        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
            NonCacheable, ReadWrite, 0x0,
            0x0000000000000000, AGXLR_MAX, 0x0,
            AGXLR_BYTES, ,, LRNG, AddressRangeMemory, TypeStatic)
        Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive)
        {{ {contract.synthetic_scanout_guest_interrupt} }}
{mailbox_irq}
    }})
    Method (_CRS, 0, Serialized)
    {{
        Store (Or (ShiftLeft (LIPH, 0x20), And (LIPL, 0xFFFFFFFF)), Local0)
        Store (Or (ShiftLeft (LHPH, 0x20), And (LHPL, 0xFFFFFFFF)), Local1)
        If ((LMAG == 0x4C584741) && (LVER == AGXLR_VERSION) &&
            (LVAL == One) && (LBYH == Zero) && (Local0 != Zero) &&
            (Local1 == Local0)
#ifdef AGX_LOCAL_RESERVE_V2
            && (LBYL >= AGXLR_MIN_BYTES) && (LBYL <= AGXLR_BYTES) &&
            (And (LBYL, 0xFFFF) == Zero) && (And (Local0, 0xFFFF) == Zero) &&
            (Add (Local0, LBYL) <= 0x10000000000)
#else
            && (LBYL == AGXLR_BYTES)
#endif
            )
        {{
            CreateQWordField (LOCR, ^LRNG._MIN, MMIN)
            CreateQWordField (LOCR, ^LRNG._MAX, MMAX)
            CreateQWordField (LOCR, ^LRNG._LEN, MLEN)
            Store (Local0, MMIN)
            Store (Subtract (Add (Local0, LBYL), One), MMAX)
            Store (LBYL, MLEN)
{_return("LOCR", blocks, " " * 12)}
        }}
{_return("BAS0", blocks, " " * 8)}
    }}
    Name (_DSD, Package ()
    {{
        ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package ()
        {{
            Package () {{ "agx-profile", "abi-admission" }},
            Package () {{ "agx-abi-admission-version", 0x01 }},
#ifdef AGX_LOCAL_RESERVE_V2
            Package () {{ "agx-local-reserve-version", 0x03 }},
#else
            Package () {{ "agx-local-reserve-version", 0x01 }},
#endif
            Package () {{ "agx-source-g2-sha256", "{contract.source_g2_sha256}" }}
        }}
    }})
}}
"""


def _render(kind, contract, mu_root):
    if kind == "asl":
        return render_asl_include(contract, mu_blocks(mu_root))
    return {
        "windows": render_windows_header,
        "m1n1": render_m1n1_header,
    }[kind](contract)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--mu", type=Path, metavar="TREE",
                        help="only the ASL include of this Mu tree, instead of all outputs")
    args = parser.parse_args()
    contract = load_admission_contract()
    mu_root = args.mu or MU_ROOT
    outputs = {args.mu / MU_ASL_INCLUDE: "asl"} if args.mu else OUTPUTS
    try:
        # All of them first, so that a missing Mu tree leaves the others as they are.
        texts = {path: _render(kind, contract, mu_root) for path, kind in outputs.items()}
    except AdmissionContractError as exc:
        raise SystemExit(str(exc)) from exc
    stale = []
    for path, rendered in texts.items():
        if args.check:
            if not path.is_file() or path.read_text() != rendered:
                stale.append(str(path))
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(rendered)
    if stale:
        raise SystemExit("stale generated outputs: " + ", ".join(stale))


if __name__ == "__main__":
    main()
