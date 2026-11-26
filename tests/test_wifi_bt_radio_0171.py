"""0.1.71.0 (EXP2970: after a software radio Off -> On Wi-Fi never reconnects in that boot).
WDI_TASK_SET_RADIO_STATE must be followed by the unsolicited WDI_INDICATION_RADIO_STATUS, which
"is sent both when a software radio change is triggered by the host and when a hardware radio
state change is detected by the adapter" (learn.microsoft.com oid-wdi-task-set-radio-state,
ndis-status-wdi-indication-radio-status).  0.1.70.1 sent only SET_RADIO_STATE_COMPLETE, so the
host's radio state never left On (WinRT read On right after Off), the On request was a no-op for
the host and the firmware stayed C_DOWN.  The plan / reported state are host-tested in
test_bcm_msgbuf.c test_radio_state."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MINI = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()


def body(src, start):
    i = src.index(start)
    j = src.index("\n}\n", i)
    return src[i:j]


def case(src, label):
    i = src.index(label)
    j = src.index("            break;\n        }\n", i)
    return src[i:j]


class Radio0171(unittest.TestCase):
    def test_radio_task_indicates_radio_status_then_completes(self):
        c = case(MINI, "        case WLAN_WORK_RADIO: {")
        self.assertIn("bcm_radio_action(work->Arg, was ? 1u : 0u)", c)
        self.assertIn("bcm_radio_reported(work->Arg, was ? 1u : 0u, NT_SUCCESS(st) ? 1 : 0)", c)
        # every branch (keep / up / down, success or failure) reports, then completes the task
        rs = c.index("WlanIndicateRadioStatus(device, now)")
        cp = c.index("WDI_INDICATION_SET_RADIO_STATE_COMPLETE")
        self.assertLess(rs, cp)
        self.assertNotRegex(c[:rs], r"\b(return|break|goto)\b")

    def test_radio_status_indication_contents(self):
        f = body(MINI, "static VOID WlanIndicateRadioStatus(")
        self.assertIn("d.RadioState.HardwareState = TRUE;", f)
        self.assertIn("d.RadioState.SoftwareState = SoftwareOn ? TRUE : FALSE;", f)
        self.assertIn("GenerateWdiIndicationRadioStatusFromIhv(&d, sizeof(WDI_MESSAGE_HEADER), &ctx, &len, &buf)", f)
        self.assertIn("WifiDeviceReceiveIndication(Device, WDI_INDICATION_RADIO_STATUS, mem);", f)
        # unsolicited: TransactionId 0.  0.1.71.1 (EXP2975: with the station port the host kept
        # its radio state On): PortId WDI_PORT_ANY, as Microsoft's WDI sample
        # (Windows-driver-samples network/wlan/WDI, WDI_Common.c wdiext_IndicateRadioStatus ->
        # wdi_UnsolicitedIndication(bAdapterObj TRUE) -> PortId = WDI_PORT_ANY)
        self.assertIn("m->TransactionId = 0;", f)
        self.assertIn("m->PortId = WDI_PORT_ANY;", f)
        self.assertNotIn("WifiAdapterGetPortId", f)
        self.assertIn("FreeGenerated(buf);", f)

    def test_d0_follows_the_host_software_state(self):
        d0 = body(MINI, "NTSTATUS WlanEvtD0EntryPostInterruptsEnabled(")
        self.assertIn("if (bcm_radio_d0_up((ULONG)InterlockedCompareExchange(&w->SwRadioOn, 0, 0)))", d0)
        self.assertIn("(VOID)WlanRadioUp(Device);", d0)
        self.assertIn("if (bcm_radio_d0_indicate(w->RadioOn ? 1u : 0u, (ULONG)InterlockedCompareExchange(&w->RadioReported, 0, 0)))", d0)
        self.assertIn("WlanIndicateRadioStatus(Device, w->RadioOn ? 1u : 0u);", d0)
        c = case(MINI, "        case WLAN_WORK_RADIO: {")
        self.assertIn("InterlockedExchange(&w->SwRadioOn, work->Arg ? 1 : 0);", c)
        f = body(MINI, "static VOID WlanIndicateRadioStatus(")
        self.assertIn("InterlockedExchange(&w->RadioReported, SoftwareOn ? 1 : 0);", f)
        self.assertIn("w->SwRadioOn = 1;", MINI)
        self.assertIn("w->RadioReported = (LONG)BCM_RADIO_NONE;", MINI)

    def test_per_task_ring(self):
        c = case(MINI, "        case WLAN_WORK_RADIO: {")
        self.assertIn("bcm_radio_ring_push(&w->RadioRing, work->Hdr.PortId, work->Hdr.TransactionId, work->Arg,", c)
        self.assertLess(c.index("bcm_radio_ring_push("), c.index("WDI_INDICATION_SET_RADIO_STATE_COMPLETE"))
        self.assertIn("bcm_radio_ring_init(&w->RadioRing);", MINI)
        self.assertIn('BcmWriteReceiptBinary(Device, L"WlanRadioTaskRing", (PVOID)w->RadioRing.e, (ULONG)sizeof(w->RadioRing.e));', MINI)
        self.assertIn('BcmWriteReceipt(Device, L"WlanRadioTaskSeq", w->RadioRing.seq);', MINI)

    def test_receipts(self):
        for r in ("WlanRadioStatusInds", "WlanRadioStatusLast", "WlanRadioStatusGen", "WlanRadioTaskLast",
                  "WlanRadioTaskOps"):
            self.assertIn('L"%s"' % r, MINI)

    def test_radio_off_leaves_no_stale_link(self):
        c = case(MINI, "        case WLAN_WORK_RADIO: {")
        # the host disconnects before radio off (oid-wdi-task-set-radio-state); if it did not,
        # the link is dropped and the host told, as for any loss, before C_DOWN
        self.assertIn("WlanIndicateDisassociation(device, w->ConnPort, WDI_ASSOC_STATUS_RADIO_OFF)", c)
        self.assertLess(c.index("WDI_ASSOC_STATUS_RADIO_OFF"), c.index("3u /* BRCMF_C_DOWN */"))


if __name__ == "__main__":
    unittest.main()
