"""W3 variant 2 (manual country, user decision 2026-11-16 "Да, Франция вручную"): the
adapter property, the bus country step, and the gate that keeps active scan and every
transmit path closed unless the configured country was SET and read back exactly."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
W = ROOT / "drivers/wireless"
BUS = (W / "windows/bcmbus/BcmBus.c").read_text()
BUSH = (W / "windows/bcmbus/BcmBus.h").read_text()
MP = (W / "windows/miniport/AppleBcmWlan.cpp").read_text()
INF = (W / "windows/miniport/AppleBcmWlan.inf").read_text()
PROBE = (W / "windows/probe/AppleBcmProbe.c").read_text()


def body(src, sig):
    i = src.index(sig)
    return src[i:src.index("\n}\n", i)]


class W3Country(unittest.TestCase):
    def test_inf_property(self):
        enum = re.findall(r'(?m)^HKR, Ndi\\params\\CountryCode\\enum, "([^"]*)"', INF)
        # 0.1.72.0 (WIFI-AUTO-COUNTRY): Automatic first (default), Off (passive only), then ISO
        self.assertEqual(enum[:2], ["AUTO", "OFF"])
        codes = enum[2:]
        self.assertIn("FR", codes)                           # the user's value
        self.assertTrue(all(re.fullmatch(r"[A-Z]{2}", c) for c in codes), codes)
        self.assertEqual(codes, sorted(set(codes)))          # unique, CLM table order
        self.assertEqual(len(codes), 219)                    # shikoku-X3.clmb ISO entries
        for agg in ("X0", "X2", "X3"):
            self.assertNotIn(agg, codes)
        self.assertRegex(INF, r'(?m)^HKR, Ndi\\params\\CountryCode,\s+Default,\s+0, "AUTO"$')
        self.assertRegex(INF, r'(?m)^HKR, Ndi\\params\\CountryCode,\s+Type,\s+0, "enum"$')
        # no installed value: absent = Automatic; only the user (Device Manager) writes it
        self.assertNotRegex(INF, r"(?m)^HKR,\s*,\s*CountryCode")

    def test_step_order_and_gate_write(self):
        step = body(BUS, "static VOID BcmCountryStep(")
        order = ["InterlockedExchange(&Ctx->CountryState, (LONG)BCM_CC_NOT_SET);",
                 "WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DRIVER",
                 "bcm_cc_mode_parse(", "bcm_cc_auto_init(&Ctx->CcAuto, mode, iso);",
                 "BcmChanCensus(Device, Ctx, 0);",
                 "state = BcmCountrySetVerify(Device, Ctx, iso, &setOk);",
                 "InterlockedExchange(&Ctx->CountryState, (LONG)state);"]
        pos = [step.index(t) for t in order]
        self.assertEqual(pos, sorted(pos))
        # wrong type / too long is BAD_CONFIG, never Not set
        self.assertIn("qs == STATUS_BUFFER_OVERFLOW", step)
        # 0.1.72.0: the gate state is written by the step, the runtime apply and the radio-up
        # reset (all in the bus; read through BcmBusCountryApplied)
        writes = re.findall(r"InterlockedExchange\(&Ctx->CountryState", BUS)
        self.assertEqual(len(writes), 5)
        sv = body(BUS, "static ULONG BcmCountrySetVerify(")
        sv_order = ["BCM_C_SET_VAR", "BCM_C_GET_VAR", "bcm_country_verdict(iso, *SetOk, getOk, &c);",
                    "BcmChanCensus(Device, Ctx, 1);"]
        sp = [sv.index(t) for t in sv_order]
        self.assertEqual(sp, sorted(sp))
        self.assertNotIn("CountryState", MP)
        # after the CLM upload, miniport only
        pre = body(BUS, "static VOID BcmPreinit(")
        self.assertLess(pre.index('L"ClmFile"'), pre.index("BcmCountryStep(Device, Ctx);"))
        self.assertIn("(Ctx->StageMask & STAGE_COUNTRY) && Ctx->StageMaskFixed", pre)
        self.assertIn("#define STAGE_COUNTRY  0x8000u", BUSH)
        self.assertNotIn("STAGE_COUNTRY", PROBE)

    def test_census_read_only(self):
        cen = body(BUS, "static VOID BcmChanCensus(")
        self.assertNotIn("BCM_C_SET_VAR", cen)
        self.assertIn('"chanspecs"', cen)
        self.assertIn('"per_chan_info"', cen)

    def test_tx_gate_first_in_txpost(self):
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        gate = tx.index("if (!BcmBusCountryApplied(Ctx)) {")
        for later in ("BcmInWindow(", "KeAcquireSpinLock(", "bcm_mb_encode_tx_post(", "BcmRingBell("):
            if later in tx:
                self.assertLess(gate, tx.index(later), later)
        self.assertIn("return STATUS_INVALID_DEVICE_STATE;", tx[gate:gate + 200])

    def test_active_scan_gate(self):
        run = body(BUS, "ULONG BcmBusEscanRunEx(")
        self.assertIn("BOOLEAN active = Active && BcmBusCountryApplied(Ctx);", run)
        # 0.1.28.0: one builder; probing (nssid 1) only when active, and the channel list
        # only with the country applied
        self.assertIn("bcm_escan_build_list(prm, sizeof(prm), ver, syncId, active ? 1 : 0,", run)
        self.assertEqual(BUS.count("bcm_escan_build_active_id("), 0)
        self.assertIn("return BcmBusEscanRunEx(Device, Ctx, Ver, TimeoutMs, FALSE, Pump, PumpCtx);",
                      body(BUS, "ULONG BcmBusEscanRun("))
        # the miniport asks for active only when Windows allows probing
        self.assertIn("AllowedScanType != WDI_SCAN_TYPE_PASSIVE_ONLY ? 1u : 0u", MP)
        self.assertNotIn("bcm_escan_build", MP)

    def test_miniport_tx_gate(self):
        tx = body(MP, "static VOID WlanTxAdvance(")
        gate = tx.index("|| !BcmBusCountryApplied(bus))")
        self.assertLess(gate, tx.index("BcmTxPost("))
        self.assertLess(gate, tx.index("WlanWantFlow("))
        # still no association code (W5) and no country iovar in the miniport
        for forbidden in ('"country"', '"join"', '"wsec_key"'):
            self.assertNotIn(forbidden, MP)

    def test_receipts_no_identifiers(self):
        for src in (body(BUS, "static VOID BcmCountryStep("), body(BUS, "static VOID BcmChanCensus("),
                    body(BUS, "static ULONG BcmCountrySetVerify(")):
            for line in src.splitlines():
                if "BcmWriteReceipt" in line:
                    self.assertNotRegex(line, r"Mac|ssid|bssid|Bssid", line)


if __name__ == "__main__":
    unittest.main()
