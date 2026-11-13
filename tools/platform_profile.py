"""Host side of the m1n1 production platform profile (P_HV_PLATFORM_PROFILE).

The C routine (m1n1 src/hv_platform_profile.h) performs the host-side steps
this launcher used to perform itself: P-cluster P-state, DRAMCFG, ANS native
broker plus direct mode, CPPC page.  The steps run in that order, each at most
once per boot; a call names a mask of consecutive steps.  run_uefi.py
--profile production calls it at the same points as the Python steps, so the
launch contract checkpoints keep their content.
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Mapping

P_HV_PLATFORM_PROFILE = 0xC31

STEP_PCPU_PSTATE = 0x1
STEP_DRAMCFG = 0x2
STEP_ANS_DIRECT = 0x4
STEP_CPPC = 0x8

PRODUCTION_PCPU_PSTATE = 12

# Values of the experiment switches that the production profile implies.  Any
# other value would contradict the profile and is refused.
PRODUCTION_ENV = {
    "WOM1_PCPU_PSTATE": str(PRODUCTION_PCPU_PSTATE),
    "WOM1_DRAMCFG_FOLLOW_PSTATE": "1",
    "WOM1_CPPC": "1",
    # The AGX power broker stays a launcher step (hv.init, proxy op 0xc1f) that
    # Stage 1 performs unconditionally; production keeps it on.
    "WOM1_AGX_G2_POWER_BROKER": "1",
}

# Source constants of m1n1 src/hv_ans_broker_abi.h that hv_map_ans_broker()
# accepts; the JSON contract must agree with them.
ANS_BROKER_BASE = 0x300010000
ANS_BROKER_SIZE = 0x4000
ANS_GUEST_GSIV = 960
ANS_ABI_MAJOR = 1


def environment_conflicts(environ: Mapping[str, str]) -> list[str]:
    """Experiment switches whose value contradicts the production profile."""
    conflicts = []
    for name, value in PRODUCTION_ENV.items():
        if name in environ and environ[name] != value:
            conflicts.append(f"{name}={environ[name]!r} (production implies {value})")
    return conflicts


def apply(proxy, steps: int, pcpu_pstate: int = 0) -> None:
    """Run `steps` through the m1n1 op; raise unless every step ran."""
    result = proxy.request(P_HV_PLATFORM_PROFILE, steps, pcpu_pstate)
    if result != 1:
        raise RuntimeError(
            f"m1n1 refused platform profile steps 0x{steps:x} (P-state {pcpu_pstate}): "
            f"P_HV_PLATFORM_PROFILE returned {result}")


def load_ans_contract(path: Path) -> dict:
    """The J313 ANS contract, checked against the C broker constants."""
    contract = json.loads(Path(path).read_text())
    if contract.get("platform") != "J313" or contract.get("acpi_hid") != "APPL0003":
        raise ValueError(f"not the J313 ANS contract: {path}")
    broker = contract["broker"]
    actual = (int(broker["guest_base"], 0), broker["size"],
              contract["interrupt"]["guest_gsiv"], broker["abi_major"])
    expected = (ANS_BROKER_BASE, ANS_BROKER_SIZE, ANS_GUEST_GSIV, ANS_ABI_MAJOR)
    if actual != expected:
        raise ValueError(f"ANS contract {path} disagrees with the m1n1 broker constants: "
                         f"{actual} != {expected}")
    return contract


def ans_reserved_ranges(contract: dict, adt_reg0: tuple[int, int],
                        adt_reg3: tuple[int, int]) -> list[tuple[int, int, str]]:
    """Stage-2 pages the C hooks own; pt_update() must not replay /arm-io over them.

    Same set as HV.map_ans_native_broker() registers after its proxy calls.
    """
    ranges = []
    for name in ("controller", "coprocessor", "sart", "mailbox"):
        region = contract["physical_resources_expected_from_pinned_dt"][name]
        ranges.append((int(region["base"], 0), int(region["size"], 0), "ANS-PRIVATE"))
    for base, size in (adt_reg0, adt_reg3):
        ranges.append((base, size, "ANS-PRIVATE"))
    ranges.append((ANS_BROKER_BASE, ANS_BROKER_SIZE, "ANS-BROKER"))
    return ranges
