"""G3c DMA window plan for the wireless PCIe functions, derived from data only.

The window is an identity view: IOVA == guest IPA for exactly the guest RAM that
Windows can address below 4 GiB (the low DRAM window of the guest layout), each
16 KiB DART page pointing at the PA that stage 2 backs it with.  Windows then uses
ordinary 32-bit DMA (logical address == guest physical address); no carve-out and
no Windows-visible IOMMU.

Everything comes from config/wireless-machines.json (machine row: DART geometry,
SID, RID2SID size, MSI doorbell, ADT IOVA range) and config/j313-guest-layout.json
(the low DRAM window).  No SoC constant lives here; a new machine is a new row.

    python3 tools/wifi_bt/g3c_dma_plan.py --machine j313
"""
from __future__ import annotations

import argparse
import json
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RID2SID_VALID = 1 << 31
RID2SID_SID_SHIFT = 16
DART_PTE_BYTES = 8


def h(v) -> int:
    return int(v, 16) if isinstance(v, str) else int(v)


@dataclass
class Plan:
    window_iova: int
    window_size: int
    window_pa: int
    page_size: int
    l2_tables: int
    l1_tables: int
    table_bytes: int
    table_bytes_worst: int
    rid2sid: list[tuple[int, int]] = field(default_factory=list)
    sid: int = 0
    irq_routes_added: int = 0
    excluded: dict[str, tuple[int, int]] = field(default_factory=dict)

    def as_dict(self) -> dict:
        return {
            "window": {"iova": hex(self.window_iova), "size": hex(self.window_size),
                       "pa": hex(self.window_pa), "identity": True},
            "dart_tables": {"l1": self.l1_tables, "l2": self.l2_tables,
                            "bytes": self.table_bytes, "bytes_worst": self.table_bytes_worst},
            "rid2sid": [{"rid": hex(r), "value": hex(v)} for r, v in self.rid2sid],
            "sid": self.sid,
            "irq_routes_added": self.irq_routes_added,
            "must_not_overlap": {k: [hex(a), hex(b)] for k, (a, b) in self.excluded.items()},
        }


def overlaps(a0: int, a1: int, b0: int, b1: int) -> bool:
    return a0 < b1 and b0 < a1


def plan(machine: dict, layout: dict) -> Plan:
    dart, pcie, seg = machine["dart"], machine["pcie"], machine["guest_pci_segment"]
    page = h(dart["page_size"])
    ias = 1 << dart["ias_bits"]
    oas = 1 << dart["oas_bits"]
    l2_span = (page // DART_PTE_BYTES) * page          # 2048 PTEs x 16 KiB = 32 MiB
    ttbr_span = 1 << dart["ttbr_span_bits"]

    iova, size, pa = h(layout["low_mem_ipa"]), h(layout["low_mem_size"]), h(layout["low_mem_pa"])
    end = iova + size
    if iova % page or size % page or pa % page:
        raise ValueError("window is not DART-page aligned")
    if end > ias:
        raise ValueError("window exceeds the DART input address space")
    if pa + size > oas:
        raise ValueError("window PA exceeds the DART output address space")
    vm0 = h(dart["vm_base"])
    if iova < vm0 or end > vm0 + h(dart["vm_size"]):
        raise ValueError("window outside the ADT vm-base/vm-size IOVA range")
    if end > ttbr_span:
        raise ValueError("window needs more than TTBR0")

    win = h(seg["mem32_window"]["base"])
    excluded = {
        # an upstream request inside the root port's memory window is routed back
        # downstream (peer-to-peer) and never reaches the DART
        "root_port_mem32_window": (win, win + h(seg["mem32_window"]["size"])),
        # MSI writes to the doorbell page are claimed by the port, not translated
        "msi_doorbell_page": (h(pcie["msi_address"]) & ~(page - 1),
                              (h(pcie["msi_address"]) & ~(page - 1)) + page),
        "guest_ecam": (h(seg["ecam_ipa"]), h(seg["ecam_ipa"]) + ((seg["bus_end"] + 1) << 20)),
    }
    for name, (a, b) in excluded.items():
        if overlaps(iova, end, a, b):
            raise ValueError(f"window overlaps {name}")

    l2 = (end - 1) // l2_span - iova // l2_span + 1
    l1 = dart["ttbr_count"]                             # m1n1 dart_init allocates every TTBR's L1
    tables = (l1 + l2) * page
    worst = (l1 + l2) * 2 * page                        # 16 KiB alignment slack per memalign

    sid = dart["sid"]
    if sid >= dart["max_sid_count"]:
        raise ValueError("SID outside the DART stream count")
    bus = pcie["bus"]
    rid2sid = []
    for fn in (pcie["wlan_function"], pcie["bt_function"]):
        rid = (bus << 8) | fn                           # device 0
        rid2sid.append((rid, RID2SID_VALID | (sid << RID2SID_SID_SHIFT) | rid))
    if len(rid2sid) > pcie["rid2sid_entries"]:
        raise ValueError("RID2SID table too small")

    return Plan(iova, size, pa, page, l2, l1, tables, worst, rid2sid, sid, 0, excluded)


def load(machine: str) -> tuple[dict, dict]:
    m = json.loads((ROOT / "config/wireless-machines.json").read_text())["machines"][machine]
    layout = json.loads((ROOT / "config/j313-guest-layout.json").read_text())
    return m, layout


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--machine", default="j313")
    a = ap.parse_args()
    print(json.dumps(plan(*load(a.machine)).as_dict(), indent=2))


if __name__ == "__main__":
    main()
