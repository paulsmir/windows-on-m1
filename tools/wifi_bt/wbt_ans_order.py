#!/usr/bin/env python3
"""U-14: does m1n1's WIFI_PCIE_LINK pcie_init disturb the SSD (ANS)?  Proxy-only.

Needs the WIFI_PCIE_LINK m1n1 image at `Running proxy` (no guest).  Disk access is
READ-ONLY (m1n1 nvme_read of a few LBAs of namespace 1); no write, no flush.
Sequence, each step recorded (fsync'd receipt, flushed STEP lines):
  1. reference: nvme_init, read LBAs, hash, ANS status, nvme_shutdown
  2. G2 order:  pcie_init (rail, refclk, link), nvme_init, read, hash, status,
                nvme_shutdown            -> must equal the reference
  3. ANS live:  nvme_init, pcie_shutdown + pcie_init while ANS is up, read, hash,
                status, nvme_shutdown    -> must equal the reference
  4. pcie_shutdown
Verdict SSD_UNAFFECTED when every hash matches and every nvme_read returned OK.
The G2 launch uses order 2 (P_PCIE_INIT before hv_init, ANS brought up later by
map_pci); order 3 covers a link re-train while ANS runs.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import adt_raw  # noqa: E402
import wbt000b_wlan_power as wb  # noqa: E402

LBAS = (0, 1, 2, 34, 2048)          # GPT header area + first usual partition start
BLOCK = 4096                        # ANS namespace 1 block size (bench log EXP2429)
ANS_REGS = {"csts": 0x1C, "boot_status": 0x1300}   # appleans common/ans_direct.h


def ans_status(p, ctrl_base):
    out = {}
    for name, off in ANS_REGS.items():
        before = p.get_exc_count()
        v = p.read32(ctrl_base + off)
        out[name] = {"value": hex(v), "fault": p.get_exc_count() != before}
    return out


def read_lbas(p, readmem, bfr):
    digests, rcs = [], []
    for lba in LBAS:
        rcs.append(p.nvme_read(1, lba, bfr))
        digests.append(hashlib.sha256(readmem(bfr, BLOCK)).hexdigest())
    return {"rc": rcs, "sha256": digests}


def run(p, readmem, bfr, ctrl_base, rec: wb.Recorder) -> dict:
    def phase(name, fn):
        rec.begin(name)
        res = fn()
        rec.end(name, res)
        return res

    def nvme_session(tag):
        ok = phase(f"{tag}_nvme_init", lambda: {"rc": p.nvme_init()})
        r = phase(f"{tag}_read", lambda: read_lbas(p, readmem, bfr))
        s = phase(f"{tag}_ans_status", lambda: ans_status(p, ctrl_base))
        phase(f"{tag}_nvme_shutdown", lambda: {"rc": p.nvme_shutdown()})
        return ok, r, s

    _, ref, _ = nvme_session("ref")
    phase("g2_pcie_init", lambda: {"rc": p.pcie_init()})
    _, g2, _ = nvme_session("g2")
    phase("live_nvme_init", lambda: {"rc": p.nvme_init()})
    phase("live_pcie_shutdown", lambda: {"rc": p.pcie_shutdown()})
    phase("live_pcie_init", lambda: {"rc": p.pcie_init()})
    live = phase("live_read", lambda: read_lbas(p, readmem, bfr))
    phase("live_ans_status", lambda: ans_status(p, ctrl_base))
    phase("live_nvme_shutdown", lambda: {"rc": p.nvme_shutdown()})
    phase("final_pcie_shutdown", lambda: {"rc": p.pcie_shutdown()})

    reads_ok = all(rc == 1 for r in (ref, g2, live) for rc in r["rc"])
    same = ref["sha256"] == g2["sha256"] == live["sha256"]
    rec.set(verdict="SSD_UNAFFECTED" if reads_ok and same else
            ("SSD_READ_FAILED" if not reads_ok else "SSD_DATA_DIFFERS"))
    return rec.receipt


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--confirm-experiment", required=True)
    ap.add_argument("--proxyclient", type=Path, required=True)
    ap.add_argument("--output", type=Path, required=True)
    a = ap.parse_args(argv)
    if not a.confirm_experiment.startswith("WBT"):
        ap.error("a WBT experiment id is required")
    if a.output.exists():
        ap.error("refusing to overwrite existing evidence")
    a.output.parent.mkdir(parents=True, exist_ok=True)
    rec = wb.Recorder(a.output)
    rec.set(experiment=a.confirm_experiment, lbas=list(LBAS))
    sys.path.insert(0, str(a.proxyclient.resolve()))
    from m1n1.proxy import UartInterface, M1N1Proxy, GUARD  # noqa: E402
    from m1n1.proxyutils import ProxyUtils, bootstrap_port  # noqa: E402
    iface = UartInterface()
    p = M1N1Proxy(iface, debug=False)
    bootstrap_port(iface, p)
    u = ProxyUtils(p)
    nodes = adt_raw.parse(u.adt.build())
    ctrl = adt_raw.translate(nodes, "/arm-io", adt_raw.regs(nodes, "/arm-io/ans")[3][0])
    rec.set(ans_controller=hex(ctrl))
    bfr = u.memalign(0x4000, BLOCK)
    p.set_exc_guard(GUARD.SKIP | GUARD.SILENT)
    try:
        r = run(p, iface.readmem, bfr, ctrl, rec)
    finally:
        p.set_exc_guard(GUARD.OFF)
        u.free(bfr)
    rec.say(f"{r['verdict']} -> {a.output}")
    return 0 if r["verdict"] == "SSD_UNAFFECTED" else 3


if __name__ == "__main__":
    sys.exit(main())
