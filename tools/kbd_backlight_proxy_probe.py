#!/usr/bin/env python3
"""KB1 hardware checkpoint: keyboard backlight PWM from the m1n1 proxy.

Runs at `Running proxy`, before any guest.  Default mode is read-only:
it records the PMGR FPWM1 power state and, only when that state is active,
the three FPWM registers.  `--light LEVEL` additionally powers FPWM1,
programs the macOS start sequence for LEVEL, waits for the operator, stops
the PWM and restores the original PMGR target.

Usage (from m1n1_windows/proxyclient, M1N1DEVICE set):
  python3 <repo>/tools/kbd_backlight_proxy_probe.py --machine j313 --plan
  python3 <repo>/tools/kbd_backlight_proxy_probe.py --machine j313          # read-only
  python3 <repo>/tools/kbd_backlight_proxy_probe.py --machine j313 --light 128 --hold 10

All addresses come from config/<machine>-kbd-backlight.json; the register
layout from the PWM IP (s5l8920x-fpwm).
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import kbd_backlight_contract as kc  # noqa: E402

CONTROL, OFF_CYCLES, ON_CYCLES = 0x00, 0x18, 0x1C
CTRL_RUN, CTRL_STOP = 0x4021, 0x0
PS_TARGET_MASK, PS_ACTUAL_SHIFT = 0xF, 4


def cycles(contract: kc.Contract, level: int) -> tuple[int, int]:
    if not 0 <= level <= 255:
        raise ValueError("level must be 0..255")
    period = contract.period_cycles
    den = 255 * 1000
    on = (period * level * contract.max_duty_permille + den // 2) // den
    if level and not on:
        on = 1
    return on, period - on


def plan(contract: kc.Contract, light: int | None) -> list[tuple]:
    """Ordered operations.  ('r', addr) read, ('w', addr, value) write,
    ('ps', target) PMGR request + poll, ('wait', what), ('restore_ps',)."""
    base = contract.fpwm_base
    ops: list[tuple] = [("r", contract.ps_register)]
    ops.append(("guard_active_or_skip_fpwm_reads",))
    ops += [("r", base + CONTROL), ("r", base + OFF_CYCLES), ("r", base + ON_CYCLES)]
    if light is None:
        return ops
    on, off = cycles(contract, light)
    ops += [
        ("ps", contract.ps_active),
        ("w", base + ON_CYCLES, on),
        ("w", base + OFF_CYCLES, off),
        ("w", base + CONTROL, CTRL_RUN),
        ("r", base + CONTROL), ("r", base + OFF_CYCLES), ("r", base + ON_CYCLES),
        ("wait", "operator: is the keyboard backlight lit?"),
        ("w", base + CONTROL, CTRL_STOP),
        ("restore_ps",),
    ]
    return ops


def touched_addresses(contract: kc.Contract, ops: list[tuple]) -> set[int]:
    return {op[1] for op in ops if op[0] in ("r", "w")} | {contract.ps_register}


def run(ops: list[tuple], contract: kc.Contract, hold: float) -> dict:
    from m1n1.setup import p  # noqa: F401  (only on the bench)
    receipt = {"ops": []}
    ps_original = p.read32(contract.ps_register)
    active = ((ps_original >> PS_ACTUAL_SHIFT) & 0xF) == contract.ps_active
    receipt["ps_original"] = hex(ps_original)
    skip_reads = False
    for op in ops:
        kind = op[0]
        if kind == "r":
            if op[1] == contract.ps_register:
                continue
            if skip_reads:
                receipt["ops"].append([kind, hex(op[1]), "skipped: FPWM1 not active"])
                continue
            receipt["ops"].append([kind, hex(op[1]), hex(p.read32(op[1]))])
        elif kind == "guard_active_or_skip_fpwm_reads":
            skip_reads = not active
        elif kind == "ps":
            value = (p.read32(contract.ps_register) & ~PS_TARGET_MASK) | op[1]
            p.write32(contract.ps_register, value)
            deadline = time.time() + contract.poll_limit_ms / 1000
            while time.time() < deadline:
                now = p.read32(contract.ps_register)
                if ((now >> PS_ACTUAL_SHIFT) & 0xF) == op[1]:
                    break
            else:
                raise SystemExit(f"PMGR FPWM1 did not reach 0x{op[1]:x}: {now:#x}")
            skip_reads = False
            receipt["ops"].append(["ps", hex(op[1]), hex(now)])
        elif kind == "w":
            p.write32(op[1], op[2])
            receipt["ops"].append([kind, hex(op[1]), hex(op[2])])
        elif kind == "wait":
            print(op[1], f"(holding {hold:.0f} s)")
            time.sleep(hold)
        elif kind == "restore_ps":
            target = ps_original & PS_TARGET_MASK
            value = (p.read32(contract.ps_register) & ~PS_TARGET_MASK) | target
            p.write32(contract.ps_register, value)
            receipt["ops"].append(["restore_ps", hex(target),
                                   hex(p.read32(contract.ps_register))])
    return receipt


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--machine", required=True, choices=kc.machines())
    parser.add_argument("--light", type=int)
    parser.add_argument("--hold", type=float, default=10.0)
    parser.add_argument("--plan", action="store_true")
    args = parser.parse_args(argv)
    contract = kc.load(args.machine)
    kc.check_against_adt(contract)
    ops = plan(contract, args.light)
    if args.plan:
        for op in ops:
            print(*(hex(x) if isinstance(x, int) else x for x in op))
        return 0
    print(json.dumps(run(ops, contract, args.hold), indent=1))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
