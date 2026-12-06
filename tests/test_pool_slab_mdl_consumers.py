"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Relaxed-contiguity slabs (Wom1PoolRelaxed) break the old layout "slot i = MDL pages i*16 .. +15": a relaxed slab's 64 KiB block can
lie anywhere in its page MDL. Every consumer of a slab's MDL or of a CPU mapping by slot offset was audited (2026-12-06, list below);
only AdmissionPoolZeroLease needed the per-run treatment (AdmissionPoolRelaxedBlockPositions + one IoBuildPartialMdl per run). A NEW
consumer of slab MDLs (another ->Handle use, MDL virtual-address arithmetic, partial MDL, locked-page mapping, PFN-array read) changes
the counts pinned here and must be audited and added to the list before this test passes.
Audit (pool_windows.c unless named): WasteOf (byte count only: safe); AdmissionPoolRelaxedSlab (Pa from sorted blocks: safe);
AllocSlab contiguous/chunked (slot*16 by construction: safe); FreeSlab (whole MDL freed: safe); CommitRun MAP_AT by Pa (safe);
SlotOf bookkeeping (slot index only: safe); ZeroLease/ZeroPages (per-run partial MDLs: treated); TvbTake GuestIpa = Pa (safe);
demand CPU view MmMapIoSpaceEx of the window IPA (window offsets, not slab MDLs: safe); PoolCpu MmMapLockedPagesSpecifyCache of the
legacy whole-pool MDL (non-demand path: not reachable for slabs); AllocProbe (its own MDLs: not slabs); gpuva_g3_windows.c TVB leases
(Slab presence only, IPA from TvbTake: safe); memory_runtime_windows.c / native_staging_windows.c (their own MDLs, not slabs);
present_windows.c Evidence->Handle (unrelated field); render_pool_slab.c (host slab bookkeeping, no MDL).
"""
from pathlib import Path
import re
import unittest

SRC = Path(__file__).resolve().parents[1] / "drivers/apple-agx/render-admission/src"
PATS = {"Handle": r"->Handle\b", "MdlVa": r"MmGetMdlVirtualAddress\(", "Partial": r"IoBuildPartialMdl\(",
        "MapLocked": r"MmMapLockedPagesSpecifyCache\(", "PfnArray": r"MmGetMdlPfnArray\(", "Slab": r"(->|\.)Slab\b"}
AUDITED = {"gpuva_g3_windows.c": {"Slab": 1}, "memory_runtime_windows.c": {"MdlVa": 1, "PfnArray": 1},
           "native_staging_windows.c": {"MapLocked": 1, "PfnArray": 4},
           "pool_windows.c": {"Handle": 7, "MapLocked": 2, "MdlVa": 1, "Partial": 1, "PfnArray": 7, "Slab": 7},
           "present_windows.c": {"Handle": 1}, "render_pool_slab.c": {"Slab": 6}}


def counts():
    res = {}
    for f in sorted(SRC.glob("*.c")):
        t = f.read_text(errors="replace")
        c = {k: len(re.findall(v, t)) for k, v in PATS.items()}
        c = {k: v for k, v in c.items() if v}
        if c:
            res[f.name] = c
    return res


class SlabMdlConsumers(unittest.TestCase):
    def test_every_consumer_is_audited(self):
        self.assertEqual(counts(), AUDITED)

    def test_lease_clear_is_the_only_slab_partial_mdl(self):
        t = (SRC / "pool_windows.c").read_text(errors="replace")
        self.assertEqual(len(re.findall(r"IoBuildPartialMdl\(", t)), 1)
        self.assertIn("AdmissionPoolRelaxedBlockPositions(", t)
        self.assertNotIn("Slot * (SIZE_T)ADMISSION_POOL_DEMAND_GRANULE", t)

    def test_planted_consumer_is_caught(self):
        c = counts()
        c["pool_windows.c"] = dict(c["pool_windows.c"], Partial=2)
        self.assertNotEqual(c, AUDITED)


if __name__ == "__main__":
    unittest.main()
