"""J313 keyboard backlight hardware contract.

Loads config/j313-kbd-backlight.json, cross-checks it against the live-J313
ADT extract in tests/fixtures/j313-kbd-backlight-adt.json, and renders the
ACPI device include and the driver's generated header.  Sources for every
value: docs/drivers/kbd-backlight/DESIGN.md.
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONFIG = ROOT / "config" / "j313-kbd-backlight.json"
ADT_FIXTURE = ROOT / "tests" / "fixtures" / "j313-kbd-backlight-adt.json"
ASL_OUT = ROOT / "drivers" / "apple-kbd-backlight" / "acpi" / "J313AppleKbdBacklight.asl.inc"
HEADER_OUT = (ROOT / "drivers" / "apple-kbd-backlight" / "windows" / "include"
              / "j313_kbd_backlight.generated.h")


class ContractError(ValueError):
    pass


@dataclass(frozen=True)
class Contract:
    version: int
    hid: str
    device: str
    fpwm_base: int
    fpwm_size: int
    clock_hz: int
    pwm_hz: int
    pmgr_device: str
    pmgr_device_id: int
    ps_register: int
    ps_active: int
    ps_pwrgate: int
    poll_limit_ms: int
    max_duty_permille: int
    default_level: int
    dim_percent: int
    idle_timeout_s: int
    width_um: int
    height_um: int
    depth_um: int
    update_interval_us: int

    @property
    def period_cycles(self) -> int:
        return (self.clock_hz + self.pwm_hz // 2) // self.pwm_hz


def _int(value) -> int:
    return int(value, 0) if isinstance(value, str) else int(value)


def load(config_path: Path = CONFIG) -> Contract:
    raw = json.loads(Path(config_path).read_text())
    f, p, pol, la = raw["fpwm"], raw["pmgr"], raw["policy"], raw["lamparray"]
    c = Contract(
        version=_int(raw["contract_version"]), hid=raw["acpi_hid"],
        device=raw["acpi_device"],
        fpwm_base=_int(f["base"]), fpwm_size=_int(f["size"]),
        clock_hz=_int(f["clock_hz"]), pwm_hz=_int(f["pwm_hz"]),
        pmgr_device=p["device"], pmgr_device_id=_int(p["device_id"]),
        ps_register=_int(p["ps_register"]), ps_active=_int(p["active_state"]),
        ps_pwrgate=_int(p["pwrgate_state"]), poll_limit_ms=_int(p["poll_limit_ms"]),
        max_duty_permille=_int(pol["max_duty_permille"]),
        default_level=_int(pol["default_level"]),
        dim_percent=_int(pol["dim_percent"]),
        idle_timeout_s=_int(pol["idle_timeout_s"]),
        width_um=_int(la["width_um"]), height_um=_int(la["height_um"]),
        depth_um=_int(la["depth_um"]),
        update_interval_us=_int(la["update_interval_us"]),
    )
    validate(c)
    return c


def validate(c: Contract) -> None:
    def need(cond: bool, message: str) -> None:
        if not cond:
            raise ContractError(message)

    need(c.version == 1, "unsupported contract_version")
    need(len(c.hid) == 8 and c.hid.startswith("APPL"), "ACPI _HID must be APPLxxxx")
    need(len(c.device) == 4 and c.device.isalnum() and c.device.isupper(),
         "ACPI device name must be 4 upper-case characters")
    need(c.fpwm_base % 0x4000 == 0, "FPWM base must be 16 KiB aligned")
    need(c.fpwm_size == 0x4000, "FPWM window must be exactly 16 KiB")
    need(1_000_000 <= c.clock_hz <= 200_000_000, "clock_hz out of range")
    need(100 <= c.pwm_hz <= 1_000_000, "pwm_hz out of range")
    need(c.period_cycles >= 16, "PWM period below 16 clock cycles")
    need(c.ps_register % 4 == 0, "PMGR PS register must be 4-byte aligned")
    need((c.ps_active, c.ps_pwrgate) == (0xF, 0x0), "PMGR states must be 0xF/0x0")
    need(1 <= c.poll_limit_ms <= 1000, "poll_limit_ms out of range")
    need(1 <= c.max_duty_permille <= 1000, "max_duty_permille out of range")
    need(0 <= c.default_level <= 255, "default_level out of range")
    need(0 <= c.dim_percent <= 100, "dim_percent out of range")
    need(0 <= c.idle_timeout_s <= 3600, "idle_timeout_s out of range")
    for name in ("width_um", "height_um", "depth_um", "update_interval_us"):
        value = getattr(c, name)
        need(0 < value <= 0x7FFFFFFF, f"{name} out of range")


def check_against_adt(c: Contract, fixture_path: Path = ADT_FIXTURE) -> None:
    """Every hardware value must equal the live-J313 ADT extract."""
    adt = json.loads(Path(fixture_path).read_text())

    def need(cond: bool, message: str) -> None:
        if not cond:
            raise ContractError("ADT mismatch: " + message)

    fpwm, kbd, pmgr = adt["fpwm"], adt["kbd_backlight"], adt["pmgr"]
    child_base, size = (int(x, 16) for x in fpwm["reg"])
    translated = None
    for child, parent, length in adt["arm_io_ranges"]:
        child, parent, length = int(child, 16), int(parent, 16), int(length, 16)
        if child <= child_base < child + length:
            translated = parent + (child_base - child)
    need(translated == c.fpwm_base, "FPWM base")
    need(size == c.fpwm_size, "FPWM size")
    need("fpwm,s5l8920x" in fpwm["compatible"], "FPWM compatible")
    need(kbd["default_hz"] == c.pwm_hz, "kbd-backlight default-hz")
    need(kbd["reg"] == [0], "kbd-backlight channel must be 0")
    need(fpwm["clock_gates"] == [c.pmgr_device_id], "FPWM clock-gates")
    devices = {d["name"]: d for d in pmgr["devices"]}
    need(c.pmgr_device in devices, "PMGR device entry")
    dev = devices[c.pmgr_device]
    need(dev["id"] == c.pmgr_device_id, "PMGR device id")
    need(dev["parents"] == [0, 0], "PMGR device must have no parent domain")
    reg_index, offset, _mask = pmgr["ps_regs"][dev["psreg"]]
    need(reg_index == 0, "PMGR PS register block")
    base = int(pmgr["reg0"][0], 16)
    ps_child = base + offset + dev["addr_offset"] * 8
    ps_translated = None
    for child, parent, length in adt["arm_io_ranges"]:
        child, parent, length = int(child, 16), int(parent, 16), int(length, 16)
        if child <= ps_child < child + length:
            ps_translated = parent + (ps_child - child)
    need(ps_translated == c.ps_register, "PMGR PS register address")


def _qword(base: int, size: int) -> str:
    return (
        "        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,\n"
        "            NonCacheable, ReadWrite, 0x0,\n"
        f"            0x{base:016X}, 0x{base + size - 1:016X}, 0x0,\n"
        f"            0x{size:016X}, ,, , AddressRangeMemory, TypeStatic)\n"
    )


def render_asl(c: Contract) -> str:
    return f"""// Generated by tools/generate_kbd_backlight_contract.py; do not edit.
// J313 keyboard backlight: FPWM1 channel 0 (ADT /arm-io/fpwm/kbd-backlight).
// Mu/ACPI owns the PMGR power domain {c.pmgr_device} (_PS0/_PS3); the
// AppleKbdBacklight driver owns the FPWM registers in _CRS.
Device ({c.device})
{{
    Name (_HID, "{c.hid}")
    Name (_UID, Zero)
    Name (_STA, 0x0F)
    Name (_CRS, ResourceTemplate ()
    {{
{_qword(c.fpwm_base, c.fpwm_size)}    }})
    OperationRegion (FPPS, SystemMemory, 0x{c.ps_register:X}, 0x4)
    Field (FPPS, DWordAcc, NoLock, Preserve)
    {{
        PSTG, 4,
        PSAC, 4
    }}
    // Request a PMGR state and wait for ACTUAL == TARGET (m1n1 pmgr_set_mode).
    Method (PSET, 1, Serialized)
    {{
        PSTG = Arg0
        Local0 = Zero
        While (LAnd (LNotEqual (PSAC, Arg0), LLess (Local0, {c.poll_limit_ms})))
        {{
            Sleep (One)
            Local0++
        }}
        Return (PSAC)
    }}
    // Actual power state for the driver: 0x{c.ps_active:X} = active.
    Method (PSTA, 0, Serialized)
    {{
        Return (PSAC)
    }}
    Method (_PS0, 0, Serialized)
    {{
        PSET (0x{c.ps_active:X})
    }}
    Method (_PS3, 0, Serialized)
    {{
        PSET (0x{c.ps_pwrgate:X})
    }}
    Method (_PSC, 0, Serialized)
    {{
        If (LEqual (PSAC, 0x{c.ps_active:X}))
        {{
            Return (Zero)
        }}
        Return (0x03)
    }}
    Name (_S0W, 0x03)
    Name (_DSD, Package ()
    {{
        ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package ()
        {{
            Package () {{ "contract-version", {c.version} }},
            Package () {{ "pwm-clock-hz", {c.clock_hz} }},
            Package () {{ "pwm-hz", {c.pwm_hz} }},
            Package () {{ "pwm-channel", 0 }},
            Package () {{ "max-duty-permille", {c.max_duty_permille} }}
        }}
    }})
}}
"""


def render_header(c: Contract) -> str:
    return f"""/* Generated by tools/generate_kbd_backlight_contract.py; do not edit. */
#ifndef J313_KBD_BACKLIGHT_GENERATED_H
#define J313_KBD_BACKLIGHT_GENERATED_H

#define J313_KBDBL_CONTRACT_VERSION {c.version}u
#define J313_KBDBL_ACPI_HID "{c.hid}"
#define J313_KBDBL_FPWM_BASE 0x{c.fpwm_base:x}ULL
#define J313_KBDBL_FPWM_SIZE 0x{c.fpwm_size:x}u
#define J313_KBDBL_CLOCK_HZ {c.clock_hz}u
#define J313_KBDBL_PWM_HZ {c.pwm_hz}u
#define J313_KBDBL_PERIOD_CYCLES {c.period_cycles}u
#define J313_KBDBL_PS_ACTIVE 0x{c.ps_active:x}u
#define J313_KBDBL_MAX_DUTY_PERMILLE {c.max_duty_permille}u
#define J313_KBDBL_DEFAULT_LEVEL {c.default_level}u
#define J313_KBDBL_DIM_PERCENT {c.dim_percent}u
#define J313_KBDBL_IDLE_TIMEOUT_S {c.idle_timeout_s}u
#define J313_KBDBL_WIDTH_UM {c.width_um}u
#define J313_KBDBL_HEIGHT_UM {c.height_um}u
#define J313_KBDBL_DEPTH_UM {c.depth_um}u
#define J313_KBDBL_UPDATE_INTERVAL_US {c.update_interval_us}u

#endif
"""
