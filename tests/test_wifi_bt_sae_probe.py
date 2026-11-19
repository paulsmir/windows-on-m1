"""U-FW bench probe (TEST package only): the private IOCTL's access check and the password's
lifetime.  The request checks, the brcmf_wsec_pmk_le layout and the outcome tracker are
host-tested in drivers/wireless/common/tests/test_bcm_sae.c."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MINI = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.cpp").read_text()
BUS = (ROOT / "drivers/wireless/windows/bcmbus/BcmBus.c").read_text()
INF = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.inf").read_text(errors="replace")
PROJ = (ROOT / "drivers/wireless/windows/miniport/AppleBcmWlan.vcxproj").read_text()
TOOL = (ROOT / "drivers/wireless/windows/tools/saetest/bcmsaetest.c").read_text()

SECRET = re.compile(r"\b(pass|Pass|Pmk|pmk|ssid|Ssid|Bssid|SaeBssid|Req)\b")
EMIT = re.compile(r"\b(BcmWriteReceipt\w*|BcmBusTrace|DbgPrint\w*|KdPrint|BcmStage|TraceLogging\w*)\s*\(")


def body(src, name):
    m = re.search(r"\n[^\n]*\b" + re.escape(name) + r"\([^;{]*\)\s*\{.*?\n\}\n", src, re.S)
    assert m, name
    return m.group(0)


class AccessCheck(unittest.TestCase):
    def test_control_device_admits_only_system_and_administrators(self):
        cdo = body(MINI, "WlanSaeCdoCreate")
        self.assertIn('L"D:P(A;;GA;;;SY)(A;;GA;;;BA)"', MINI)     # SDDL_DEVOBJ_SYS_ALL_ADM_ALL
        self.assertIn("WdfControlDeviceInitAllocate(", cdo)
        self.assertIn("FILE_DEVICE_SECURE_OPEN", cdo)            # namespace opens are checked too
        self.assertIn("WdfDeviceInitSetExclusive(init, TRUE)", cdo)
        self.assertIn("WdfDeviceIoBuffered", cdo)
        self.assertIn("WdfControlFinishInitializing(", cdo)
        # the IOCTL needs a handle opened for read and write
        self.assertRegex(MINI, r"CTL_CODE\(FILE_DEVICE_UNKNOWN, 0x9A0, METHOD_BUFFERED, "
                               r"FILE_READ_ACCESS \| FILE_WRITE_ACCESS\)")

    def test_handler_checks_code_size_mode_and_content(self):
        h = body(MINI, "WlanSaeEvtIoctl")
        self.assertIn("IoControlCode != IOCTL_BCM_SAE_TEST", h)
        self.assertIn("WdfRequestGetRequestorMode(Request) != UserMode", h)
        self.assertIn("InputBufferLength != sizeof(bcm_sae_req)", h)
        self.assertIn("OutputBufferLength != sizeof(bcm_sae_res)", h)
        self.assertIn("bcm_sae_req_check(&p->Req, sizeof(p->Req))", h)
        self.assertIn("InterlockedCompareExchangePointer(&w->SaeProbe, p, NULL)", h)

    def test_control_device_lifetime(self):
        self.assertIn("WlanSaeCdoCreate(Device", body(MINI, "WlanEvtPrepareHardware"))
        self.assertIn("WlanSaeCdoDelete(", body(MINI, "WlanEvtReleaseHardware"))


class PasswordLifetime(unittest.TestCase):
    def test_system_buffer_zeroed_before_anything_else(self):
        h = body(MINI, "WlanSaeEvtIoctl")
        copy = h.index("RtlCopyMemory(&p->Req, in, sizeof(p->Req))")
        zero = h.index("RtlSecureZeroMemory(in, InputBufferLength)")
        self.assertLess(copy, zero)
        between = h[copy:zero]
        self.assertNotRegex(between, r"\b(if|return|goto|WdfRequestComplete\w*)\b")
        # every completion after the copy follows the zeroing
        for m in re.finditer(r"WdfRequestComplete\w*\(", h):
            if m.start() > copy:
                self.assertGreater(m.start(), zero)

    def test_probe_memory_non_paged_and_wiped(self):
        h = body(MINI, "WlanSaeEvtIoctl")
        self.assertIn("ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WLAN_SAE_PROBE)", h)
        f = body(MINI, "WlanSaeRelease")
        self.assertLess(f.index("RtlSecureZeroMemory(p, sizeof(*p))"), f.index("ExFreePool(p)"))
        self.assertEqual(MINI.count("ExFreePool(p)"), 1)

    def test_password_zeroed_after_build_and_after_the_ioctl(self):
        run = body(MINI, "WlanSaeRun")
        b = run.index("bcm_wsec_pmk_build(p->Pmk, sizeof(p->Pmk), p->Req.pass, p->Req.pass_len, BCM_WSEC_PASSPHRASE)")
        z = run.index("RtlSecureZeroMemory(p->Req.pass, sizeof(p->Req.pass))")
        self.assertLess(b, z)
        self.assertNotRegex(run[b:z].split("\n", 1)[1], r"\S")      # the very next line
        j = body(BUS, "BcmBusSaeJoin")
        i = j.index("BcmIoctl(Ctx, BCM_C_SET_WSEC_PMK, Pmk")
        nxt = j[i:].split("\n")[1:3]
        self.assertIn("RtlSecureZeroMemory(Pmk, BCM_WSEC_PMK_LEN);", nxt[0])
        self.assertIn("BcmScrubIoctlBuffers(Ctx);", nxt[1])
        self.assertIn("out:\n    RtlSecureZeroMemory(Pmk, BCM_WSEC_PMK_LEN);", j)
        # the clear: brcmf_set_pmk(ifp, NULL, 0) after the probe
        self.assertIn("BcmBusSaeClear(bus, (LONG *)&p->Res.clear_fw)", run)
        self.assertIn("bcm_wsec_pmk_build(pmk, sizeof(pmk), NULL, 0, 0)", body(BUS, "BcmBusSaeClear"))

    def test_no_secret_reaches_a_receipt_trace_or_print(self):
        for src, names in ((MINI, ("WlanSaeEvtIoctl", "WlanSaeRun", "WlanSaeEvent", "WlanSaeReceipts",
                                   "WlanSaeRelease", "WlanSaeCdoCreate")),
                           (BUS, ("BcmBusSaeJoin", "BcmBusSaeClear", "BcmBusSaeFormTwo"))):
            for n in names:
                for line in body(src, n).splitlines():
                    if EMIT.search(line):
                        self.assertNotRegex(line, SECRET, n + ": " + line)

    def test_receipt_names(self):
        names = set(re.findall(r'L"(Sae\w+)"', MINI + BUS))
        for n in names:
            self.assertNotIn("Ssid", n)
            self.assertNotIn("Pass", n)
        for need in ("SaeTestBuild", "SaeTestRuns", "SaeTestReject", "SaeTestStep", "SaeTestVerdict",
                     "SaeTestAssocStatus", "SaeTestSupStatus", "SaeTestStaFlags", "SaeTestTotalMs",
                     "SaeProbeAuthStatus", "SaeProbeMgmtFrame", "SaeProbeEvMax"):
            self.assertIn(need, names)

    def test_firmware_side_captures_sealed_once_a_probe_starts(self):
        # review point 1: no generic capture holds request payloads (BcmBusTrace = kind, class,
        # 16-bit aux, ms); the firmware's own console ring and trap dumps could echo the network
        # name, so they are sealed from the first probe until the driver unloads
        tr = body(BUS, "BcmBusTrace")
        self.assertIn("bcm_ktrace_add(&Ctx->KTrace, Kind, Cls, Aux,", tr)
        io = body(BUS, "BcmIoctl")
        self.assertNotRegex(io, r"BcmBusTrace\s*\(|BcmWriteReceipt\w*\(")
        j = body(BUS, "BcmBusSaeJoin")
        self.assertLess(j.index("InterlockedExchange(&Ctx->SaeSealed, 1);"), j.index("BCM_C_SET_WSEC_PMK"))
        self.assertLess(j.index("InterlockedExchange(&Ctx->SaeSealed, 1);"), j.index('"join"'))
        con = body(BUS, "BcmConsoleTail")
        first = con.split("{", 1)[1]
        self.assertLess(first.index("SaeSealed"), first.index("BcmTcmRd32"))
        self.assertRegex(BUS, r"!Ctx->HostTrapDumped && !InterlockedCompareExchange\(&Ctx->SaeSealed, 0, 0\)")
        self.assertRegex(BUS, r"else if \(InterlockedCompareExchange\(&Ctx->SaeSealed, 0, 0\)\) \{\n\s+BcmWriteReceipt\(Device, L\"FwTrapRecordSealed\", 1\);")
        self.assertNotIn("SaeSealed, 0)", BUS.replace("InterlockedCompareExchange(&Ctx->SaeSealed, 0, 0)", ""))

    def test_event_capture_keeps_no_address_in_receipts(self):
        ev = body(MINI, "WlanSaeEvent")
        self.assertIn("bcm_sae_track_event(", ev)
        self.assertIn("KeSetEvent(&w->SaeEvent", ev)


class Package(unittest.TestCase):
    def test_test_identity(self):
        self.assertRegex(INF, r"DriverVer\s*=\s*[0-9/]+,0\.1\.70\.99\b")
        self.assertIn("TEST U-FW", INF)
        self.assertIn('BcmWriteReceipt(Device, L"SaeTestBuild", 1)', MINI)
        self.assertIn(r"..\..\common\bcm_sae.c", PROJ)
        self.assertIn("BCM_E_PSK_SUP}", BUS)                    # the link event set has PSK_SUP

    def test_form_two_is_get_only(self):
        f = body(BUS, "BcmBusSaeFormTwo")
        self.assertNotRegex(f, r"BcmSetVar|BCM_C_SET_VAR")
        self.assertIn('L"SaeProbeNow"', MINI)


class Tool(unittest.TestCase):
    def test_echo_off_locked_zeroed_no_files(self):
        self.assertIn("_getwch()", TOOL)
        # architect: the network name is visible while typed, the password is not
        self.assertIn('read_typed(L"Network name: ", b->req.ssid, sizeof(b->req.ssid), &b->req.ssid_len, 1)', TOOL)
        self.assertIn('read_typed(L"Password (not shown): ", b->req.pass, BCM_SAE_PASS_MAX, &b->req.pass_len, 0)', TOOL)
        self.assertIn("if (echo)\n            _putwch((wchar_t)c);", TOOL)
        self.assertNotRegex(TOOL, r"\b(fgets|gets_s|scanf|ReadConsole\w*|_getws\w*|fopen|_wfopen|WriteFile|RegSetValue\w*)\b")
        self.assertIn("VirtualLock(", TOOL)
        self.assertIn("SecureZeroMemory(", TOOL)
        self.assertIn(r'L"\\\\.\\AppleBcmWlanSaeTest"', TOOL)
        for line in TOOL.splitlines():
            if re.search(r"\b(w?printf|fwprintf|fprintf|puts|_putws)\s*\(", line):
                self.assertNotRegex(line, r"\b(ssid|pass|req->ssid|req->pass)\b", line)


if __name__ == "__main__":
    unittest.main()
