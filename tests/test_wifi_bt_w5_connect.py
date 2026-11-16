"""W5 (docs/drivers/wifi-bt/W5_CONNECT.md): connect / WPA2-PSK with the host supplicant / keys /
disconnect.  Static contract: the country gate in front of every transmit-capable bus call, the
EAPOL drain before a key, key material only in the documented buffers and zeroed after use, no
identifier or key byte in any receipt, the WDI ordering rules."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
W = ROOT / "drivers/wireless"
BUS = (W / "windows/bcmbus/BcmBus.c").read_text()
MP = (W / "windows/miniport/AppleBcmWlan.cpp").read_text()


def body(src, sig):
    i = src.index(sig)
    return src[i:src.index("\n}\n", i)]


class W5Connect(unittest.TestCase):
    def test_bus_gates_first(self):
        for sig in ("NTSTATUS BcmBusConnect(", "NTSTATUS BcmBusSetKey("):
            b = body(BUS, sig)
            gate = b.index("if (!BcmBusCountryApplied(Ctx)) {")
            self.assertLess(gate, b.index("BcmIoctl(") if "BcmIoctl(" in b else b.index("BcmSetVar"), sig)

    def test_connect_sequence_brcmfmac_order(self):
        b = body(BUS, "NTSTATUS BcmBusConnect(")
        order = ['"wpaie"', '"auth", 0', '"wsec"', '"wpa_auth"', '"mfp", 0', '"sup_wpa", 0', '"join"',
                 "26u /* BRCMF_C_SET_SSID */"]
        pos = [b.index(t) for t in order]
        self.assertEqual(pos, sorted(pos))
        self.assertIn("if (ver >= 1) {", b)        # no SET_SSID fallback for join v1 (brcmfmac)

    def test_key_drain_then_scrub(self):
        k = body(BUS, "NTSTATUS BcmBusSetKey(")
        self.assertLess(k.index("Ctx->Eapol.pending"), k.index('"wsec_key"'))
        self.assertLess(k.index('"wsec_key"'), k.index("BcmScrubIoctlBuffers(Ctx);"))
        scrub = body(BUS, "static VOID BcmScrubIoctlBuffers(")
        self.assertIn("ioctl_req_off", scrub)
        self.assertIn("ioctl_buf_off[i]", scrub)
        sv = body(BUS, "static NTSTATUS BcmSetVarBuf(")
        self.assertIn("RtlSecureZeroMemory(io, n);", sv)
        # EAPOL tagged per slot at post, released at TX_STATUS
        self.assertIn("Ctx->TxEapol[Slot] = (UCHAR)bcm_eapol_on_post(", BUS)
        self.assertIn("bcm_eapol_on_done(&Ctx->Eapol, Ctx->TxEapol[slot]);", BUS)

    def test_key_material_paths(self):
        h = MP[MP.index("case WDI_SET_ADD_CIPHER_KEYS:"):MP.index("case WDI_TASK_DISCONNECT: {")]
        # the CCMP bytes are copied only into the WLAN_KEY entry
        self.assertEqual(len(re.findall(r"CCMPKey\.pElements", MP)), 1)
        self.assertIn("RtlCopyMemory(d->Key, e->CCMPKey.pElements, 16);", h)
        self.assertIn("RtlSecureZeroMemory(k, sizeof(*k));", h)
        dk = body(MP, "static VOID WlanDoKeys(")
        self.assertIn("RtlSecureZeroMemory(kb, sizeof(kb));", dk)
        self.assertLess(dk.index("RtlSecureZeroMemory(k, sizeof(*k));"), dk.index("ExFreePool(k);"))
        self.assertIn("WlanCompleteM3(Work->Request, st);", dk)
        # generic worker free also zeroes any leftover payload
        self.assertIn("RtlSecureZeroMemory(work->Data, work->Kind == WLAN_WORK_KEYS ? sizeof(WLAN_KEYS) : sizeof(WLAN_CONNECT));", MP)

    def test_no_secret_or_identifier_in_receipts(self):
        for src in (MP, BUS):
            for line in src.splitlines():
                if "BcmWriteReceipt" in line:
                    self.assertNotRegex(line, r"->Key\b|\.Key\b|Ssid|->Bssid|Peer\b|->Mac\b|Pmk|Nonce|Eapol\w*\[|kb\b|ie\b", line)
        # RX EAPOL is counted, never copied
        rx = body(MP, "static BOOLEAN WlanRxHook(")
        self.assertIn("InterlockedIncrement(&w->RxEapol);", rx)

    def test_association_result_contract(self):
        a = body(MP, "static VOID WlanIndicateAssocResult(")
        self.assertIn("PortAuthorized = Psk ? FALSE : TRUE;", a)
        self.assertIn("r.ActivePhyTypeList.SimpleAssign(&phy, 1);", a)    # mandatory TLV
        self.assertIn("m->TransactionId = 0;      /* unsolicited */", a)
        dc = body(MP, "static VOID WlanDoConnect(")
        # one result per attempted BSS, then CONNECT_COMPLETE
        self.assertLess(dc.index("WlanIndicateAssocResult("), dc.index("WDI_INDICATION_CONNECT_COMPLETE"))
        self.assertIn("ihv = 0x11;", dc)                                   # country gate closed
        self.assertIn("ihv = 0x12;", dc)                                   # MFP required, not capable
        tc = MP[MP.index("case WDI_TASK_CONNECT: {"):MP.index("case WDI_SET_ADD_CIPHER_KEYS:")]
        self.assertLess(tc.index("WlanCompleteM3(Request, NDIS_STATUS_SUCCESS);"), tc.index("WlanQueueWorkData("))
        self.assertNotIn("BcmIoctl(", tc)

    def test_disconnect_rules(self):
        ld = MP[MP.index("case WLAN_WORK_LINKDOWN:"):]
        self.assertLess(ld.index("WlanDropPeer(device);"), ld.index("WlanIndicateDisassociation("))
        dp = body(MP, "static VOID WlanDropPeer(")
        self.assertLess(dp.index("InterlockedExchange(&w->Associated, 0);"), dp.index("BcmBusDeleteFlows(bus);"))
        hook = body(MP, "static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)\n{")
        self.assertIn("InterlockedExchange(&w->Associated, 0);      /* TX stops at once */", hook)
        # never a driver-initiated roam
        self.assertNotIn("WDI_INDICATION_ROAMING_NEEDED", MP)
        self.assertNotIn("BCM_E_ROAM", MP + BUS)

    def test_link_events_receive_only(self):
        le = body(BUS, "NTSTATUS BcmBusLinkEvents(")
        for e in ("BCM_E_SET_SSID", "BCM_E_DEAUTH_IND", "BCM_E_DISASSOC_IND", "BCM_E_LINK"):
            self.assertIn(e, le)
        self.assertNotIn("BCM_C_SET_SSID", le)


if __name__ == "__main__":
    unittest.main()
