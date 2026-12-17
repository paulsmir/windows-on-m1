"""Apple keyboard backlight: per-machine hardware contract.

Every machine has one table, config/<machine>-kbd-backlight.json, and one
ADT extract, tests/fixtures/<machine>-kbd-backlight-adt.json.  This module
loads a table, cross-checks every hardware value against that machine's ADT
and renders the machine's ACPI device include (with the KCFG package the
driver reads at start).  The driver itself holds no machine data, so a port
to another Mac adds a table and an ADT extract.  Sources:
docs/drivers/kbd-backlight/DESIGN.md (PORTABILITY).
"""

from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONFIG_DIR = ROOT / "config"
FIXTURE_DIR = ROOT / "tests" / "fixtures"
ASL_DIR = ROOT / "drivers" / "apple-kbd-backlight" / "acpi"

CONTRACT_VERSION = 3
# Who drives the PMGR PS word (kbdbl_core.h KBDBL_POWER_OWNER_*).
POWER_OWNERS = {"acpi": 0, "driver": 1}
# PWM IP kinds understood by the driver core (kbdbl_core.h KBDBL_PWM_IP_*).
PWM_IPS = {"s5l8920x-fpwm": {"kind": 1, "mmio_size": 0x4000, "channels": 1,
                             "adt_compatible": "fpwm,s5l8920x"}}


class ContractError(ValueError):
    pass


@dataclass(frozen=True)
class Contract:
    machine: str
    soc: str
    asl_include: str
    version: int
    hid: str
    device: str
    pwm_ip: str
    channel: int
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
    power_owner: str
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

    @property
    def pwm_ip_kind(self) -> int:
        return PWM_IPS[self.pwm_ip]["kind"]

    def kcfg_words(self) -> list[int]:
        """KCFG package, in kbdbl_core.h enum kbdbl_kcfg_word order."""
        return [self.version, self.pwm_ip_kind, self.channel, self.fpwm_size,
                self.clock_hz, self.pwm_hz, self.max_duty_permille,
                self.default_level, self.dim_percent, self.idle_timeout_s,
                self.width_um, self.height_um, self.depth_um,
                self.update_interval_us, POWER_OWNERS[self.power_owner],
                self.poll_limit_ms]

    def with_power_owner(self, owner: str) -> "Contract":
        from dataclasses import replace
        c = replace(self, power_owner=owner)
        validate(c)
        return c


def machines() -> list[str]:
    return sorted(p.name[:-len("-kbd-backlight.json")]
                  for p in CONFIG_DIR.glob("*-kbd-backlight.json"))


def config_path(machine: str) -> Path:
    return CONFIG_DIR / f"{machine}-kbd-backlight.json"


def fixture_path(machine: str) -> Path:
    return FIXTURE_DIR / f"{machine}-kbd-backlight-adt.json"


def asl_path(contract: Contract) -> Path:
    if contract.power_owner == "driver":
        return ASL_DIR / "driver-power" / contract.asl_include
    return ASL_DIR / contract.asl_include


def variants(contract: Contract) -> list[Contract]:
    """Both power-ownership variants are rendered for every machine."""
    return [contract.with_power_owner(o) for o in POWER_OWNERS]


def _int(value) -> int:
    return int(value, 0) if isinstance(value, str) else int(value)


def load(machine_or_path: str | Path) -> Contract:
    path = Path(machine_or_path)
    if not path.suffix:
        path = config_path(str(machine_or_path))
    raw = json.loads(path.read_text())
    f, p, pol, la = raw["fpwm"], raw["pmgr"], raw["policy"], raw["lamparray"]
    c = Contract(
        machine=raw["machine"], soc=raw["soc"], asl_include=raw["asl_include"],
        version=_int(raw["contract_version"]), hid=raw["acpi_hid"],
        device=raw["acpi_device"], pwm_ip=f["pwm_ip"], channel=_int(f["channel"]),
        fpwm_base=_int(f["base"]), fpwm_size=_int(f["size"]),
        clock_hz=_int(f["clock_hz"]), pwm_hz=_int(f["pwm_hz"]),
        pmgr_device=p["device"], pmgr_device_id=_int(p["device_id"]),
        ps_register=_int(p["ps_register"]), ps_active=_int(p["active_state"]),
        ps_pwrgate=_int(p["pwrgate_state"]), poll_limit_ms=_int(p["poll_limit_ms"]),
        power_owner=p.get("owner", "acpi"),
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
            raise ContractError(f"{c.machine}: {message}")

    need(c.version == CONTRACT_VERSION, "unsupported contract_version")
    need(c.machine.isalnum() and c.machine.islower(), "machine id must be lower-case alnum")
    need(c.asl_include.endswith(".asl.inc"), "asl_include must be an .asl.inc name")
    need(c.hid == "APPL0005", "keyboard backlight _HID is APPL0005 on every machine")
    need(len(c.device) == 4 and c.device.isalnum() and c.device.isupper(),
         "ACPI device name must be 4 upper-case characters")
    need(c.pwm_ip in PWM_IPS, f"unknown PWM IP {c.pwm_ip}")
    ip = PWM_IPS.get(c.pwm_ip, {"mmio_size": 0, "channels": 0})
    need(0 <= c.channel < ip["channels"], "channel not driven by this PWM IP")
    need(c.fpwm_size == ip["mmio_size"], "PWM window size differs from the IP")
    need(c.fpwm_base % c.fpwm_size == 0 if c.fpwm_size else False, "PWM base misaligned")
    need(1_000_000 <= c.clock_hz <= 200_000_000, "clock_hz out of range")
    need(100 <= c.pwm_hz <= 1_000_000, "pwm_hz out of range")
    need(c.period_cycles >= 16, "PWM period below 16 clock cycles")
    need(c.ps_register % 4 == 0, "PMGR PS register must be 4-byte aligned")
    need((c.ps_active, c.ps_pwrgate) == (0xF, 0x0), "PMGR states must be 0xF/0x0")
    need(1 <= c.poll_limit_ms <= 1000, "poll_limit_ms out of range")
    need(c.power_owner in POWER_OWNERS, "pmgr.owner must be acpi or driver")
    need(1 <= c.max_duty_permille <= 1000, "max_duty_permille out of range")
    need(0 <= c.default_level <= 255, "default_level out of range")
    need(0 <= c.dim_percent <= 100, "dim_percent out of range")
    need(0 <= c.idle_timeout_s <= 3600, "idle_timeout_s out of range")
    for name in ("width_um", "height_um", "depth_um", "update_interval_us"):
        value = getattr(c, name)
        need(0 < value <= 0x7FFFFFFF, f"{name} out of range")


def _translate(adt: dict, child_addr: int) -> int | None:
    for child, parent, length in adt["arm_io_ranges"]:
        child, parent, length = int(child, 16), int(parent, 16), int(length, 16)
        if child <= child_addr < child + length:
            return parent + (child_addr - child)
    return None


def check_against_adt(c: Contract, fixture: Path | None = None) -> None:
    """Every hardware value must equal this machine's ADT extract."""
    adt = json.loads(Path(fixture or fixture_path(c.machine)).read_text())

    def need(cond: bool, message: str) -> None:
        if not cond:
            raise ContractError(f"{c.machine}: ADT mismatch: {message}")

    fpwm, kbd, pmgr = adt["fpwm"], adt["kbd_backlight"], adt["pmgr"]
    child_base, size = (int(x, 16) for x in fpwm["reg"])
    need(_translate(adt, child_base) == c.fpwm_base, "PWM base")
    need(size == c.fpwm_size, "PWM size")
    need(PWM_IPS[c.pwm_ip]["adt_compatible"] in fpwm["compatible"], "PWM compatible")
    need(kbd["default_hz"] == c.pwm_hz, "kbd-backlight default-hz")
    need(kbd["reg"] == [c.channel], "kbd-backlight channel")
    need(fpwm["clock_gates"] == [c.pmgr_device_id], "PWM clock-gates")
    # macOS never exceeds the machine's nits-to-pwm table (DESIGN.md).
    table = kbd["nits_to_pwm_percentage_part1_q16"] + kbd["nits_to_pwm_percentage_part2_q16"]
    need(round(max(table) / 65536 * 10) == c.max_duty_permille,
         "max_duty_permille must equal the nits-to-pwm table maximum")
    devices = {d["name"]: d for d in pmgr["devices"]}
    need(c.pmgr_device in devices, "PMGR device entry")
    dev = devices[c.pmgr_device]
    need(dev["id"] == c.pmgr_device_id, "PMGR device id")
    need(dev["parents"] == [0, 0], "PMGR device must have no parent domain")
    reg_index, offset, _mask = pmgr["ps_regs"][dev["psreg"]]
    need(reg_index == 0, "PMGR PS register block")
    ps_child = int(pmgr["reg0"][0], 16) + offset + dev["addr_offset"] * 8
    need(_translate(adt, ps_child) == c.ps_register, "PMGR PS register address")


# PMGR PS register bits: m1n1 src/pmgr.c documents 31 RESET, 28 AUTO_ENABLE,
# 27:24 PS_AUTO, 11 PARENT_OFF, 10 DEV_DISABLE, 9/8 WAS_CLK/PWRGATED,
# 7:4 ACTUAL, 3:0 TARGET.  Any other bit, or RESET/DEV_DISABLE, makes a read
# untrusted (kbdbl_core.h KBDBL_PMGR_PS_*_MASK must match).
PS_UNDOCUMENTED_MASK = 0x60FFF000
PS_FORBIDDEN_MASK = 0x80000400


def _qword(base: int, size: int) -> str:
    return (
        "        QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,\n"
        "            NonCacheable, ReadWrite, 0x0,\n"
        f"            0x{base:016X}, 0x{base + size - 1:016X}, 0x0,\n"
        f"            0x{size:016X}, ,, , AddressRangeMemory, TypeStatic)\n"
    )


def render_asl_driver_power(c: Contract) -> str:
    words = ",\n            ".join(str(w) for w in c.kcfg_words())
    return f"""// Generated by tools/generate_kbd_backlight_contract.py from
// config/{c.machine}-kbd-backlight.json; do not edit.  Variant: driver-power.
// Keyboard backlight of {c.machine} ({c.soc}): {c.pwm_ip} channel {c.channel}.
// The AppleKbdBacklight driver owns both resources: the PWM window and the
// 4-byte PMGR {c.pmgr_device} PS word (validated TARGET-only writes at
// D0Entry/D0Exit).  ACPI runs no power methods for this device.
Device ({c.device})
{{
    Name (_HID, "{c.hid}")
    Name (_UID, Zero)
    Name (_STA, 0x0F)
    Name (_CRS, ResourceTemplate ()
    {{
{_qword(c.fpwm_base, c.fpwm_size)}{_qword(c.ps_register, 4)}    }})
    // Machine contract: kbdbl_core.h enum kbdbl_kcfg_word order.
    Method (KCFG, 0, NotSerialized)
    {{
        Return (Package ()
        {{
            {words}
        }})
    }}
    Name (_S0W, 0x03)
}}
"""


def render_asl(c: Contract) -> str:
    if c.power_owner == "driver":
        return render_asl_driver_power(c)
    words = ",\n            ".join(str(w) for w in c.kcfg_words())
    return f"""// Generated by tools/generate_kbd_backlight_contract.py from
// config/{c.machine}-kbd-backlight.json; do not edit.
// Keyboard backlight of {c.machine} ({c.soc}): {c.pwm_ip} channel {c.channel}.
// Mu/ACPI owns the PMGR power domain {c.pmgr_device} (_PS0/_PS3); the
// AppleKbdBacklight driver owns the PWM registers in _CRS and reads the
// machine contract from KCFG.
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
        PSRW, 32
    }}
    // Power-up receipt for the driver: raw PS register before and after
    // the last _PS0, and the number of _PS0 calls since boot.
    Name (PSB0, 0xFFFFFFFF)
    Name (PSA0, 0xFFFFFFFF)
    Name (PS0N, Zero)
    // A raw PS value is trusted only if it is not all-ones (unreadable),
    // has no bit outside the fields m1n1 pmgr.c documents and has RESET and
    // DEV_DISABLE clear.  Nothing is written from an untrusted read.
    Method (PSVL, 1, NotSerialized)
    {{
        If (LEqual (Arg0, 0xFFFFFFFF))
        {{
            Return (Zero)
        }}
        If (And (Arg0, 0x{PS_UNDOCUMENTED_MASK:08X}))
        {{
            Return (Zero)
        }}
        If (And (Arg0, 0x{PS_FORBIDDEN_MASK:08X}))
        {{
            Return (Zero)
        }}
        Return (One)
    }}
    // Actual power state for the driver: 0x{c.ps_active:X} = active, 0xFF = unreadable.
    Method (PSTA, 0, Serialized)
    {{
        Local0 = PSRW
        If (PSVL (Local0))
        {{
            Return (And (ShiftRight (Local0, 4), 0x0F))
        }}
        Return (0xFF)
    }}
    // Request a PMGR state and wait for ACTUAL == TARGET (m1n1 pmgr_set_mode):
    // TARGET[3:0] only, other bits from a trusted read; 0xFF = refused.
    Method (PSET, 1, Serialized)
    {{
        Local0 = PSRW
        If (LNot (PSVL (Local0)))
        {{
            Return (0xFF)
        }}
        PSRW = Or (And (Local0, 0xFFFFFFF0), Arg0)
        Local1 = Zero
        While (LLess (Local1, {c.poll_limit_ms}))
        {{
            Local0 = PSRW
            If (LNot (PSVL (Local0)))
            {{
                Return (0xFF)
            }}
            If (LEqual (And (ShiftRight (Local0, 4), 0x0F), Arg0))
            {{
                Return (Arg0)
            }}
            Sleep (One)
            Local1++
        }}
        Return (And (ShiftRight (Local0, 4), 0x0F))
    }}
    // Machine contract: kbdbl_core.h enum kbdbl_kcfg_word order.
    Method (KCFG, 0, NotSerialized)
    {{
        Return (Package ()
        {{
            {words}
        }})
    }}
    Method (_PS0, 0, Serialized)
    {{
        PSB0 = PSRW
        PSET (0x{c.ps_active:X})
        PSA0 = PSRW
        PS0N++
    }}
    // Names inside a Package literal are object references, not integers
    // (EXP2432: the driver could not parse them); build the receipt with
    // explicit stores so every element is an evaluated Integer.
    Method (PSTH, 0, Serialized)
    {{
        Local0 = Package (0x04) {{ Zero, Zero, Zero, Zero }}
        Store (PSB0, Index (Local0, Zero))
        Store (PSA0, Index (Local0, One))
        Store (PS0N, Index (Local0, 0x02))
        Store (PSRW, Index (Local0, 0x03))
        Return (Local0)
    }}
    Method (_PS3, 0, Serialized)
    {{
        PSET (0x{c.ps_pwrgate:X})
    }}
    Method (_PSC, 0, Serialized)
    {{
        If (LEqual (PSTA (), 0x{c.ps_active:X}))
        {{
            Return (Zero)
        }}
        Return (0x03)
    }}
    Name (_S0W, 0x03)
}}
"""
