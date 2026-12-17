"""AppleBcmProbe rev 16 (R5): brcmf_c_preinit_dcmds order, MAC/cal never in receipts,
explicit DMA window bound before any ring is described to the dongle."""
import re
import unittest
from pathlib import Path

SRC = "".join((Path(__file__).resolve().parents[1] / "drivers/wireless/windows/bcmbus" / f).read_text() for f in ("BcmBus.h", "BcmBus.c"))


def body(sig):
    i = SRC.index(sig, SRC.index("BcmBus implementation"))
    return SRC[i:SRC.index("\n}\n", i)]


class Rev16(unittest.TestCase):
    def test_preinit_order(self):
        b = body("static VOID BcmPreinit(")
        seq = ['"cur_etheraddr", zero, 6', '"cur_etheraddr", Ctx->Mac, 6', "BCM_C_GET_REVINFO",
               "STAGE_BLOBS", '"clmload"', '"txcapload"', '"calload"', '"clmver"', '"mpc"',
               "BCM_C_SET_SCAN_CHANNEL_TIME", "BCM_C_SET_SCAN_UNASSOC_TIME", '"txbf"', '"country"',
               '"event_msgs"']
        pos = [b.index(t) for t in seq]
        self.assertEqual(pos, sorted(pos))

    def test_identity_receipts_are_booleans(self):
        b = body("static VOID BcmPreinit(")
        self.assertIn('L"MacNvramApplied"', b)
        self.assertIn('L"MacMatches"', b)
        ident = b[b.index('"cur_etheraddr", zero, 6'):b.index("BCM_C_GET_REVINFO")]
        for line in ident.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"\bout\b|Ctx->Mac", line)
        self.assertEqual(ident.count("RtlSecureZeroMemory(out, 6);"), 2)
        for line in b.splitlines():
            if "BcmWriteReceipt" in line:
                self.assertNotRegex(line, r"Ctx->Mac|\bcal\b", line)

    def test_cal_blob_only_length(self):
        b = body("static VOID BcmPreinit(")
        self.assertIn('BcmWriteReceipt(Device, L"CalLen", len);', b)
        self.assertIn("RtlSecureZeroMemory(cal, 8192);", b)

    def test_window_bound_before_rings(self):
        b = body("static VOID BcmMsgbufUp(")
        self.assertLess(b.index('L"MsgbufStatus", 7'), b.index("BCM_RM_BASE_ADDR"))
        self.assertLess(b.index('L"MsgbufStatus", 8'), b.index("BCM_RM_BASE_ADDR"))
        self.assertIn("Ctx->CbLa + Ctx->Mb.total > (ULONGLONG)wb + wl", b)

    def test_ioctl_reposts_consumed_buffers(self):
        b = body("\nNTSTATUS BcmIoctl(")
        # W2 rev 5: the consumed response buffer and any deferred event buffers go back
        # through BcmRepostDeferred (BcmPostBuffers under CtrlLock)
        self.assertIn("BcmRepostDeferred(Ctx, 1u << (id - 1));", b)
        self.assertIn("KeClearEvent(&Ctx->IoctlDone);", b)


if __name__ == "__main__":
    unittest.main()
