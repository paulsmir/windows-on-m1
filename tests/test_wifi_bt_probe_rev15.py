"""AppleBcmProbe rev 15 (EXP2515): brcmfmac host-memory ring indices and preinit order."""
import re
import unittest
from pathlib import Path

SRC = "".join((Path(__file__).resolve().parents[1] / "drivers/wireless/windows/bcmbus" / f).read_text() for f in ("BcmBus.h", "BcmBus.c"))


def body(name):
    i = SRC.index(name + "(_In_")
    return SRC[i:SRC.index("\n}\n", i)]


class Rev15(unittest.TestCase):
    def test_four_hostaddr_blocks_written_in_dma_mode(self):
        up = body("static VOID BcmMsgbufUp")
        for f in ("H2D_W", "H2D_R", "D2H_W", "D2H_R"):
            self.assertEqual(len(re.findall(r"BCM_RI_%s_IDX_HOSTADDR(?: \+ 4)?," % f, up)), 2, f)
        self.assertIn("(Ctx->StageMask & STAGE_DMA_IDX) && (Ctx->ShFlags & BCM_SH_DMA_INDEX)", up)
        self.assertIn("bcm_mb_set_dma_indices(&Ctx->Mb, maxSub, maxCompl, sz)", up)

    def test_ring_indices_only_through_idx_helpers(self):
        for line in SRC.splitlines():
            if re.search(r"BcmTcm(Rd|Wr)16\([^)]*(w_idx_addr|r_idx_addr)", line):
                self.fail(line)

    def test_preinit_order_mask_then_hostready_after_posts(self):
        up = body("static VOID BcmMsgbufUp")
        posts = up.index("BcmRingBell(Ctx, cs);")
        tail = up[posts:]
        i_mask = tail.index("BcmPcie2Wr(Ctx, Ctx->MbMaskReg, Ctx->MbIntBits);")
        i_rdy = tail.index("BcmPcie2Wr(Ctx, Ctx->H2dMb1, 1);")
        self.assertLess(i_mask, i_rdy)
        self.assertLess(tail.index("STAGE_PREINIT_ORDER"), i_mask)

    def test_first_mailbox_value_recorded(self):
        self.assertIn("InterlockedCompareExchange(&ctx->FirstMbInt, (LONG)st, 0)", SRC)
        self.assertIn('L"FirstMbInt"', SRC)


if __name__ == "__main__":
    unittest.main()
