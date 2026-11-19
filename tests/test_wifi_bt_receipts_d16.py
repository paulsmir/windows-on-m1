"""D16 (receipts on demand) structural checks of the Wi-Fi bus driver and miniport.

The cache itself is host-tested in drivers/wireless/common/tests/test_bcm_receipt.c; this file
checks the wiring: the reviewed always-list (no silent growth), every value the driver reads
back from its own device key is in it, every registry writer is one of the known functions, and
the steady window opens after the start receipts and closes (with a publish) when the stop
begins."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RC = ROOT / "drivers/wireless/common/bcm_receipt.c"
BUS = ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c"
MINI = ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp"

REVIEWED_ALWAYS = [
    "DropLinkNow", "FaultInjectIoctlTimeout", "ScanSelfNow", "ReceiptNow", "ReceiptGen", "ReceiptWrites",
    "ReceiptCacheFull", "LiveReceipts",
    "FwTrap*", "DeviceGone*", "PrevFwTrap*", "IoctlFaultDue", "IoctlFaultDueSource", "IoctlTimeoutRun",
    "MbFwHalt", "StallSnap", "StallSnap2", "StallSnapAtMs", "StallOutAtSnap", "RecoverStopReset",
    "WlanD0ExitTarget", "StopReaders", "QuiesceChip", "ReleaseAfterDx", "ReleaseBmeOff", "StopPlan",
    "StopResetPath", "StopResetUsed", "FlrStatus", "FlrUs", "WdResetStatus", "WdResetChipOk",
]

# functions allowed to write the registry directly (everything else goes through the gate):
# the two gated writers and the publish; the stage marker (flushed, start/stop); the OTP and
# firmware-text receipts (start only); the FwTrapRecovery subkey (fault record, persisted)
DIRECT_WRITERS = {
    "BcmWriteReceipt", "BcmWriteReceiptBinary", "BcmBusPublishReceipts", "BcmStage",
    "BcmWriteReceiptString", "BcmWriteReceiptText", "BcmKeySetULong", "BcmFwTrapCopyValue",
    "BcmBusFwTrapRecover",
}


def always_list():
    body = re.search(r"bcm_receipt_always_list\[\] = \{(.*?)\};", RC.read_text(), re.S).group(1)
    return re.findall(r'"([^"]+)"', body)


def is_always(name, lst):
    for s in lst:
        if s.endswith("*"):
            if name.startswith(s[:-1]):
                return True
        elif name == s:
            return True
    return False


def enclosing_functions(src, needle_re):
    """name of the function around each match (the last top-level definition line before it)"""
    out = []
    defs = [(m.start(), m.group(1)) for m in
            re.finditer(r"^(?:static\s+)?(?:VOID|NTSTATUS|BOOLEAN|ULONG|int|void)\s*\n?(\w+)\(", src, re.M)]
    for m in re.finditer(needle_re, src):
        name = None
        for pos, fn in defs:
            if pos < m.start():
                name = fn
            else:
                break
        out.append(name)
    return out


class ReceiptsOnDemand(unittest.TestCase):
    def test_always_list_is_the_reviewed_one(self):
        self.assertEqual(always_list(), REVIEWED_ALWAYS)

    def test_triggers_consumed_by_writing_back_are_always(self):
        mini = MINI.read_text()
        read = set(re.findall(r'WlanReadVar\w*\(\w+, L"(\w+)"', mini))
        written0 = set(re.findall(r'BcmWriteReceipt\(\w+, L"(\w+)", 0\)', mini))
        consumed = read & written0
        self.assertTrue({"ScanSelfNow", "DropLinkNow", "FaultInjectIoctlTimeout", "ReceiptNow"} <= consumed)
        for n in consumed:
            self.assertTrue(is_always(n, REVIEWED_ALWAYS), n)

    def test_stop_record_read_back_at_next_start_is_always(self):
        body = re.search(r"BcmStopRecord\[BCM_STOP_RECORD_N\] = \{(.*?)\};", BUS.read_text(), re.S).group(1)
        names = re.findall(r'L"(\w+)"', body)
        self.assertEqual(len(names), 7)
        for n in names:
            self.assertTrue(is_always(n, REVIEWED_ALWAYS), n)

    def test_only_known_functions_write_the_registry(self):
        for path in (BUS, MINI):
            src = path.read_text()
            fns = enclosing_functions(src, r"WdfRegistryAssign\w+\(|ZwSetValueKey\(")
            for fn in fns:
                self.assertIn(fn, DIRECT_WRITERS, f"{path.name}: {fn}")

    def test_receipt_writers_pass_the_gate(self):
        src = BUS.read_text()
        for fn in ("BcmWriteReceipt", "BcmWriteReceiptBinary"):
            body = re.search(r"\nVOID " + fn + r"\(.*?\n\}\n", src, re.S).group(0)
            self.assertIn("BcmReceiptCached(", body, fn)

    def test_steady_window_and_publish(self):
        mini = MINI.read_text()
        d0e = re.search(r"NTSTATUS WlanEvtD0EntryPostInterruptsEnabled\(.*?\n\}\n", mini, re.S).group(0)
        self.assertIn("BcmBusReceiptsSteady(Device, TRUE)", d0e)
        self.assertLess(d0e.index("WlanWriteCounters(Device)"), d0e.index("BcmBusReceiptsSteady(Device, TRUE)"))
        d0x = re.search(r"NTSTATUS WlanEvtD0ExitPreInterruptsDisabled\(.*?\n\}\n", mini, re.S).group(0)
        self.assertLess(d0x.index("WlanStopClientReaders(w)"), d0x.index("BcmBusReceiptsSteady(Device, FALSE)"))
        self.assertLess(d0x.index("BcmBusReceiptsSteady(Device, FALSE)"), d0x.index('L"WlanD0ExitTarget"'))
        tick = re.search(r"VOID WlanEvtLiveTimer\(.*?\n\}\n", mini, re.S).group(0)
        self.assertLess(tick.index("WlanWriteCounters(device)"), tick.index('L"ReceiptNow", 1'))
        self.assertIn("BcmBusPublishReceipts(device)", tick)
        bus = BUS.read_text()
        start = re.search(r"\nBcmBusPrepareHardware\(.*?\n\}\n", bus, re.S).group(0)
        self.assertLess(start.index("ReceiptSteady, 0"), start.index("BcmClearReceipts(Device)"))
        self.assertLess(start.index("BcmClearReceipts(Device)"), start.index("BcmReceiptsStart(Device, ctx)"))
        rs = re.search(r"static VOID BcmReceiptsStart\(.*?\n\}\n", bus, re.S).group(0)
        self.assertIn('L"LiveReceipts", 1,', rs)
        self.assertIn("(Ctx->ClientVersion & 0x10000u) ? 0u : 1u", rs)   # miniport 0, probe 1

    def test_stage_step_keeps_bench_per_second(self):
        stage = (ROOT / "tools/wifi_bt/wlan_mac_stage.py").read_text()
        self.assertIn("-Name LiveReceipts -PropertyType DWord -Value 1", stage)


if __name__ == "__main__":
    unittest.main()
