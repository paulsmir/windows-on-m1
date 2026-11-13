"""Canonical Windows launch-profile values shared by public host tools."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum


class Execution(str, Enum):
    STANDALONE = "standalone"
    ASSISTED = "assisted"


class Display(str, Enum):
    NONE = "none"
    PHYSICAL = "physical"
    VIRTUAL = "virtual"
    BOTH = "both"


class Debug(str, Enum):
    OFF = "off"
    UART = "uart"
    FULL = "full"
    MONITOR = "monitor"


_DISPLAY_FLAGS = {
    Display.NONE: 0x0,
    Display.PHYSICAL: 0x1,
    Display.VIRTUAL: 0x2,
    Display.BOTH: 0x3,
}
_DEBUG_FLAGS = {
    Debug.OFF: 0x0,
    Debug.UART: 0x4,
    Debug.FULL: 0x8,
    Debug.MONITOR: 0x10,
}
# m1n1 src/hv_autonomous_manifest.h (gpu/f1-platform-profile).  Stage 1 applies
# the production host-side platform profile (P-state 12, DRAMCFG, ANS direct,
# CPPC) with PLATFORM_PRODUCTION; AGX_OFF publishes LADM=0 in the AGX receipt
# so Mu's _CRS falls back to BAS0 (the "safe" image).
PLATFORM_PRODUCTION_FLAG = 0x20
AGX_OFF_FLAG = 0x40
# Bench host-wins (UART debug only): a configured USB host withholds the
# automatic Windows entry until the proxy client opens the port.
HOST_WINS_FLAG = 0x80
_DEBUG_MASK = 0x1C
_KNOWN_FLAGS = 0xFF


class Platform(str, Enum):
    LEGACY = "legacy"
    PRODUCTION = "production"


class Agx(str, Enum):
    ON = "on"
    OFF = "off"


@dataclass(frozen=True)
class LaunchProfile:
    execution: Execution
    display: Display
    debug: Debug
    platform: Platform = Platform.LEGACY
    agx: Agx = Agx.ON
    host_wins: bool = False

    def __post_init__(self):
        if self.host_wins and self.debug is not Debug.UART:
            raise ValueError("host-wins requires the uart debug profile")

    @property
    def physical_display(self) -> bool:
        return self.display in (Display.PHYSICAL, Display.BOTH)

    @property
    def virtual_display(self) -> bool:
        return self.display in (Display.VIRTUAL, Display.BOTH)

    @property
    def capture_uart(self) -> bool:
        return self.debug in (Debug.UART, Debug.FULL, Debug.MONITOR)

    @property
    def telemetry(self) -> bool:
        # FULL additionally enables verbose synchronous tracing.  MONITOR uses
        # only the bounded lock-free sample stream, but the sole host proxy
        # owner must still register its asynchronous event handler.
        return self.debug in (Debug.FULL, Debug.MONITOR)

    @property
    def proxy_takeover(self) -> bool:
        return self.debug in (Debug.UART, Debug.FULL)

    @property
    def manifest_flags(self) -> int:
        return (_DISPLAY_FLAGS[self.display] | _DEBUG_FLAGS[self.debug] |
                (PLATFORM_PRODUCTION_FLAG if self.platform is Platform.PRODUCTION else 0) |
                (AGX_OFF_FLAG if self.agx is Agx.OFF else 0) |
                (HOST_WINS_FLAG if self.host_wins else 0))


def parse_profile(
    execution: str | Execution = Execution.STANDALONE,
    display: str | Display = Display.PHYSICAL,
    debug: str | Debug = Debug.OFF,
    platform: str | Platform = Platform.LEGACY,
    agx: str | Agx = Agx.ON,
    host_wins: bool = False,
) -> LaunchProfile:
    """Validate strings at the CLI boundary and return a typed profile."""
    return LaunchProfile(Execution(execution), Display(display), Debug(debug),
                         Platform(platform), Agx(agx), bool(host_wins))


def profile_from_manifest_flags(flags: int) -> LaunchProfile:
    """Decode the standalone display/debug flag fields and reject ambiguity."""
    if flags < 0 or flags & ~_KNOWN_FLAGS:
        raise ValueError(f"unsupported launch-profile flags {flags:#x}")

    display_bits = flags & 0x3
    debug_bits = flags & _DEBUG_MASK
    display = next(value for value, bits in _DISPLAY_FLAGS.items() if bits == display_bits)
    try:
        debug = next(value for value, bits in _DEBUG_FLAGS.items() if bits == debug_bits)
    except StopIteration as exc:
        raise ValueError(f"unsupported debug flags {debug_bits:#x}") from exc
    platform = Platform.PRODUCTION if flags & PLATFORM_PRODUCTION_FLAG else Platform.LEGACY
    agx = Agx.OFF if flags & AGX_OFF_FLAG else Agx.ON
    return LaunchProfile(Execution.STANDALONE, display, debug, platform, agx,
                         bool(flags & HOST_WINS_FLAG))
