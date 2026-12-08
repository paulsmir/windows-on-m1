"""Wom1G3PrivatePhase v2 (one process per receipt + TvbGrow internals) is a measurement class: compiled out of standing."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/render-admission/src"


class PrivatePhaseV2Wiring(unittest.TestCase):
    def test_compiled_out_by_default(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A standing build must keep the v1 receipt (216 bytes) and no v2 timer; v2 is only built with ADMISSION_G3_PHASE_V2=1.
        """
        h = (SRC / "gpuva_g3_private.h").read_text()
        self.assertIn("#ifndef ADMISSION_G3_PHASE_V2\n#define ADMISSION_G3_PHASE_V2 0\n#endif", h)
        self.assertIn("C_ASSERT(sizeof(ADMISSION_G3_PRIVATE_PHASE_TAIL) == 40);", h)
        c = (SRC / "gpuva_g3_windows.c").read_text()
        # every v2 statement sits under the switch: the TvbGrow timers, the per-process reset and the v2 write
        for needle in ("cost->LeaseTicks+=", "cost->BrokerTicks+=", "state->PrivatePhaseTail.CurrentPid=pidNow",
                       "ph_out.Version=2u;"):
            i = c.index(needle)
            before = c[:i]
            self.assertGreater(before.rfind("#if ADMISSION_G3_PHASE_V2"), before.rfind("#endif"), needle)
        self.assertIn("if (ph_write) AdmissionRecordG3PrivatePhase(adapter,&ph_out,sizeof(ph_out));", c)  # the v1 write stays

    def test_tvb_cost_threaded(self):
        c = (SRC / "gpuva_g3_windows.c").read_text()
        self.assertIn("AdmissionG3TvbGrow(p,&view,AppleAgxG4TvbBlocksForSize(q.Width,q.Height),&ph_tvb)", c)
        self.assertIn("reason=AdmissionG3TvbMapBlock(p,view,m->Blocks,cost);", c)
        self.assertEqual(len(re.findall(r"AdmissionG3TvbGrow\(", c)), 2)   # definition + the one escape call


if __name__ == "__main__":
    unittest.main()
