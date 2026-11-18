"""W5 (docs/drivers/wifi-bt/W5_CONNECT.md): connect / WPA2-PSK with the host supplicant / keys /
disconnect.  Static contract: the country gate in front of every transmit-capable bus call, the
EAPOL drain before a key, key material only in the documented buffers and zeroed after use, no
identifier or key byte in any receipt, the WDI ordering rules."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
W = ROOT / "drivers/wireless"
BUS_H = (W / "windows/bcmbus/BcmBus.h").read_text()
BUS = (W / "windows/bcmbus/BcmBus.c").read_text()
MP = (W / "windows/miniport/AppleBcmWlan.cpp").read_text()
MSGBUF_C = (W / "common/bcm_msgbuf.c").read_text()
PROBE_SRC = (W / "windows/probe/AppleBcmProbe.c").read_text()


# 0.1.41.0: the link event set moved to file scope (also used to count other events)
_ls = BUS.index("static const uint32_t BcmLinkEventSet[16] = {")
LINKSET = BUS[_ls:BUS.index("};", _ls) + 2]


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
        self.assertIn("eapol = bcm_eapol_on_post(", BUS)
        self.assertIn("Ctx->TxEapol[Slot] = eapol ? (UCHAR)(0x80u | ekls) : 0;", BUS)
        self.assertIn("bcm_eapol_on_done(&Ctx->Eapol, Ctx->TxEapol[slot]);", BUS)

    def test_key_material_paths(self):
        h = MP[MP.index("case WDI_SET_ADD_CIPHER_KEYS:"):MP.index("case WDI_TASK_DISCONNECT: {")]
        # the CCMP bytes are copied only into the WLAN_KEY entry
        self.assertEqual(len(re.findall(r"RtlCopyMemory\([^;]*CCMPKey\.pElements", MP)), 1)
        for m in re.finditer(r"[^\n]*CCMPKey\.pElements[^\n]*", MP):
            line = m.group(0)
            self.assertTrue("RtlCopyMemory(d->Key, e->CCMPKey.pElements, 16);" in line or
                            "RtlSecureZeroMemory(z->CCMPKey.pElements" in line or
                            "z->CCMPKey.pElements)" in line, line)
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
        # 0.1.18.0: roam events are only reported (event mask -> trace); no driver code acts on
        # one, and the firmware's roam engine is off (BcmBusRoamOff)
        self.assertNotIn("BCM_E_ROAM", MP)
        le = body(BUS, "NTSTATUS BcmBusLinkEvents(") + LINKSET
        self.assertEqual(BUS.count("BCM_E_ROAM"), le.count("BCM_E_ROAM"))

    def test_rx_hold_until_association_result(self):
        """0.1.12.0 (bench review a): frames from link-up are held, never indicated before
        ASSOCIATION_RESULT; held frames are flushed when the attempt fails."""
        hook = body(MP, "static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)\n{")
        self.assertIn("if (st == WLAN_CONN_CONNECTING && cls == BCM_LINK_UP)\n            InterlockedExchange(&w->RxEarly, 1);", hook)
        rx = body(MP, "static BOOLEAN WlanRxHook(")
        self.assertLess(rx.index("gate = bcm_rx_gate("), rx.index("BcmRxBufVa("))
        self.assertLess(rx.index("if (gate == BCM_RX_HOLD) {"), rx.index("NetRxQueueNotifyMoreReceivedPacketsAvailable"))
        adv = body(MP, "static VOID WlanRxAdvance(")
        self.assertLess(adv.index("if (!bcm_rx_may_indicate(InterlockedCompareExchange(&w->Associated, 0, 0) != 0))"),
                        adv.index("KeAcquireSpinLock(&w->RxPendLock"))
        dc = body(MP, "static VOID WlanDoConnect(")
        res = dc.index("WlanIndicateAssocResult(")
        self.assertLess(res, dc.index("InterlockedExchange(&w->Associated, 1);"))
        self.assertLess(dc.index("InterlockedExchange(&w->Associated, 1);"), dc.index("WlanRxKick(w);"))
        self.assertIn("WlanRxFlushPending(Device);                         /* held frames of this attempt */", dc)
        fl = body(MP, "static VOID WlanRxFlushPending(")
        # buffers go back outside RxPendLock (lock order with the bus DPC)
        self.assertLess(fl.index("KeReleaseSpinLock(&w->RxPendLock, irql);"), fl.index("BcmDataReturnRx(bus, bufs[i]);"))
        self.assertIn("WlanRxFlushPending(Device);", body(MP, "static VOID WlanDropPeer("))

    def test_parsed_keys_zeroed_before_cleanup(self):
        h = MP[MP.index("case WDI_SET_ADD_CIPHER_KEYS:"):MP.index("case WDI_TASK_DISCONNECT: {")]
        z = h.index("RtlSecureZeroMemory(z->CCMPKey.pElements, z->CCMPKey.ElementCount);")
        self.assertLess(h.index("RtlCopyMemory(d->Key, e->CCMPKey.pElements, 16);"), z)
        self.assertLess(z, h.index("CleanupParsedWdiSetAddCipherKeysToIhv(&params);"))
        for blob in ("GCMPKey", "GCMP_256Key", "BIPKey", "BIP_GMAC_256Key", "WEPKey", "IHVKey"):
            self.assertIn("RtlSecureZeroMemory(z->%s.pElements" % blob, h)

    def test_format_switches_default_current(self):
        add = body(MP, "NTSTATUS WlanEvtDeviceAdd(")
        self.assertIn('L"WlanTxFormat"', add)
        self.assertIn('L"WlanRxFormat"', add)
        self.assertIn("ULONG tf = 0, rf = 0;", add)
        self.assertIn("|| tf > 2)\n                tf = 0;", add)
        self.assertIn("|| rf > 1)\n                rf = 0;", add)
        tx = body(MP, "static VOID WlanTxAdvance(")
        self.assertIn("else if (w->TxFormat == 2 || (w->TxFormat == 1 && cls == BCM_FC_ETHERNET))", tx)
        self.assertIn("rc = bcm_frame_tx_from_80211(bounce, total, &t);", tx)
        adv = body(MP, "static VOID WlanRxAdvance(")
        self.assertIn("w->RxFormat == 1 ? NetPacketLayer2TypeEthernet : NetPacketLayer2TypeIeee80211", adv)

    def test_phy_clamped_and_join_receipts(self):
        a = body(MP, "static VOID WlanIndicateAssocResult(")
        self.assertLess(a.index("bcm_phy_from_ies("), a.index("bcm_phy_clamp("))
        self.assertLess(a.index("bcm_phy_clamp("), a.index("r.ActivePhyTypeList.SimpleAssign(&phy, 1);"))
        self.assertIn("static WDI_PHY_TYPE g_Phy5[] = {WDI_PHY_TYPE_OFDM, WDI_PHY_TYPE_HT, WDI_PHY_TYPE_VHT};", MP)
        self.assertIn("static WDI_PHY_TYPE g_Phy24[] = {WDI_PHY_TYPE_HRDSSS, WDI_PHY_TYPE_ERP, WDI_PHY_TYPE_HT};", MP)
        for r in ("WlanJoinChannel", "WlanJoinBand", "WlanJoinChanspec"):
            self.assertIn('L"%s"' % r, MP)

    def test_beacon_form_switch(self):
        # 0.1.14.0: WlanBeaconHeader 0 body / 1 full (default) / 2 IEs only; one form for
        # the BSS entry, the connect MFP check and the association result
        add = body(MP, "NTSTATUS WlanEvtDeviceAdd(")
        # default 0 = body (measured EXP2537/2538: header form -> only "Hidden Network")
        self.assertIn("ULONG v = BCM_BEACON_BODY;", add)
        self.assertIn("v = BCM_BEACON_BODY;\n", add[add.index('L"WlanBeaconHeader"'):])
        self.assertIn("w->BeaconHeader = v <= BCM_BEACON_IES ? v : BCM_BEACON_BODY;", add)
        self.assertNotIn("w->BeaconHeader ? 1 : 0", MP)
        self.assertNotIn("w->BeaconHeader ? 24", MP)
        self.assertEqual(MP.count("(int)w->BeaconHeader"), 3)
        a = body(MP, "static VOID WlanIndicateAssocResult(")
        self.assertIn("ULONG skip = w->BeaconHeader == BCM_BEACON_FULL ? 24u : 0u;", a)
        self.assertIn("&capInfo, &bies, &bieLen) >= 0;", a)

    def test_adapter_link_state(self):
        # EXP2539: association succeeded, M1 delivered, Windows never queued a TX packet; the
        # miniport had never called NetAdapterSetLinkState ("calls NetAdapterSetLinkState when
        # starting a net adapter, before it calls NetAdapterStart", Learn).  0.1.16.0:
        # disconnected before start, connected after a successful association result,
        # disconnected when the peer is dropped.
        ca = body(MP, "NTSTATUS WlanEvtCreateAdapter(")
        self.assertLess(ca.index("WlanSetLink(adapter, FALSE"), ca.index("status = NetAdapterStart(adapter);"))
        cn = body(MP, "static VOID WlanDoConnect(")
        i = cn.index("InterlockedExchange(&w->Associated, 1);")
        self.assertLess(cn.index("WlanIndicateAssocResult(Device"), cn.index("WlanSetLink(w->Adapter, TRUE"))
        self.assertLess(cn.index("WlanSetLink(w->Adapter, TRUE"), i)
        dp = body(MP, "static VOID WlanDropPeer(")
        self.assertIn("WlanSetLink(w->Adapter, FALSE", dp)
        sl = body(MP, "static VOID WlanSetLink(")
        self.assertIn("NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&ls);", sl)
        self.assertIn("MediaConnectStateConnected", sl)
        self.assertIn("NetAdapterSetLinkState(Adapter, &ls);", sl)
        self.assertEqual(MP.count("NetAdapterSetLinkState("), 1)
        self.assertIn('L"WlanLinkState"', MP)

    def test_assoc_info_buffer(self):
        # brcmf_get_assoc_ies reads assoc_info into WL_ASSOC_INFO_MAX (512); the firmware's
        # assoc_info is larger than {req_len, resp_len}, so an 8-byte GET is refused
        # (EXP2539: no response IEs, WlanJoinPhyIes 4)
        a = body(BUS, "NTSTATUS BcmBusAssocIes(")
        self.assertIn("UCHAR ai[BCM_ASSOC_INFO_MAX];", a)
        self.assertIn('BcmGetVarBuf(Ctx, "assoc_info", ai, sizeof(ai), Fw, &rl)', a)
        self.assertIn("#define BCM_ASSOC_INFO_MAX 512u", BUS)
        self.assertIn('L"WlanAssocIesStep"', MP)
        self.assertIn('L"WlanAssocIesFw"', MP)

    def test_m4_hold_and_trace(self):
        # 0.1.17.0 (EXP2545): the pairwise key waits for the M4 post (bounded), then the drain
        dk = body(MP, "static VOID WlanDoKeys(")
        self.assertLess(dk.index("BcmBusM4Hold(bus);"), dk.index("BcmBusSetKey(bus, kb, &fw)"))
        self.assertIn("if (!k->K[i].Delete && k->K[i].HasPeer) {", dk)
        self.assertEqual(MP.count("BcmBusM4Hold("), 1)
        hold = body(BUS, "ULONG BcmBusM4Hold(")
        self.assertIn("bcm_hs_hold_pairwise(&Ctx->Hs)", hold)
        self.assertIn("ms + 10 >= BCM_M4_HOLD_MS", hold)
        self.assertRegex((W / "windows/bcmbus/BcmBus.h").read_text(), r"#define BCM_M4_HOLD_MS 400u")
        # handshake state follows the frames: RX in the DPC, TX at post (under FlowLock)
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        self.assertLess(tx.index("KeAcquireSpinLock(&Ctx->FlowLock"), tx.index("bcm_hs_on_tx(&Ctx->Hs, ekls);"))
        self.assertLess(tx.index("bcm_hs_on_tx(&Ctx->Hs, ekls);"), tx.index("BcmRingBell(") if "BcmRingBell(" in tx else tx.index("BcmPcie2Wr("))
        rx = body(BUS, "static VOID BcmTraceRx(")
        self.assertIn("bcm_hs_on_rx(&Ctx->Hs, cls);", rx)
        self.assertIn("BcmBusTraceReset(Ctx);", body(BUS, "NTSTATUS BcmBusConnect("))
        # trace points: key (with drain result), TX status (code), exemption, link, result
        self.assertIn("BcmBusTrace(Ctx, BCM_KT_KEY, kind,", body(BUS, "NTSTATUS BcmBusSetKey("))
        self.assertIn("BcmBusTrace(Ctx, BCM_KT_TX_STATUS, ek & 0x7fu, d.tx_status);", BUS)
        self.assertIn("BCM_KT_TX_EXEMPT", MP)
        self.assertIn("BCM_KT_ASSOC_RESULT", MP)
        self.assertIn('BcmWriteReceiptBinary(Device, L"EapolTrace", (PVOID)e, n * (ULONG)sizeof(e[0]));', BUS)

    def test_roam_off_and_event_trace(self):
        # 0.1.18.0 (EXP2547): brcmf_dongle_roam with roamoff 1, after C_UP (ScanPrepare)
        ro = body(BUS, "NTSTATUS BcmBusRoamOff(")
        order = ['"bcn_timeout", BCM_ROAMOFF_BCN_TIMEOUT', '"roam_off", 1u', "BCM_C_SET_ROAM_TRIGGER",
                 "BCM_C_SET_ROAM_DELTA", 'BcmGetVarBuf(Ctx, "roam_off"']
        pos = [ro.index(t) for t in order]
        self.assertEqual(pos, sorted(pos))
        up = body(MP, "static NTSTATUS WlanRadioUp(")
        self.assertLess(up.index("BcmBusScanPrepare("), up.index("BcmBusRoamOff(Device, bus);"))
        self.assertEqual(MP.count("BcmBusRoamOff("), 1)
        # roam events are reported, not acted on: only traced, plus a chanspec re-read
        le = body(BUS, "NTSTATUS BcmBusLinkEvents(") + LINKSET
        for e in ("BCM_E_ROAM,", "BCM_E_PRUNE", "BCM_E_BCNLOST_MSG", "BCM_E_ROAM_PREP", "BCM_E_ROAM_START", "BCM_E_PSK_SUP"):
            self.assertIn(e, le)
        hook = body(MP, "static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)\n{")
        self.assertLess(hook.index("BCM_KT_FW_EVENT"), hook.index("bcm_link_class("))
        self.assertIn("bcm_bss_differs(Ev->addr, w->Bssid)", hook)
        self.assertIn("WlanQueueWork(device, WLAN_WORK_CHANSPEC, 1, NULL);", hook)
        rc = body(MP, "static VOID WlanReadChanspec(")
        self.assertIn("BcmBusTrace(BcmBusGetContext(Device), BCM_KT_CHANSPEC, Why, (USHORT)cs);", rc)
        self.assertIn("WlanReadChanspec(device, 2);", MP)
        # the event address is compared only: never copied or written to a receipt
        for line in MP.splitlines():
            if "Ev->addr" in line:
                self.assertIn("bcm_bss_differs(Ev->addr, w->Bssid)", line)

    def test_wnm_off_before_up(self):
        # 0.1.19.0 (EXP2549): WDI owns 802.11v; the firmware's WNM off before C_UP, miniport only
        sp = body(BUS, "NTSTATUS BcmBusScanPrepare(")
        self.assertLess(sp.index("if (Ctx->WnmOff) {"), sp.index("BCM_C_UP"))
        w = sp[sp.index("if (Ctx->WnmOff) {"):sp.index("BCM_C_UP")]
        order = ['L"WnmBefore"', "BCM_C_SET_VAR", 'L"WnmSetWait", L"WnmSetFw"', 'L"WnmReadback"']
        pos = [w.index(t) for t in order]
        self.assertEqual(pos, sorted(pos))
        self.assertEqual(BUS.count("Ctx->WnmOff"), 1)
        up = body(MP, "static NTSTATUS WlanRadioUp(")
        self.assertLess(up.index("bus->WnmOff = TRUE;"), up.index("BcmBusScanPrepare("))
        self.assertNotIn("WnmOff", PROBE_SRC)
        # we never claim BSS transition support to Windows
        self.assertNotIn("BSSTransitionSupported = TRUE", MP)
        self.assertNotIn("BSSTransitionSupported = 1", MP)
        self.assertIn("bcm_extcap_btm(req, reqLen)", MP)
        self.assertIn("cp->ConnectionSettings.BSSTransitionSupported", MP)

    def test_connect_order_brcmfmac_joinpref(self):
        # 0.1.20.0 (EXP2551): host entries reprioritised (Learn: the IHV "can use its own order"),
        # only host entries, fixed-BSSID join per entry as before
        co = body(MP, "static VOID WlanConnectOrder(")
        self.assertIn("bcm_join_order(rssi, band, c->NBss, c->Order, sizeof(c->Order))", co)
        self.assertIn("c->Order[i] = (UCHAR)i;                        /* host order */", co)
        dc = body(MP, "static VOID WlanDoConnect(")
        self.assertIn("WLAN_CONNECT_BSS *b = &c->Bss[c->Order[i]];", dc)
        self.assertNotIn("c->Bss[i]", dc)
        self.assertIn("BcmBusConnect(Device, bus, c->Ssid, c->SsidLen, b->Bssid, cs, c->Psk, &step, &fw)", dc)
        self.assertIn("b->Rssi = e->SignalInfo.RSSI;", MP)
        # receipts: counts, bands, channels, RSSI, ranks -- never the address
        for line in co.splitlines():
            self.assertNotIn("Bssid", line)

    def test_teardown_clears_group_slots_only(self):
        # 0.1.21.0: callers run after the disassociation; no delete by peer address
        dp = body(MP, "static VOID WlanDropPeer(")
        self.assertIn("bcm_teardown_key_slots(0, slots, 4)", dp)
        self.assertNotIn("BCM_KEY_PRIMARY, w->Bssid, 0, 0, 0))\n            (VOID)BcmBusSetKey", dp)
        for case in ("case WLAN_WORK_RESET:", "case WLAN_WORK_DISCONNECT:"):
            seg = MP[MP.index(case):MP.index("break;", MP.index(case))]
            self.assertLess(seg.index("BcmBusDisconnect("), seg.index("WlanDropPeer(device);"))
        self.assertIn('L"KeyFwRefusedLast"', BUS)

    def test_key_flags_as_brcmfmac_add_key(self):
        # 0.1.22.0: brcmf_cfg80211_add_key `if (!ext_key) key->flags = BRCMF_PRIMARY_KEY`
        J = (W / "common/bcm_join.c").read_text()
        kp = body(J, "int bcm_key_plan(")
        pw = kp[kp.index("if (key_type == 1u) {"):kp.index("if (key_type == 2u) {")]
        gr = kp[kp.index("if (key_type == 2u) {"):]
        self.assertIn("*flags = 0;", pw)
        self.assertIn("*flags = BCM_KEY_PRIMARY;", gr)
        self.assertIn('L"WlanKeyFlagsPw"', MP)
        self.assertIn('L"WlanKeyFlagsGrp"', MP)

    def test_rx_hold_from_first_assoc_event(self):
        # 0.1.23.0: the hold opens before bcm_link_class, at the attempt's first association event
        hook = body(MP, "static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)\n{")
        i = hook.index("bcm_rx_hold_opens(Ev->event_type, Ev->status, Ev->flags)")
        self.assertLess(i, hook.index("cls = bcm_link_class("))
        self.assertIn("st == WLAN_CONN_CONNECTING && bcm_rx_hold_opens(", hook)
        self.assertIn('L"WlanRxHoldOpenEv"', MP)

    def test_eapol_drain_reset(self):
        # 0.1.24.0: cleared on drain timeout and after flow delete, with the per-slot marks
        k = body(BUS, "NTSTATUS BcmBusSetKey(")
        t = k[k.index("if (ms >= 1000) {"):k.index('"wsec_key"')]
        self.assertIn("bcm_eapol_reset(&Ctx->Eapol);", t)
        self.assertIn("RtlZeroMemory(Ctx->TxEapol, sizeof(Ctx->TxEapol));", t)
        df = body(BUS, "VOID BcmBusDeleteFlows(")
        self.assertLess(df.index("BcmFlowDelete("), df.index("bcm_eapol_reset(&Ctx->Eapol);"))
        self.assertIn('L"EapolResets"', BUS)

    def test_stall_receipts(self):
        # 0.1.25.0: D2H mailbox data counted by class in the control-complete DPC (no reply
        # yet), last data completions, a 1 s passive timer with the stall snapshot
        dpc = body(BUS, "BcmEvtDpc(")
        mb = dpc[dpc.index("BCM_MSG_D2H_MAILBOX_DATA"):]
        mb = mb[:mb.index("} else {")]
        self.assertIn("bcm_mbdata_count(&ctx->MbData, d.mb_data)", mb)
        dd = body(BUS, "static VOID BcmDataDrain(")
        self.assertIn("LastRxMs", dd)
        self.assertIn("LastTxStatusMs", dd)
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertLess(lt.index("bcm_stall_tick("), lt.index("BcmStallSnapshot(Ctx)"))
        for r in ("StallSnap", "MbDsEnterReq", "MbFwHalt", "LastTxStatusMs", "LastRxMs", "LiveDpcCount"):
            self.assertIn(f'L"{r}"', lt)
        cb = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertIn("BcmBusLiveTick(device, bus)", cb)
        self.assertIn("WDF_REL_TIMEOUT_IN_MS(1000)", cb)
        self.assertIn("ta.ExecutionLevel = WdfExecutionLevelPassive;", MP)
        rh = body(MP, "NTSTATUS WlanEvtReleaseHardware(")
        # 0.1.45.0: the timer stop moved into WlanStopClientReaders, still before the bus release
        self.assertLess(rh.index("WlanStopClientReaders(w);"), rh.index("BcmBusReleaseHardware("))
        self.assertIn("WdfTimerStop(w->Live, TRUE);", body(MP, "static VOID WlanStopClientReaders("))
        # PM is read, never set
        self.assertIn("BcmBusGetPm(bus, &pm, &pfw)", MP)
        self.assertNotIn("86u /* BRCMF_C_SET_PM", BUS)

    def test_ds_enter_req_acked_as_brcmfmac(self):
        # 0.1.26.0: brcmf_pcie_handle_mb_data answers DEEP SLEEP REQ with H2D_HOST_DS_ACK
        # (mb_via_ctl: an H2D_MAILBOX_DATA item on the control-submit ring), from the DPC
        dpc = body(BUS, "BcmEvtDpc(")
        mb = dpc[dpc.index("BCM_MSG_D2H_MAILBOX_DATA"):]
        mb = mb[:mb.index("} else {")]
        self.assertLess(mb.index("bcm_mbdata_count("), mb.index("BcmPostMbData(ctx, BCM_H2D_HOST_DS_ACK)"))
        pm = body(BUS, "static BOOLEAN BcmPostMbData(")
        self.assertIn("KeAcquireSpinLock(&Ctx->CtrlLock", pm)
        self.assertLess(pm.index("bcm_mb_encode_h2d_mb_data("), pm.index("BcmRingBell(Ctx, cs)"))
        for r in ("MbDsAckSent", "MbDsAckFail"):
            self.assertIn(f'L"{r}"', BUS)

    def test_scan_writes_no_mpc_as_brcmfmac(self):
        # 0.1.27.0 (EXP2562): brcmf_do_escan / brcmf_notify_escan_complete touch mpc only via
        # brcmf_scan_config_mpc, i.e. with BRCMF_FEAT_QUIRK_NEED_MPC (feature.c: chip 4329);
        # an escan on the associated interface must not toggle mpc 0 -> 1
        run = body(BUS, "ULONG BcmBusEscanRunEx(")
        self.assertNotIn('"mpc"', run)
        self.assertIn('"escan"', run)

    def test_scan_stall_receipts(self):
        # 0.1.27.0: TX status value histogram, control-ring message types, event types,
        # and one record per WDI scan task with the associated flag and TX counters
        dd = body(BUS, "static VOID BcmDataDrain(")
        self.assertIn("Ctx->TxStatusHist[", dd)
        dpc = body(BUS, "BcmEvtDpc(")
        self.assertIn("ctx->CtrlTypeHist[", dpc)
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        for r in ("TxStatusHist", "TxStatusLastNz", "CtrlTypeHist", "EvTypeHist", "DataOtherTypes"):
            self.assertIn(f'L"{r}"', lt)
        self.assertIn("BcmEvHist(Ctx, ev.event_type)", body(BUS, "static VOID BcmScanEvent("))
        self.assertIn("WlanScanRecord(", MP)
        self.assertIn('L"WlanScanRec"', MP)

    def test_escan_explicit_channel_list(self):
        # 0.1.28.0 (EXP2563): cfg80211 always hands brcmfmac its enabled channels, so the
        # escan carries an explicit chanspec list; ours comes from the post-country census
        run = body(BUS, "ULONG BcmBusEscanRunEx(")
        self.assertIn("bcm_escan_build_list(prm, sizeof(prm), ver, syncId, active ? 1 : 0, csl, ncs)", run)
        self.assertIn("const UINT16 *csl = Ctx->ScanCs;", run)
        self.assertIn("BcmBusCountryApplied(Ctx) ? Ctx->ScanCsN : 0", run)
        cen = body(BUS, "static VOID BcmChanCensus(")
        self.assertLess(cen.index("bcm_chan_census_build("), cen.index("Ctx->ScanCsN = (ULONG)n;"))
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        self.assertLess(tx.index("BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);"), tx.index("InterlockedIncrement(&Ctx->TxBells);"))
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertLess(lt.index("BcmStallSnapshot(Ctx)"), lt.index('L"FwConsoleStall")'))

    def test_runtime_variants_inert_by_default(self):
        # 0.1.29.0: variants read from the device key at each use; absent = 0 = as before
        rv = body(MP, "static ULONG WlanReadVar(_In_ WDFDEVICE Device, _In_ PCWSTR Name, _In_ ULONG Max)\n{")
        self.assertIn("PLUGPLAY_REGKEY_DEVICE, KEY_READ", rv)
        self.assertIn("v = 0;", rv)
        work = body(MP, "VOID WlanEvtWork(")
        scan = work[work.index("case WLAN_WORK_SCAN: {"):work.index("case WLAN_WORK_FLOW: {")]
        self.assertIn('assoc0 ? WlanReadVar(device, L"ScanAssocMode", 4) : 0', scan)
        self.assertLess(scan.index("if (mode == 1) {"), scan.index("BcmBusEscanRunEx("))
        self.assertIn("mode == 2 ? (USHORT)bcm_chanspec_20(", scan)
        self.assertIn("(work->Arg & 1u) && mode != 3", scan)   # 0.1.59.0
        self.assertIn("WlanScanPassiveTime(w, bus, mode == 4 ? TRUE : FALSE)", scan)
        pt = body(MP, "static VOID WlanScanPassiveTime(")
        self.assertLess(pt.index("BCM_C_GET_SCAN_PASSIVE_TIME"), pt.index("BCM_C_SET_SCAN_PASSIVE_TIME"))
        self.assertIn("120u", pt)
        con = body(MP, "static VOID WlanDoConnect(")
        self.assertIn('WlanReadVar(Device, L"JoinPm", 2)', con)
        self.assertIn("pm == 2 || (pm == 0 && w->PmWritten == 2)", con)
        self.assertLess(con.index("BCM_C_SET_PM_IOCTL"), con.index("BcmBusConnect("))
        cb = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertIn('WlanReadVar(device, L"StallRecover", 1)', cb)
        self.assertIn("WLAN_WORK_RECOVER", cb)
        rc = body(MP, "static VOID WlanStallRecover(")
        self.assertIn("BcmBusDeleteFlows(bus);", rc)
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertIn('L"StallSnap2"', lt)
        self.assertIn("Ctx->ConsoleLater = 5;", lt)
        run = body(BUS, "ULONG BcmBusEscanRunEx(")
        self.assertIn("csl = &Ctx->ScanOneCs;", run)
        for r in ("WlanVarScanAssocMode", "WlanVarStallRecover", "WlanVarJoinPm", "WlanStallRecoverProbe",
                  "WlanScanPassiveTimeOrig", "WlanScanOneCsLast"):
            self.assertIn(f'L"{r}"', MP)

    def test_scan_phase_receipts_only(self):
        # 0.1.30.0 M1: receipts only - armed for associated escans, IOCTL/partials/final in the
        # bus, COMPLETE before SCAN_COMPLETE, first r move polled in the DPC and the 1 s tick
        work = body(MP, "VOID WlanEvtWork(")
        scan = work[work.index("case WLAN_WORK_SCAN: {"):work.index("case WLAN_WORK_FLOW: {")]
        self.assertIn("if (assoc0)\n                        BcmBusPhaseArm(bus, (ULONG)w->JoinChannel);", scan)
        self.assertLess(scan.index("BcmBusPhaseArm(bus, "), scan.index("BcmBusEscanRunEx("))
        self.assertLess(scan.index("BcmBusPhaseComplete(bus);"), scan.index("WDI_INDICATION_SCAN_COMPLETE"))
        run = body(BUS, "ULONG BcmBusEscanRunEx(")
        self.assertLess(run.index("BcmPhaseBegin(Ctx);"), run.index("BcmIoctl(Ctx, BCM_C_SET_VAR, io"))
        ev = body(BUS, "static VOID BcmScanEvent(")
        self.assertIn("BcmPhaseAddSlot0(Ctx, BCM_PH_PARTIAL, b.channel);", ev)
        self.assertIn("BcmPhaseAddSlot0(Ctx, BCM_PH_FINAL,", ev)
        tx = body(BUS, "NTSTATUS BcmTxPost(")
        # recorded after FlowLock is released: PhaseLock is a leaf
        self.assertLess(tx.index("KeReleaseSpinLock(&Ctx->FlowLock, irql);\n        BcmPhaseAdd("),
                        tx.index("InterlockedIncrement(&Ctx->TxPosted);"))
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        for r in ("PhaseHdr", "PhaseRec", "RingStatusCount", "RingStatusLast"):
            self.assertIn(f'L"{r}"', lt)
        self.assertIn("BcmPhasePoll(Ctx);", lt)
        self.assertIn("BcmRingStatus(ctx, &d);", BUS)
        self.assertIn("BcmRingStatus(Ctx, &d);", BUS)
        fl = work[work.index("case WLAN_WORK_FLOW: {"):]
        self.assertIn("WlanFlowBindRecord(w, id, w->FlowDa[f]);", fl)
        fb = body(MP, "static VOID WlanFlowBindRecord(")
        self.assertIn("bcm_flow_da_class(Da, w->Bssid)", fb)
        self.assertNotIn("Da[", fb)                     # the class only, never address bytes
        self.assertIn('L"WlanFlowBind"', MP)
        # no behaviour change: the phase helpers only read indices and write the record
        for fn in ("static VOID BcmPhaseAdd(", "static VOID BcmPhasePoll(", "static VOID BcmPhaseBegin(",
                   "VOID BcmBusPhaseComplete("):
            b = body(BUS, fn)
            for bad in ("BcmIdxWr16", "BcmPcie2Wr", "BcmIoctl", "BcmFlowDelete"):
                self.assertNotIn(bad, b)

    def test_bus_var_variants_inert_by_default(self):
        # 0.1.31.0: FlowPrioMap / H2dIdxD2hDma read at connect; 0 writes nothing (GET only),
        # 1 writes with no ring open, read back; a refused SET keeps the current behaviour
        st = body(MP, "static BOOLEAN WlanBusVarStep(")
        self.assertIn("WlanReadVar(Device, Key, 1)", st)
        self.assertLess(st.index("BcmBusVarU32(bus, Iovar, FALSE, &cur, &fw)"), st.index("if (v == 1)"))
        self.assertIn("return FALSE;                                 /* current behaviour: nothing written */", st)
        self.assertLess(st.index("BcmBusAnyFlowOpen(bus)"), st.index("BcmBusVarU32(bus, Iovar, TRUE, &val, &fw)"))
        self.assertIn("if (st != STATUS_SUCCESS || fw != 0)\n        return FALSE;", st)
        self.assertIn("R[8] = (v == 1 && R[6] == 1u) ? 1u : 0u;", st)
        con = body(MP, "static VOID WlanDoConnect(")
        self.assertLess(con.index('"bus:h2dindx_w_d2hdma"'), con.index('"bus:fl_prio_map"'))  # macOS order
        self.assertLess(con.index('"bus:fl_prio_map"'), con.index("BcmBusConnect("))
        self.assertIn("bus->FlowTidMode = tid ? 1 : 0;", con)
        fc = body(BUS, "NTSTATUS BcmFlowCreate(")
        self.assertIn("bcm_flow_create_tid(bcm_prio2fifo[Prio & 7u], Ctx->FlowTidMode ? 1 : 0)", fc)
        for r in ("WlanFlPrioMap", "WlanH2dIdxD2hDma", "WlanFlowTidMode"):
            self.assertIn(f'L"{r}"', MP)

    def test_tx_hold_scan_variant(self):
        # 0.1.32.0 TxHoldScan: read per associated scan (0 = as before), set before the escan,
        # released after the M1 COMPLETE sample; Advance posts nothing while held
        work = body(MP, "VOID WlanEvtWork(")
        scan = work[work.index("case WLAN_WORK_SCAN: {"):work.index("case WLAN_WORK_FLOW: {")]
        self.assertIn('assoc0 ? WlanReadVar(device, L"TxHoldScan", 1) : 0', scan)
        self.assertLess(scan.index("InterlockedExchange(&w->TxHold, 1);"), scan.index("BcmBusEscanRunEx("))
        self.assertLess(scan.index("BcmBusPhaseComplete(bus);"), scan.index("InterlockedExchange(&w->TxHold, 0)"))
        self.assertLess(scan.index("InterlockedExchange(&w->TxHold, 0)"), scan.index("WDI_INDICATION_SCAN_COMPLETE"))
        self.assertLess(scan.index("if (mode == 1) {"), scan.index("InterlockedExchange(&w->TxHold, 1);"))
        adv = body(MP, "static VOID WlanTxAdvance(")
        hold = adv.index("if (InterlockedCompareExchange(&w->TxHold, 0, 0)) {")
        self.assertLess(hold, adv.index("BcmTxSlotAlloc("))
        self.assertLess(hold, adv.index("BcmTxPost("))
        self.assertLess(hold, adv.index("InterlockedIncrement(&w->TxSeen);"))
        blk = adv[hold:adv.index("pkt = NetRingGetPacketAtIndex(pr, idx);")]
        self.assertIn("break;", blk)
        self.assertNotIn("Done[", blk)                        # held, never completed or dropped
        for r in ("WlanVarTxHoldScan", "WlanTxHoldRuns", "WlanTxHoldDeferrals", "WlanTxHeldMax",
                  "WlanTxHeldReleased", "WlanTxHeldReleasedLast"):
            self.assertIn(f'L"{r}"', MP)

    def test_brcmfmac_difference_keys(self):
        # 0.1.33.0: six keys + AllAsBrcmfmac read at connect before the join; absent = 0 writes
        # nothing; a refused apply undoes its partial writes; WsecAfterGtk after a group key
        k = body(MP, "static VOID WlanBrcmfmacKeys(")
        self.assertIn('WlanReadVar(Device, L"AllAsBrcmfmac", 1)', k)
        for key in ("RoamEngine", "WnmDefault", "ArpNdOffload", "FakeFrag", "JoinPrefDefault", "WsecAfterGtk"):
            self.assertIn(f'all ? 1u : WlanReadVar(Device, L"{key}", 1)', k)
        self.assertIn('{"bcn_timeout", 2u, BCM_ROAMOFF_BCN_TIMEOUT}, {"roam_off", 0u, 1u}', k)
        self.assertIn('{"arp_ol", 0x9u, 0u}, {"arpoe", 1u, 0u}, {"ndoe", 1u, 0u}', k)
        self.assertIn("BCM_C_SET_FAKEFRAG_IOCTL", k)
        self.assertIn("bcm_join_pref_default(jp, sizeof(jp))", k)
        kv = body(MP, "static VOID WlanKvKey(")
        self.assertIn("if (a == BCM_VAR_NONE)\n        return;", kv)
        kw = body(MP, "static BOOLEAN WlanKvWrite(")
        self.assertIn("(VOID)WlanSetU32(bus, Kv[j].Name, Kv[j].Off, &dummy);", kw)
        con = body(MP, "static VOID WlanDoConnect(")
        self.assertLess(con.index("WlanBrcmfmacKeys(Device, w, bus);"), con.index("BcmBusConnect("))
        keys = body(MP, "static VOID WlanDoKeys(")
        g = keys.index("!e->Delete && !e->HasPeer && st == NDIS_STATUS_SUCCESS && w->VarWsecAfterGtk == 1")
        self.assertIn('WlanSetU32(bus, "wsec", ws | 0x4u', keys[g:])
        hook = body(MP, "static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)\n{")
        self.assertIn("bcm_fw_move_class(Ev->event_type, Ev->status)", hook)
        self.assertIn("other ? &w->FwMoveOther : &w->FwMoveSame", hook)
        for r in ("WlanVarAllAsBrcmfmac", "WlanRoamEngine", "WlanWnmDefault", "WlanArpNd", "WlanFakeFrag",
                  "WlanJoinPref", "WlanWsecAfterGtk", "WlanFwMoves", "WlanFwMoveSame", "WlanFwMoveOther",
                  "WlanFwRoamAttempts"):
            self.assertIn(f'L"{r}"', MP)
        self.assertIn("Ctx->WnmBefore = before;", BUS)

    def test_firmware_set_one_variable(self):
        # 0.1.39.0: Parameters FirmwareSet N selects FirmwareFileN/NvramFileN/ClmFileN/TxcapFileN,
        # 0 = the old names; a missing suffixed path fails, never mixes sets; receipt FirmwareSet
        fs = body(BUS, "static ULONG BcmFirmwareSet(")
        self.assertIn('L"FirmwareSet"', fs)
        self.assertIn("v > 9", fs)
        pp = body(BUS, "static NTSTATUS BcmParamPath(")
        self.assertIn("ULONG set = BcmFirmwareSet(Driver);", pp)
        self.assertIn("(WCHAR)(L'0' + set)", pp)
        self.assertNotIn("RtlInitUnicodeString(&name, Name);\n        if (!NT_SUCCESS(status)) {\n            RtlInitUnicodeString", pp)
        self.assertIn('BcmWriteReceipt(Device, L"FirmwareSet",', BUS)
        for n in ('L"FirmwareFile"', 'L"NvramFile"', 'L"ClmFile"', 'L"TxcapFile"'):
            self.assertIn(n, BUS)

    def test_dialect_keys(self):
        # 0.1.40.0: every H2D post goes through bcm_mb_ring_commit_item (phase per ring), D2H
        # phase checked, keys read at device start before host_cap, EscanParamsVer at scan
        import re
        self.assertIsNone(re.search(r"bcm_mb_ring_commit\((\w+), 1\)", BUS))   # no unstamped H2D post
        self.assertEqual(BUS.count("bcm_mb_ring_commit_item("), 8)
        self.assertIsNone(re.search(r"bcm_mb_ring_consume\(", BUS))             # D2H flips its phase
        self.assertIn('BcmParamDword(WdfDeviceGetDriver(Device), L"PhaseBits", 2)', BUS)
        self.assertIn('BcmParamDword(WdfDeviceGetDriver(Device), L"HdrFlagBit0", 1)', BUS)
        self.assertLess(BUS.index('L"PhaseBits", 2)'), BUS.index("BcmTcmWr32(Ctx, sh + BCM_SH_HOST_CAP, hc);"))
        self.assertIn("bcm_mb_host_cap_dialect(bcm_mb_host_cap(Ctx->ShFlags), Ctx->PhaseBits)", BUS)
        self.assertIn("fr->hdr_mode = Ctx->HdrMode;", BUS)
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        for r in ("D2hPhaseMismatch", "H2dRingWraps", "LiveShTrapAddr", "FwConsoleTrap"):
            self.assertIn(f'L"{r}"', lt)
        run = body(BUS, "ULONG BcmBusEscanRunEx(")
        self.assertIn("Ctx->EscanVerUsed = ver;", run)                       # refused -> scan_ver form
        self.assertIn('WlanReadVar(device, L"EscanParamsVer", 4) == 3 ? 3u : 0u', MP)
        self.assertIn('L"FirmwareSet"', BUS)                                  # carried from 0.1.39.0

    def test_per_ring_scan_snapshot(self):
        # 0.1.41.0 (EXP2588-92: H2dRingWraps was a sum): per-ring wraps / mismatches and a
        # snapshot of every ring at START / EXIT / FINAL / AFTER of the associated scan, so one
        # scan names the ring that freezes.  Receipts only: no ring is written by the snapshot.
        snap = body(BUS, "static VOID BcmRingSnap(")
        self.assertNotIn("BcmIdxWr16", snap)
        self.assertNotIn("commit", snap)
        self.assertIn("BCM_RING_H2D_COUNT", snap)
        self.assertIn("Ctx->FlowRing[i]", snap)
        self.assertIn("BCM_RING_CTRL_COMPLETE + i", snap)
        self.assertIn("bcm_rsnap_exit_due(", snap)
        self.assertIn("BcmRingSnap(Ctx, scan, BCM_RS_START, Ctx->PhaseHome);", BUS)
        self.assertIn("BcmRingSnapOn(Ctx, BCM_RS_EXIT, b.channel);", BUS)
        self.assertIn("BcmRingSnapOn(Ctx, BCM_RS_FINAL,", BUS)
        poll = body(BUS, "static VOID BcmPhasePoll(")
        self.assertGreater(poll.index("BcmRingSnap(Ctx, scan, BCM_RS_AFTER, 0);"), poll.index("InterlockedExchange(&Ctx->PhaseOn, 0);"))   # 0.1.43.0: closed first
        for r in ("H2dWrapsCtrlSubmit", "H2dWrapsRxPost", "H2dWrapsFlow0", "H2dWrapsFlow3",
                  "D2hMismatchCtrl", "D2hMismatchTx", "D2hMismatchRx", "RingSnap", "RingSnapScan",
                  "RingFrozenMask"):
            self.assertIn(f'L"{r}"', BUS)
        self.assertIn("int bcm_rsnap_exit_due(", MSGBUF_C)

    def test_dialect_keys_0141_default_off(self):
        # 0.1.41.0 (WIFI-T2-NEWER-DIALECT (b) (c) (e)): one Parameters key each, max 1, read at
        # device start; host_cap bits only through bcm_mb_host_cap_extra (the macOS gates);
        # the macOS event set only with event_msgs_ext; receipts echo the live values.
        for k in ("PktTxStatus", "DsInbandDw", "EventMaskMac"):
            self.assertIn(f'BcmParamDword(WdfDeviceGetDriver(Device), L"{k}", 1);', BUS)
            self.assertIn(f'BcmWriteReceipt(Device, L"{k}", Ctx->', BUS)
        self.assertIn("bcm_mb_host_cap_extra(bcm_mb_host_cap_dialect(bcm_mb_host_cap(Ctx->ShFlags), Ctx->PhaseBits),", BUS)
        self.assertNotIn("BCM_HOSTCAP_PKT_TXSTATUS", BUS)       # never set directly
        self.assertNotIn("BCM_HOSTCAP_DS_INBAND_DW", BUS)
        le = body(BUS, "NTSTATUS BcmBusLinkEvents(") + LINKSET
        self.assertIn("if (Ctx->EventMaskMac == 1 && Ctx->EventMsgsExt) {", le)
        self.assertIn("bcm_event_mask_build(mask, sizeof(mask), Ctx->EventMsgsExt ? 1 : 0, events, 16);", le)
        for r in ("HostCapRefused", "ShFlagsFw", "EventMaskMacUsed", "TxStatusTailNz", "TxStatusTailLast",
                  "EventsOther", "EventsOtherLast"):
            self.assertIn(f'L"{r}"', BUS)
        # pkt lifetime is not a key: macOS writes it only for packets with a deadline
        self.assertNotIn('L"PktLifetime"', BUS)

    def test_offchannel_host_keys_0142(self):
        # 0.1.42.0 (WIFI-T2-OFFCHANNEL-HOST): GET-only receipts at radio up (no SET there);
        # ScanHomeAwayMs SETs only when non-zero and only on an associated scan; ScanEndDoorbell
        # only when 1, after SCAN_COMPLETE, under FlowLock, one doorbell per scan.
        rv = body(BUS, "VOID BcmBusScanVarsReceipt(")
        self.assertIn("BcmGetVarBuf(Ctx, bcm_scanvar_names[i]", rv)
        self.assertNotIn("BcmSetVar", rv)
        self.assertIn('L"FwScanVars"', rv)
        ha = body(BUS, "VOID BcmBusScanHomeAway(")
        self.assertLess(ha.index("if (!Ctx->ScanHomeAwayMs)"), ha.index("BcmSetVarU32("))
        self.assertIn('L"ScanHomeAwayReadBack"', ha)
        db = body(BUS, "VOID BcmBusScanEndDoorbell(")
        self.assertLess(db.index("if (Ctx->ScanEndDoorbell != 1)"), db.index("KeAcquireSpinLock(&Ctx->FlowLock"))
        self.assertEqual(db.count("BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);"), 1)
        # 0.1.45.0: per scan from the device key, bounded 0..1000 (larger -> 0, as the common key rule)
        self.assertIn('bus->ScanHomeAwayMs = WlanReadVar(device, L"ScanHomeAwayMs", BCM_SCAN_HOME_AWAY_MAX);', MP)
        self.assertIn('BcmParamDword(WdfDeviceGetDriver(Device), L"ScanEndDoorbell", 1);', BUS)
        scan = body(MP, "case WLAN_WORK_SCAN: {")
        self.assertIn("if (assoc0)\n                        BcmBusScanHomeAway(device, bus);", scan)
        self.assertLess(scan.index("BcmBusScanHomeAway("), scan.index("BcmBusEscanRunEx("))
        self.assertLess(scan.index("BcmBusPhaseComplete(bus);"), scan.index("BcmBusScanEndDoorbell(bus);"))
        self.assertIn("if (assoc0)\n                BcmBusScanEndDoorbell(bus);", scan)
        self.assertEqual(MP.count("BcmBusScanVarsReceipt(Device, bus);"), 1)

    def test_review_0142_fixes_0143(self):
        # finding 1: the record closes (PhaseOn 0) under PhaseLock with the poll verdict, and the
        # AFTER sample carries the scan number it belongs to
        poll = body(BUS, "static VOID BcmPhasePoll(")
        lk = poll.index("KeAcquireSpinLock(&Ctx->PhaseLock, &irql);")
        clr = poll.index("InterlockedExchange(&Ctx->PhaseOn, 0);")
        rel = poll.index("KeReleaseSpinLock(&Ctx->PhaseLock, irql);")
        self.assertTrue(lk < clr < rel)
        self.assertGreater(poll.index("BcmRingSnap(Ctx, scan, BCM_RS_AFTER, 0);"), rel)
        self.assertIn("bcm_rsnap_store(&Ctx->RSnap, Scan, Point,", BUS)
        self.assertIn('L"RingSnapStale"', BUS)
        # finding 2: restore the radio-up value after a SET; no SET without a value to restore
        ha = body(BUS, "VOID BcmBusScanHomeAway(")
        self.assertLess(ha.index("if (Ctx->ScanHomeAwayOrig == 0xffffffffu) {"), ha.index("BcmSetVarU32("))
        self.assertIn("Ctx->ScanHomeAwayDirty = 1;", ha)
        rs = body(BUS, "VOID BcmBusScanHomeAwayRestore(")
        self.assertIn('BcmSetVarU32(Ctx, "scan_home_away_time", Ctx->ScanHomeAwayOrig, &fw);', rs)
        self.assertLess(rs.index("if (!Ctx->ScanHomeAwayDirty)"), rs.index("BcmSetVarU32("))
        scan = body(MP, "case WLAN_WORK_SCAN: {")
        self.assertLess(scan.index("BcmBusPhaseComplete(bus);"), scan.index("BcmBusScanHomeAwayRestore(device, bus);"))
        self.assertLess(scan.index("BcmBusScanHomeAwayRestore(device, bus);"), scan.index("WlanIndicateHeader(device, WDI_INDICATION_SCAN_COMPLETE"))

    def test_escan_keys_0144_default_off(self):
        # 0.1.44.0 (WIFI-T2-ESCAN-PARAMS): the escan request changes only through BcmEscanKeys,
        # each key only when 1; LOW_PRIO only on an associated escan; both build sites patched;
        # the raw fixed part of the request and wlc_ver are receipts (GET only).
        k = body(BUS, "static VOID BcmEscanKeys(")
        self.assertIn("if (Ctx->EscanTimesMac == 1)", k)
        self.assertIn("Ctx->ScanAssoc ? BCM_ESCAN_MAC_ACTIVE_ASSOC : BCM_ESCAN_MAC_ACTIVE", k)
        self.assertIn("if (Ctx->ScanLowPrio == 1 && Ctx->ScanAssoc)", k)
        self.assertEqual(BUS.count("bcm_escan_patch("), 2)
        self.assertEqual(BUS.count("BcmEscanKeys(Ctx, prm, pl,"), 2)
        # 0.1.45.0: read per scan from the device key (was Parameters at device start)
        for key in ("EscanTimesMac", "ScanLowPrio"):
            self.assertIn(f'bus->{key} = WlanReadVar(device, L"{key}", 1);', MP)
            self.assertNotIn(f'L"{key}", 1);', BUS)
        for r in ("EscanReqRaw", "EscanReqAssoc", "FwWlcVer", "FwWlcVerFw"):
            self.assertIn(f'L"{r}"', BUS)
        rv = body(BUS, "VOID BcmBusScanVarsReceipt(")
        self.assertIn('BcmGetVarBuf(Ctx, "wlc_ver"', rv)
        self.assertNotIn("BcmSetVar", rv)
        scan = body(MP, "case WLAN_WORK_SCAN: {")
        self.assertLess(scan.index("bus->ScanAssoc = assoc0;"), scan.index("BcmBusEscanRunEx("))

    def test_stop_order_0145(self):
        # 0.1.45.0 (EXP2613: BcmBusLiveTick read TCM after the function left D0; the live
        # timer stopped only in ReleaseHardware, which an ordered restart never reaches).
        # Order: client readers -> bus readers (gate, ISR barrier, DPC flush, locks, mask)
        # in D0ExitPreInterruptsDisabled; chip reset in D0Exit; nothing after.
        self.assertIn("pnp.EvtDeviceD0ExitPreInterruptsDisabled = WlanEvtD0ExitPreInterruptsDisabled;", MP)
        self.assertIn("pnp.EvtDeviceD0Exit = WlanEvtD0Exit;", MP)
        cr = body(MP, "static VOID WlanStopClientReaders(")
        self.assertLess(cr.index("InterlockedExchange(&w->LiveStop, 1);"), cr.index("WdfTimerStop(w->Live, TRUE);"))
        self.assertLess(cr.index("WdfTimerStop(w->Live, TRUE);"), cr.index("WdfWorkItemFlush(w->Work);"))
        pre = body(MP, "NTSTATUS WlanEvtD0ExitPreInterruptsDisabled(")
        self.assertLess(pre.index("WlanStopClientReaders(w);"), pre.index("BcmBusStopReaders(Device, bus);"))
        self.assertNotIn("BcmBusQuiesceChip", pre)
        d0x = body(MP, "NTSTATUS WlanEvtD0Exit(")
        self.assertLess(d0x.index("if (TargetState == WdfPowerDeviceD3Final)\n        BcmBusQuiesceChip(Device, bus);"),
                        d0x.index("bus->DxDone = TRUE;"))   # chip-wide reset only at removal (fn1 shares the chip)
        sr = body(BUS, "VOID BcmBusStopReaders(")
        order = ["InterlockedExchange(&Ctx->HwStopped, 1);", "InterlockedExchange(&Ctx->DataUp, 0);",
                 "InterlockedExchange(&Ctx->RingsUp, 0)", "WdfInterruptSynchronize(Ctx->Interrupt, BcmIsrBarrier, Ctx);",
                 "KeFlushQueuedDpcs();", "KeAcquireSpinLock(&Ctx->FlowLock, &irql);",
                 "KeAcquireSpinLock(&Ctx->RxLock, &irql);", "KeAcquireSpinLock(&Ctx->PhaseLock, &irql);",
                 "BcmPcie2Wr(Ctx, Ctx->MbMaskReg, 0);"]
        pos = [sr.index(x) for x in order]
        self.assertEqual(pos, sorted(pos))
        self.assertNotIn("bcm_bp_watchdog_reset", sr)
        rel = body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device")
        self.assertIn("if (!ctx->DxDone) {", rel)
        self.assertNotIn("bcm_bp_watchdog_reset", rel)          # only via BcmBusQuiesceChip
        self.assertNotIn("BcmPcie2Wr(", rel)
        # 0.1.52.0: the stop path arms the watchdog with bcm_bp_watchdog_fire (no read after it)
        self.assertEqual(BUS.count("bcm_bp_watchdog_fire(&bp, Ctx->Cores);"), 1)
        # every asynchronous reader is gated
        self.assertIn("if (!BcmBusHwOk(Ctx) || !InterlockedCompareExchange(&Ctx->RingsUp, 0, 0))", body(BUS, "BOOLEAN BcmBusLiveTick("))
        self.assertIn("if (!BcmBusHwOk(ctx) || !InterlockedCompareExchange(&ctx->RingsUp, 0, 0))", body(BUS, "BcmEvtDpc(_In_ WDFINTERRUPT"))
        self.assertIn("!InterlockedCompareExchange(&ctx->HwStopped, 0, 0) && ctx->Bar0 && ctx->MbIntReg", body(BUS, "BcmEvtIsr(_In_ WDFINTERRUPT"))
        self.assertIn("if (!BcmBusHwOk(Ctx))\n        return STATUS_DEVICE_NOT_READY;", body(BUS, "NTSTATUS BcmIoctl("))
        self.assertIn("if (!BcmBusHwOk(Ctx) || !bcm_flow_is_open(&Ctx->Flows, FlowId))", body(BUS, "NTSTATUS BcmTxPost("))
        self.assertIn("if (!want || !BcmBusHwOk(Ctx))", body(BUS, "static ULONG BcmRxFillLocked("))
        self.assertIn("if (!BcmBusHwOk(Ctx)) {", body(BUS, "VOID BcmBusScanEndDoorbell("))
        # the gate opens only at PrepareHardware; a D0 re-entry after a quiesce stays closed
        self.assertIn("InterlockedExchange(&ctx->HwStopped, 0);", body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device"))
        self.assertEqual(BUS.count("InterlockedExchange(&ctx->HwStopped, 0);") + BUS.count("InterlockedExchange(&Ctx->HwStopped, 0);"), 1)
        self.assertLess(body(BUS, "VOID BcmBusD0EntryPostInterruptsEnabled(").index("if (ctx->DxDone) {"),
                        body(BUS, "VOID BcmBusD0EntryPostInterruptsEnabled(").index("BcmMsgbufUp(Device, ctx);"))

    def test_per_scan_keys_and_records_0145(self):
        # 0.1.45.0 (connect-session plan): the three scan keys are read before every scan, before
        # the SET / escan build; every scan record carries the keys it used; RingSnap carries the
        # TX counter per point and a verdict; the event log records codes + ms at any time.
        scan = body(MP, "case WLAN_WORK_SCAN: {")
        for k in ("ScanHomeAwayMs", "EscanTimesMac", "ScanLowPrio"):
            self.assertLess(scan.index(f'bus->{k} = WlanReadVar(device, L"{k}"'), scan.index("BcmBusScanHomeAway(device, bus);"))
        self.assertLess(scan.index("bus->ScanAssocModeUsed = mode;"), scan.index("BcmBusEscanRunEx("))
        self.assertIn("bcm_rsnap_begin(&Ctx->RSnap, Ctx->PhaseHome, BcmScanKeysWord(Ctx));", BUS)
        self.assertIn('L"EscanReqKeys", BcmScanKeysWord(Ctx)', BUS)
        self.assertIn("(uint32_t)InterlockedCompareExchange(&Ctx->TxPosted, 0, 0), (const uint32_t (*)[2])e);", BUS)
        for r in ("RingSnapKeys", "RingSnapVerdict", "RingSnapTxDuring", "EvLast", "EvLastTotal"):
            self.assertIn(f'L"{r}"', BUS)
        ev = body(BUS, "static VOID BcmEvHist(")
        self.assertIn("bcm_evlog_push(&Ctx->EvLog, Type, BcmTraceMs(Ctx));", ev)
        self.assertIn("InterlockedIncrement(&Ctx->EvOther);", ev)
        self.assertEqual(BUS.count("InterlockedIncrement(&Ctx->EvOther);"), 1)   # any time, one place

    def test_device_gone_0146(self):
        # 0.1.46.0 (EXP2617: memory space off -> every BAR read faults; with the m1n1 fix they
        # return all-ones): two all-ones reads of the shared flags = gone; the gate closes as in
        # the stop sequence, an ioctl waiter is released, no drain/unmask/reset afterwards.
        g = body(BUS, "static BOOLEAN BcmCheckGone(_In_ PBCM_BUS Ctx, _In_ ULONG Where)\n{")
        self.assertIn("bcm_dev_gone(f1, f2)", g)
        order = ["InterlockedExchange(&Ctx->HwStopped, 1);", "InterlockedExchange(&Ctx->DataUp, 0);",
                 "InterlockedExchange(&Ctx->RingsUp, 0);", "KeSetEvent(&Ctx->IoctlDone, IO_NO_INCREMENT, FALSE);"]
        pos = [g.index(x) for x in order]
        self.assertEqual(pos, sorted(pos))
        self.assertNotIn("KeFlushQueuedDpcs", g)             # callable from a reader: no waiting
        lt = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertLess(lt.index("if (BcmCheckGone(Ctx, 1))"), lt.index("BcmTcmRd32(Ctx, Ctx->SharedAddr + 4)"))
        dpc = body(BUS, "BcmEvtDpc(_In_ WDFINTERRUPT")
        self.assertLess(dpc.index("if (st == 0xffffffffu && BcmCheckGone(ctx, 2))"), dpc.index("BcmPcie2Wr(ctx, ctx->MbIntReg, st);"))
        io = body(BUS, "NTSTATUS BcmIoctl(")
        self.assertIn("return STATUS_DEVICE_REMOVED;        /* 0.1.46.0: released by BcmCheckGone */", io)
        self.assertIn("if (BcmCheckGone(Ctx, 3))", io)
        self.assertNotIn("BcmCheckGone", body(BUS, "BcmEvtIsr(_In_ WDFINTERRUPT"))   # never TCM reads at DIRQL
        self.assertIn("InterlockedIncrement(&ctx->IsrAllOnes);", body(BUS, "BcmEvtIsr(_In_ WDFINTERRUPT"))
        q = body(BUS, "VOID BcmBusQuiesceChip(")
        # 0.1.48.0: the skip follows the stop plan (re-probed), not the earlier gone flag
        self.assertLess(q.index("if (!Ctx->StopPlan.alive) {"), q.index("bcm_bp_watchdog_fire"))
        self.assertIn("InterlockedExchange(&ctx->DevGone, 0);", body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device"))
        self.assertIn("BcmBusGoneReceipts(Device, BcmBusGetContext(Device));", MP)

    def test_prev_stop_record_0147(self):
        # 0.1.47.0 (EXP2627): the next start's receipt clear deleted the stop record of a restart.
        # The four stop values are read before the delete loop and written back as Prev* after it;
        # D0Exit compares the target state by name (D3Final = 5, D3 = 4), never by a number.
        cl = body(BUS, "static VOID BcmClearReceipts(")
        self.assertLess(cl.index("WdfRegistryQueryULong(key, &pn, &prev[k])"), cl.index("ZwDeleteValueKey(h, &name)"))
        self.assertLess(cl.index('L"ReceiptsCleared"'), cl.index("BcmWriteReceipt(Device, BcmStopRecordPrev[k], prev[k]);"))
        for n in ("WlanD0ExitTarget", "StopReaders", "QuiesceChip", "ReleaseAfterDx"):
            self.assertIn(f'L"{n}"', BUS)
            self.assertIn(f'L"Prev{n}"', BUS)
        d0x = body(MP, "NTSTATUS WlanEvtD0Exit(")
        self.assertIn("if (TargetState == WdfPowerDeviceD3Final)", d0x)
        self.assertIsNone(__import__("re").search(r"TargetState\s*[=!<>]=?\s*\d", d0x))
        self.assertLess(d0x.index("WlanWriteCounters(Device);"), d0x.index("BcmBusFlushReceipts(Device);"))
        self.assertIn("BcmBusFlushReceipts(Device);", body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device"))

    def test_stop_after_gone_0148(self):
        # 0.1.48.0 (EXP2633): gone -> memory space back -> disable left the firmware running with
        # bus mastering on while the host DMA memory was freed; the storm guard was one-shot.
        sr = body(BUS, "VOID BcmBusStopReaders(")
        probe = sr.index("probe = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Ctx->Tcm + Ctx->SharedAddr + BCM_SH_FLAGS));")
        plan = sr.index("bcm_stop_plan_make(&Ctx->StopPlan, gone ? 1 : 0, probe, Ctx->StopD3Final ? 1 : 0, Ctx->FwStarted ? 1 : 0);")
        mask = sr.index("if (Ctx->StopPlan.mask && Ctx->Bar0 && Ctx->MbMaskReg)")
        self.assertTrue(sr.index("KeFlushQueuedDpcs();") < probe < plan < mask)
        self.assertIn("if (Ctx->StopPlan.recovered)\n            InterlockedExchange(&Ctx->DevGone, 0);", sr)
        q = body(BUS, "VOID BcmBusQuiesceChip(")
        self.assertIn("BOOLEAN can = Ctx->StopPlan.reset && Ctx->FwStarted", q)   # 0.1.68.0: same condition, key-chosen reset
        self.assertLess(q.index("bcm_bp_watchdog_fire"), q.index("if (Ctx->StopPlan.bme_off)\n        BcmBusMasterOff(Ctx);"))
        self.assertIn("BcmBusMasterOff(Ctx);", body(BUS, "static BOOLEAN BcmCheckGone(_In_ PBCM_BUS Ctx, _In_ ULONG Where)\n{"))
        pre = body(MP, "NTSTATUS WlanEvtD0ExitPreInterruptsDisabled(")
        self.assertLess(pre.index("bus->StopD3Final = TargetState == WdfPowerDeviceD3Final ? 1u : 0u;"), pre.index("BcmBusStopReaders(Device, bus);"))
        rel = body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device")
        self.assertLess(rel.index("ctx->StopD3Final = 1;"), rel.index("BcmBusStopReaders(Device, ctx);"))
        # storm guard: re-armed at every start and after every firing
        prep = body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device")
        for x in ("InterlockedExchange(&ctx->IsrCount, 0);", "InterlockedExchange(&ctx->GuardQueued, 0);",
                  "InterlockedExchange(&ctx->StormGuard, 0);"):
            self.assertIn(x, prep)
        g = body(BUS, "BcmGuardDpc(_In_ PKDPC Dpc")
        self.assertLess(g.index("PCI_CMD_INTX_DISABLE"), g.index("InterlockedExchange(&ctx->GuardQueued, 0);"))
        self.assertIn('L"GuardFires"', BUS)
        self.assertIn('L"StopPlan"', BUS)

    def test_storm_guard_every_state_0149(self):
        # 0.1.49.0 (EXP2633: 62 000 interrupts/s took the guest down; the guard counted only
        # unclaimed entries, once per device object).  The detector runs on every ISR entry
        # before the return, outside the RingsUp/HwStopped gate, for claimed and unclaimed.
        isr = body(BUS, "BcmEvtIsr(_In_ WDFINTERRUPT")
        gate = isr.index("if (!InterlockedCompareExchange(&ctx->HwStopped, 0, 0) && ctx->Bar0 && ctx->MbIntReg) {")
        det = isr.index("bcm_storm_isr(&ctx->Storm, KeQueryInterruptTime(), claimed ? 1 : 0);")
        self.assertLess(gate, det)
        self.assertEqual(isr.count("return"), 1)                   # one exit, after the detector
        self.assertLess(det, isr.index("return claimed;"))
        self.assertNotIn("return TRUE;", isr)
        g = body(BUS, "BcmGuardDpc(_In_ PKDPC Dpc")
        self.assertLess(g.index("BcmPcie2Wr(ctx, ctx->MbMaskReg, 0);"), g.index("PCI_CMD_INTX_DISABLE"))
        self.assertIn("if (BcmBusHwOk(ctx) && ctx->MbMaskReg)", g)
        for r in ("GuardFires", "GuardLastReason", "GuardLastAtMs"):
            self.assertIn(f'L"{r}"', BUS)
        self.assertIn("bcm_storm_reset(&ctx->Storm);", body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device"))

    def test_start_after_gone_0151(self):
        # 0.1.51.0 (EXP2636: the Wi-Fi function's own INTx, vINTID 695, stormed on the start after
        # a gone).  The start masks and acks the mailbox before the interrupt object exists; the
        # ISR claims and clears any set bit also before the rings are up.
        prep = body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device")
        tail = prep[prep.index("BcmChipInventory(Device, ctx, desc);"):]
        self.assertLess(tail.index("BcmQuietMailbox(Device, ctx);"), tail.index("BcmConnectInterrupt(Device, ctx, ResourcesRaw, ResourcesTranslated);"))
        q = body(BUS, "static VOID BcmQuietMailbox(")
        order = ["BcmSelectMbRegs(Ctx);", "BcmPcie2Wr(Ctx, Ctx->MbMaskReg, 0);", "st = BcmPcie2Rd(Ctx, Ctx->MbIntReg);",
                 "BcmPcie2Wr(Ctx, Ctx->MbIntReg, st);"]
        pos = [q.index(x) for x in order]
        self.assertEqual(pos, sorted(pos))
        self.assertIn("if (!Ctx->Bar0 || !Ctx->Pcie2Rev)", q)
        isr = body(BUS, "BcmEvtIsr(_In_ WDFINTERRUPT")
        self.assertIn("uint32_t plan = bcm_isr_plan(up ? 1 : 0, st);", isr)
        early = isr[isr.index("if (plan == BCM_ISR_EARLY) {"):isr.index("} else if (plan == BCM_ISR_CLAIM) {")]
        self.assertLess(early.index("ctx->MbMaskReg), 0);"), early.index("ctx->MbIntReg), st);"))
        self.assertIn("claimed = TRUE;", early)
        self.assertIn("BcmSelectMbRegs(Ctx);", body(BUS, "static VOID BcmMsgbufUp("))
        self.assertIn("InterlockedCompareExchange(&ctx->UnclaimedSnapTaken, 1, 0) == 0", isr)   # once per start
        for r in ("StartMbIntBefore", "StartMbIntAfter", "IsrEarly", "IsrEarlyLast", "IsrUnclaimedSnap"):
            self.assertIn(f'L"{r}"', BUS)

    def test_stop_markers_0150(self):
        # 0.1.50.0 (EXP2634: Prev* absent after an ordered system restart - the registry is no
        # evidence that late).  Config-space markers on the HV log: first and last action of
        # both power-down callbacks, release, D0 entry, tick heartbeat, tick after stop.
        pre = body(MP, "NTSTATUS WlanEvtD0ExitPreInterruptsDisabled(")
        first = pre.index("BcmBusMarker(bus, BCM_MK_PREDISABLE_IN);")
        self.assertLess(first, pre.index("WlanStopClientReaders(w);"))
        self.assertLess(pre.index("BcmBusStopReaders(Device, bus);"), pre.index("BcmBusMarker(bus, BCM_MK_PREDISABLE_OUT);"))
        self.assertIn("0x40u | (TargetState & 0xfu)", pre)
        d0x = body(MP, "NTSTATUS WlanEvtD0Exit(")
        self.assertLess(d0x.index("BcmBusMarker(bus, BCM_MK_D0EXIT_IN);"), d0x.index("BcmBusQuiesceChip(Device, bus);"))
        self.assertLess(d0x.index("bus->DxDone = TRUE;"), d0x.index("BcmBusMarker(bus, BCM_MK_D0EXIT_OUT);"))
        tick = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertLess(tick.index("BcmBusMarker(BcmBusGetContext(device), BCM_MK_TICK_STOPPED);"), tick.index("BcmBusLiveTick(device, bus)"))
        self.assertIn("(InterlockedIncrement(&w->LiveTicks) & 7) == 1", tick)
        self.assertIn("BcmMarker(ctx, BCM_MK_RELEASE_IN);", body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device"))
        self.assertIn("BcmMarker(Ctx, BCM_MK_TICK_STOPPED);", body(BUS, "BOOLEAN BcmBusLiveTick("))
        # marker values stay outside the stage breadcrumb scheme (low 6 bits 0 or a single bit)
        hdr = (W / "windows/bcmbus/BcmBus.h").read_text()
        import re
        vals = [int(v, 16) for v in re.findall(r"#define BCM_MK_[A-Z0-9_]+\s+0x([0-9a-f]+)u", hdr)]
        self.assertEqual(len(vals), 8)
        for v in vals:
            low = v & 0x3f
            self.assertFalse(low == 0 or (low & (low - 1)) == 0, hex(v))

    def test_quiesce_no_access_after_watchdog_0152(self):
        # 0.1.52.0 (EXP2639: faulted BAR0 reads from BcmBpRd32 at RESET_CTL/IOCTL after the
        # stop's watchdog reset at an ordered restart): CR4 passive first, then the watchdog
        # armed as the last access; the stop path never uses the read-after-reset variant.
        q = body(BUS, "VOID BcmBusQuiesceChip(")
        self.assertLess(q.index("bcm_bp_cr4_set_passive(&bp, Ctx->Cores);"), q.index("bcm_bp_watchdog_fire(&bp, Ctx->Cores);"))
        self.assertNotIn("bcm_bp_watchdog_reset", q)
        tail = q[q.index("bcm_bp_watchdog_fire(&bp, Ctx->Cores);"):]
        for x in ("bcm_bp_", "BcmPcie2", "BcmTcm", "READ_REGISTER", "WRITE_REGISTER", "BcmBpRd", "BcmBpWr"):
            self.assertNotIn(x, tail[len("bcm_bp_watchdog_fire(&bp, Ctx->Cores);"):], x)
        rel = body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device")
        self.assertNotIn("bcm_bp_watchdog_reset", rel)

    def test_key_counters_no_dangling_else(self):
        # review (0.1.33.0, d2bc02348): the D6 block between the KeysAdd branch and its else
        # made KeysAddFail count every key op where D6 did not apply.  The counter is chosen
        # by bcm_key_outcome (host-tested) and a switch; KeysAddFail is reached only through
        # BCM_KEYOUT_ADD_FAIL, never through a bare else.
        keys = body(MP, "static VOID WlanDoKeys(")
        self.assertIn("switch (bcm_key_outcome(e->Delete ? 1 : 0, st == NDIS_STATUS_SUCCESS ? 1 : 0)) {", keys)
        i = keys.index("InterlockedIncrement(&w->KeysAddFail);")
        self.assertIn("case BCM_KEYOUT_ADD_FAIL:", keys[max(0, i - 80):i])
        self.assertEqual(keys.count("InterlockedIncrement(&w->KeysAddFail);"), 1)
        import re
        self.assertIsNone(re.search(r"\}\s*else\s*\n\s*InterlockedIncrement\(&w->KeysAddFail\)", keys))
        d6 = keys.index("w->VarWsecAfterGtk == 1")
        self.assertGreater(d6, keys.index("switch (bcm_key_outcome("))   # D6 after the counters

    def test_link_quality_and_statistics(self):
        # night (1): LINK_STATE_CHANGE after association (Learn: on a speed change or a quality
        # change > 5), samples on the worker only, GET_STATISTICS from the last sample
        smp = body(MP, "static VOID WlanLinkSample(")
        self.assertIn('BcmBusGetVarIn(bus, "sta_info", w->Bssid, 6, out, sizeof(out), &fw, &rl)', smp)
        self.assertIn("BCM_C_GET_RSSI_IOCTL", smp)
        self.assertLess(smp.index("bcm_sta_info_parse("), smp.index("BCM_C_GET_RSSI_IOCTL"))
        self.assertIn("bcm_linkq_update(&w->LinkQ, q, si.tx_kbps, si.rx_kbps)", smp)
        self.assertIn("if (!haveRssi)\n        return;", smp)
        ind = body(MP, "static VOID WlanIndicateLinkState(")
        self.assertIn("RtlCopyMemory(d.LinkStateChangeParameters.PeerMACAddress.Address, w->Bssid, 6);", ind)
        self.assertIn("WDI_INDICATION_LINK_STATE_CHANGE", ind)
        con = body(MP, "static VOID WlanDoConnect(")
        ok = con.index("InterlockedExchange(&w->ConnJoinedIdx, (LONG)c->Order[i]);")
        self.assertLess(ok, con.index("WlanQueueWork(Device, WLAN_WORK_LINKQ, 0, NULL);"))
        tm = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertIn("InterlockedCompareExchange(&w->LinkQPending, 1, 0) == 0", tm)
        self.assertNotIn("BcmBusGetVarIn", tm)                   # never an ioctl from the timer
        self.assertNotIn("BcmBusIoctlGet", tm)
        oid = MP[MP.index("case WDI_GET_STATISTICS: {"):MP.index("case WDI_TASK_CONNECT: {")]
        self.assertIn("stats.PeerMACStatistics.SimpleAssign(&mac, 1);", oid)
        self.assertNotIn("BcmBus", oid)                           # the OID never waits on the firmware
        for r in ("WlanLinkQSamples", "WlanLinkQIndications", "WlanLinkQStaFw", "WlanLinkQRssiSrc",
                  "WlanLinkQRssi", "WlanLinkQLast"):
            self.assertIn(f'L"{r}"', MP)


    def test_o2_guard(self):
        # W6 R1: a firmware move to another BSS is decided on the worker; key O2Guard 1 =
        # C_DISASSOC, peer cleared, DISASSOCIATION ROAMING_BETTER_AP_FOUND, loop-bounded
        hook = body(MP, "static VOID WlanEventHook(_In_opt_ PVOID HookCtx, _In_ const bcm_event *Ev)\n{")
        self.assertIn("WlanQueueWork(device, WLAN_WORK_O2, 0, NULL);", hook)
        self.assertNotIn("BcmBusDisconnect", hook)                 # no ioctl at DISPATCH
        work = body(MP, "VOID WlanEvtWork(")
        o2 = work[work.index("case WLAN_WORK_O2:"):]
        o2 = o2[:o2.index("break;\n        case") if "break;\n        case" in o2 else len(o2)]
        self.assertIn('w->VarO2Guard = WlanReadVar(device, L"O2Guard", 1);', o2)   # 0.1.67.1: off by default
        self.assertNotIn("WlanReadVarOr(device, L\"O2Guard\"", MP)
        order = ["KeClearEvent(&w->LinkEvent);", "InterlockedExchange(&w->ConnState, WLAN_CONN_DISCONNECTING);",
                 "(VOID)WlanWaitLink(w, WLAN_DISCONNECT_TIMEOUT_MS);", "WlanDropPeer(device);",
                 "WlanIndicateDisassociation(device, w->ConnPort, WDI_ASSOC_STATUS_ROAMING_BETTER_AP_FOUND);"]
        idx = [o2.index(x) for x in order]
        self.assertEqual(idx, sorted(idx))                                      # TASK_DISCONNECT order
        self.assertIn("bcm_o2_allow(&w->O2,", o2)
        self.assertLess(o2.index("BcmBusDisconnect(bus, w->Bssid, 3u, &fw)"), o2.index("WlanDropPeer(device);"))
        self.assertLess(o2.index("WlanDropPeer(device);"), o2.index("WDI_ASSOC_STATUS_ROAMING_BETTER_AP_FOUND"))
        for r in ("WlanVarO2Guard", "WlanO2Queued", "WlanO2Acted", "WlanO2Suppressed", "WlanO2NotAssoc"):
            self.assertIn(f'L"{r}"', MP)

    def test_link_events_receive_only(self):
        le = body(BUS, "NTSTATUS BcmBusLinkEvents(") + LINKSET
        for e in ("BCM_E_SET_SSID", "BCM_E_DEAUTH_IND", "BCM_E_DISASSOC_IND", "BCM_E_LINK"):
            self.assertIn(e, le)
        self.assertNotIn("BCM_C_SET_SSID", le)


    def test_scan_end_recreate_and_ring_gen_0154(self):
        # 0.1.54.0 (connect #1, EXP2658-2663): a ring created mid-scan is gated too, one created
        # after the scan end is fetched.  WORKAROUND key RecreateAtScanEnd (device key, per scan,
        # default 0): no mid-scan re-create, one re-create after BcmBusPhaseComplete when the
        # record shows the station ring frozen EXIT->FINAL.  Inert at 0.
        sw = MP[MP.index("BcmBusPhaseComplete(bus);                  /* 0.1.30.0 M1"):]
        sw = sw[:sw.index("WlanScanRecord(w, bus, assoc0")]
        self.assertIn("w->VarRecreateAtScanEnd == 1", sw)
        self.assertIn("BcmBusScanRingFrozenToFinal(bus)", sw)
        self.assertLess(sw.index("BcmBusScanRingFrozenToFinal(bus)"), sw.index("WlanStallRecover(device);"))
        self.assertIn("WORKAROUND", sw)
        self.assertIn('w->VarRecreateAtScanEnd = assoc0 ? WlanReadVar(device, L"RecreateAtScanEnd", 1) : 0;', MP)
        self.assertIn("w->VarRecreateAtScanEnd = 0;", MP)          # a mode-1 scan never acts on an old record
        tick = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertLess(tick.index("InterlockedIncrement(&w->StallRecoverSuppressedInScan);"), tick.index("WlanQueueWork(device, WLAN_WORK_RECOVER, 0, NULL);"))
        self.assertIn("InterlockedExchange(&w->ScanEndRecreateMs,", tick)
        for r in ("ScanEndRecreates", "ScanEndRecreateMs", "StallRecoverSuppressedInScan", "WlanVarRecreateAtScanEnd"):
            self.assertIn(f'L"{r}"', MP)
        fz = body(BUS, "BOOLEAN BcmBusScanRingFrozenToFinal(")
        self.assertIn("KeAcquireSpinLock(&Ctx->PhaseLock, &irql);", fz)
        self.assertIn("r->tx[BCM_RS_FINAL] != r->tx[BCM_RS_START]", fz)
        # receipt fix (i): the ring generation in every flowring RingSnap word
        self.assertIn("bcm_rsnap_pack_gen(rg, open, rg->w,", BUS)
        self.assertIn("Ctx->FlowGen[flow]++;", body(BUS, "BcmFlowCreate("))
        # FlowCreateMaxItems: one value for the ring and its create message
        self.assertIn('L"FlowCreateMaxItems"', BUS)
        self.assertIn("bcm_mb_flowring_init_n(", body(BUS, "BcmFlowCreate("))
        self.assertIn("(uint16_t)Ctx->FlowRing[Flow].max_item", BUS)

    def test_fw_trap_report_and_restart_0155(self):
        # 0.1.55.0 (EXP2686/EXP2689: a firmware trap - shared trap address set, no FWHALT - left
        # Wi-Fi silently dead for the boot).  Detection in the live tick (after the console tail),
        # every firmware I/O stops, the link is reported down, then a bounded function restart.
        tick = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertLess(tick.index('BcmConsoleTail(Device, Ctx, L"FwConsoleTrap");'),
                        tick.index("bcm_fwhealth_tick(&Ctx->FwHealth, trap, Ctx->MbData.fwhalt, hw,"))   # 0.1.57.0: + host word
        dead = body(BUS, "static VOID BcmFwDeadEnter(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        for x in ("InterlockedExchange(&Ctx->FwDead, 1);", "InterlockedExchange(&Ctx->DataUp, 0);",
                  "InterlockedExchange(&Ctx->ScanAbortReq, 1);", "KeSetEvent(&Ctx->IoctlDone, IO_NO_INCREMENT, FALSE);",
                  "bcm_fw_trap_record_ok(addr"):
            self.assertIn(x, dead)
        io = body(BUS, "NTSTATUS BcmIoctl(")
        self.assertEqual(io.count("if (InterlockedCompareExchange(&Ctx->FwDead, 0, 0))"), 2)
        self.assertLess(io.index("if (InterlockedCompareExchange(&Ctx->FwDead, 0, 0))"), io.index("bcm_mb_encode_ioctl("))
        prep = body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device")
        self.assertLess(prep.index("InterlockedExchange(&ctx->FwDead, 0);"), prep.index("BcmClearReceipts(Device);"))
        self.assertLess(prep.index("BcmClearReceipts(Device);"), prep.index("BcmFwTrapPrevReceipts(Device);"))
        rec = body(BUS, "ULONG BcmBusFwTrapRecover(")
        self.assertIn("bcm_fwrecover_plan(reportOnly, max, BCM_FWTRAP_WINDOW, &b, now, sub ? 1u : 0u)", rec)
        self.assertIn("KeQueryInterruptTime()", rec)
        self.assertLess(rec.index("ZwFlushKey"), rec.index("WdfDeviceSetFailed(Device, WdfDeviceFailedAttemptRestart);"))
        self.assertIn("WdfDeviceSetFailed(Device, WdfDeviceFailedNoRestart);", rec)
        self.assertIn("REG_OPTION_VOLATILE", body(BUS, "static NTSTATUS BcmFwTrapKey("))
        self.assertIn('L"FwTrapReportOnly", 1)', rec)
        self.assertIn('L"FwTrapRestartMax", 10, 3)', rec)
        # miniport: once per start, on the worker; link reported down before the restart
        timer = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertIn("if (BcmBusFwDeadTake(bus))\n            WlanQueueWork(device, WLAN_WORK_FWTRAP, 0, NULL);", timer)
        fn = body(MP, "static VOID WlanFwTrapped(_In_ WDFDEVICE Device)\n{")
        self.assertLess(fn.index("WlanIndicateDisassociation(Device, w->ConnPort, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);"),
                        fn.index("BcmBusFwTrapRecover(Device, bus)"))
        self.assertIn("case WLAN_WORK_FWTRAP:", MP)
        sw = MP[MP.index("if (BcmBusFwDead(bus)) {"):]
        self.assertLess(sw.index("final = 0xfffffffeu;"), sw.index("} else if (mode == 1) {"))
        for r in ("FwTrap", "FwTrapSource", "FwTrapAtMs", "FwTrapAddr", "FwTrapRecord", "FwTrapAction", "FwTrapRestarts",
                  "PrevFwTrapAddr", "PrevFwTrapAction", "FwTrapsThisBoot"):
            self.assertIn(f'L"{r}"', BUS)
        for r in ("WlanFwTraps", "WlanScanRefusedFwDead"):
            self.assertIn(f'L"{r}"', MP)

    def test_fw_trap_no_chip_writes_0156(self):
        # 0.1.56.0 (review of 0.1.55.0): a trapped firmware gets no doorbell (every ring bell and
        # the H2D mailbox go through BcmRingBell) and no flowring request (WlanDropPeer /
        # StallRecover delete flows); the detector debounces the trap address (host-tested).
        bell = body(BUS, "static VOID BcmRingBell(_In_ PBCM_BUS Ctx, _In_ bcm_mb_ring *Ring)\n{")
        self.assertLess(bell.index("if (InterlockedCompareExchange(&Ctx->FwDead, 0, 0)) {"), bell.index("BcmIdxWr16("))
        self.assertLess(bell.index("return;"), bell.index("BcmPcie2Wr(Ctx, Ctx->H2dMb0, 1);"))
        self.assertIn("BcmRingBell(Ctx, cs);", body(BUS, "static BOOLEAN BcmPostMbData("))
        fr = body(BUS, "static NTSTATUS BcmFlowRequest(")
        self.assertLess(fr.index("if (!BcmBusHwOk(Ctx) || InterlockedCompareExchange(&Ctx->FwDead, 0, 0))"), fr.index("KeClearEvent(&Ctx->FlowDone);"))
        self.assertIn('L"FwDeadBells"', BUS)
        self.assertIn("InterlockedExchange(&ctx->FwDeadBells, 0);", body(BUS, "BcmBusPrepareHardware(_In_ WDFDEVICE Device"))
        # the gone check stays ahead of the trap detector in the tick (gone wins)
        tick = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertLess(tick.index("if (BcmCheckGone(Ctx, 1))"), tick.index("bcm_fwhealth_tick("))

    def test_host_trap_buf_0157(self):
        # 0.1.57.0: HostTrapBuf (default 0 = 0.1.56.0 behaviour): the dext's host trap buffer.
        # Key read at device start; host_cap 0x20000 only via bcm_hosttrap_plan (flags2 bit 0);
        # address published before host-ready, buffer zeroed first; nothing written at +0x4c.
        self.assertIn('Ctx->HostTrapBuf = BcmParamDword(WdfDeviceGetDriver(Device), L"HostTrapBuf", 1);', BUS)
        self.assertIn("hc |= bcm_hosttrap_plan(Ctx->HostTrapBuf, f2, &used);", BUS)
        self.assertLess(BUS.index("hc |= bcm_hosttrap_plan("), BUS.index("BcmTcmWr32(Ctx, sh + BCM_SH_HOST_CAP, hc);"))
        pub = BUS[BUS.index("if (Ctx->HostTrapUsed == 1) {\n        /* 0.1.57.0 HostTrapBuf"):]
        self.assertLess(pub.index("RtlZeroMemory(Ctx->CbVa + Ctx->Mb.trap_off, BCM_MB_TRAPBUF_LEN);"),
                        pub.index("BcmTcmWr32(Ctx, sh + BCM_SH_HOST_TRAP_ADDR, (ULONG)la);"))
        self.assertLess(BUS.index("BcmTcmWr32(Ctx, sh + BCM_SH_HOST_TRAP_ADDR, (ULONG)la);"), BUS.index("BCM_SH_HOSTRDY_DB1)"))
        self.assertNotIn("0x4c", pub[:pub.index("BcmWriteReceipt(Device, L\"HostTrapBufUsed\"")].lower().replace("+0x4c (the dext", ""))
        self.assertEqual(BUS.count("BCM_SH_HOST_TRAP_ADDR"), 2)      # written in one place only
        tick = body(BUS, "BOOLEAN BcmBusLiveTick(")
        self.assertIn("if (Ctx->HostTrapUsed == 1 && Ctx->CbVa) {", tick)
        self.assertIn("Ctx->HostTrapUsed == 1 ? 1u : 0u", tick)
        for r in ("HostTrapBuf", "HostTrapBufUsed", "HostTrapBufRefused", "HostTrapBufAddrSet", "HostTrapBufLen",
                  "HostTrapWord", "HostTrapWordFlags", "HostTrapWordFirstMs", "HostTrapBufDump", "FwTrapHostWord",
                  "ReleaseBmeOff"):
            self.assertIn(f'L"{r}"', BUS)
        # no receipt carries the bus address itself
        self.assertNotIn('L"HostTrapBufAddr"', BUS)
        # release: bus master off before any DMA memory is freed, when the model says so
        rel = body(BUS, "BcmBusReleaseHardware(_In_ WDFDEVICE Device")
        self.assertLess(rel.index("bcm_release_needs_bme_off(&ctx->StopPlan"), rel.index("WdfObjectDelete(ctx->DataCb);"))
        self.assertLess(rel.index("bcm_release_needs_bme_off(&ctx->StopPlan"), rel.index("WdfObjectDelete(ctx->CommonBuffer);"))

    def test_fw_trap_review_w1_w2_0158(self):
        # 0.1.58.0 (review-wifi-fwtrap-0157 W1): no persisted budget -> never restart: a key that
        # cannot be opened plans GIVE_UP, a failed budget write (or flush) turns RESTART into
        # GIVE_UP; the reason is a receipt.  W2: an all-ones word in the trap record runs the gone
        # check and a gone device keeps no record.
        rec = body(BUS, "ULONG BcmBusFwTrapRecover(")
        self.assertIn("budgetFail = 1;", rec)
        self.assertIn("budgetFail = 2;", rec)
        self.assertLess(rec.index("wrote = NT_SUCCESS(ZwFlushKey("), rec.index("action = bcm_fwrecover_commit(action, wrote ? 1u : 0u);"))
        self.assertLess(rec.index("action = bcm_fwrecover_commit(action, wrote ? 1u : 0u);"),
                        rec.index("WdfDeviceSetFailed(Device, WdfDeviceFailedAttemptRestart);"))
        self.assertIn('L"FwTrapBudgetFail"', rec)
        self.assertIn("return NT_SUCCESS(WdfRegistryAssignULong(Key, &n, Value));", BUS)
        dead = body(BUS, "static VOID BcmFwDeadEnter(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        self.assertLess(dead.index("if (ones && BcmCheckGone(Ctx, 4)) {"), dead.index("Ctx->FwTrapRecValid = 1;"))
        self.assertIn('L"FwTrapRecordGone"', dead)

    def test_scan_self_trigger_0159(self):
        # 0.1.59.0: bench trigger for unattended sessions (Windows 11 24H2 gates WlanScan behind
        # the user's location consent; WlanConnect is not gated).  Device key ScanSelfNow 1 is
        # consumed by the live tick (cleared, then queued) and runs the same WLAN_WORK_SCAN body
        # with no WDI side: no BSS hook, no BSS flush, no SCAN_COMPLETE, transaction 0.
        tick = body(MP, "VOID WlanEvtLiveTimer(")
        self.assertIn('if (WlanReadVar(device, L"ScanSelfNow", 1) == 1) {', tick)
        self.assertLess(tick.index('BcmWriteReceipt(device, L"ScanSelfNow", 0);'), tick.index("WlanQueueWork(device, WLAN_WORK_SCAN, WLAN_SCAN_SELF | 1u, NULL);"))
        sw = MP[MP.index("case WLAN_WORK_SCAN: {"):MP.index("case WLAN_WORK_FLOW: {")]
        self.assertIn("BOOLEAN self = (work->Arg & WLAN_SCAN_SELF) != 0;", sw)
        self.assertIn("BOOLEAN probe = (work->Arg & 1u) && mode != 3 ? TRUE : FALSE;", sw)
        self.assertIn("bus->ScanHook = self ? NULL : WlanScanHook;", sw)
        self.assertIn("(LONG)(self ? 0u : work->Hdr.TransactionId)", sw)
        self.assertIn("if (!self)\n                    WlanFlushBss(device, TRUE);", sw)
        self.assertLess(sw.index("if (!self)\n                WlanIndicateHeader(device, WDI_INDICATION_SCAN_COMPLETE"), len(sw))
        self.assertIn('L"WlanSelfScans"', MP)

    def test_scb_authorize_and_sta_info_0160(self):
        # 0.1.60.0 / 0.1.63.0: brcmfmac (cfg80211.c brcmf_cfg80211_change_station) sends ioctl
        # 121 with the peer address when the host supplicant authorizes the port and 122 when it
        # is cleared.  WDI gives no port-authorized signal: both keys are the trigger.
        self.assertIn("return BcmIoctl(Ctx, Authorize ? BCM_C_SET_SCB_AUTHORIZE : BCM_C_SET_SCB_DEAUTHORIZE, mac, 6, NULL, 0, Fw, &rl);", BUS)
        self.assertIn('bcm_iovar_build(io, sizeof(io), "sta_info", param, sizeof(param));', BUS)
        self.assertIn("WlanStaInfoRead(device, 2);", MP)
        for r in ("WlanVarScbAuthorize", "ScbAuthSent", "ScbAuthStatus", "ScbAuthFw", "ScbDeauthSent", "StaInfoAssoc",
                  "StaInfoKeys", "StaInfoScan", "StaInfoScanN", "StaInfoRaw"):
            self.assertIn(f'L"{r}"', MP)

    def test_scb_production_0163(self):
        # 0.1.63.0 (EXP2700 X0 AUTHO never set; EXP2701 C5 authorize -> CLEAN): on by default
        # (device key ScbAuthorize 0 = off); open association authorized at the association,
        # secured once both keys are in (machine bcm_scb_event, host-tested exhaustively); a
        # rekey does nothing; deauthorize at disassociation after an accepted authorize; an
        # authorize counts only when sta_info does not deny AUTHO; two failures -> fallback =
        # the scan-end flowring re-create.
        conn = MP[MP.index("InterlockedExchange(&w->ConnState, WLAN_CONN_ASSOCIATED);\n            WlanSetLink(w->Adapter, TRUE, w);"):]
        conn = conn[:conn.index("break;")]
        self.assertIn('w->VarScbAuthorize = WlanReadVarOr(Device, L"ScbAuthorize", 1, 1);', conn)
        self.assertIn("bcm_scb_event(&w->Scb, bcm_scb_assoc_event(c->ConnClass))", conn)
        keys = body(MP, "static VOID WlanDoKeys(_In_ WDFDEVICE Device, _In_ PWLAN_WORK Work)\n{")
        self.assertLess(keys.index("BcmBusSetKey(bus, kb, &fw)"), keys.index("BCM_SCBE_KEY_PTK : BCM_SCBE_KEY_GTK"))
        self.assertLess(keys.index("BCM_SCBE_KEY_PTK : BCM_SCBE_KEY_GTK"), keys.index("WlanCompleteM3(Work->Request, st);"))
        drop = body(MP, "static VOID WlanDropPeer(_In_ WDFDEVICE Device)\n{")
        self.assertLess(drop.index("bcm_scb_event(&w->Scb, BCM_SCBE_DISASSOC)"), drop.index("BcmBusDeleteFlows(bus);"))
        run = body(MP, "static VOID WlanScbRun(_In_ WDFDEVICE Device, _In_ ULONG Actions)\n{")
        self.assertIn("!(f & BCM_STA_AUTHO)", run)
        self.assertIn("bcm_scb_event(&w->Scb, ok ? BCM_SCBE_AUTH_OK : BCM_SCBE_AUTH_FAIL)", run)
        self.assertIn("w->ScbFallback = 1;", run)
        self.assertIn("(w->VarRecreateAtScanEnd == 1 || w->ScbFallback) &&", MP)
        for r in ("ScbAuthorized", "ScbAuthTries", "ScbFallback"):
            self.assertIn(f'L"{r}"', MP)

    def test_host_trap_word_is_mailbox_data_0161(self):
        # 0.1.61.0 (EXP2697: 0x30000009 at the trap, decoded flags read 0): the word is the D2H
        # mailbox-data value; the third detector source is its FWHALT bit 28, as the dext's
        # handleMBData -> handleFWTrap; bit 31 is the dext's trap-before-FLR acknowledgement only.
        self.assertIn("#define BCM_HOSTTRAP_FWHALT 0x10000000u", (W / "common/bcm_msgbuf.h").read_text())
        self.assertIn("if (use && (hostword & BCM_HOSTTRAP_FWHALT))", (W / "common/bcm_msgbuf.c").read_text())

    def test_flowring_768_slot_0162(self):
        # 0.1.62.0: macOS shikoku PlatformConfig wlan.tx.ring.size 768 -> setTxRingSize ->
        # flowring create max_items; the key accepts 768 and every flowring slot has room for it
        self.assertIn("#define BCM_DATA_FLOW_LEN  (BCM_FLOWRING_CAP_ITEM * BCM_FLOWRING_ITEMSIZE)", BUS)
        self.assertIn("Ctx->FlowMaxItems ? Ctx->FlowMaxItems : BCM_FLOWRING_MAX_ITEM", BUS)   # default 512

    def test_scb_review_0164(self):
        # 0.1.64.0 (cross-review of 0.1.63.0): S1 - the firmware roam engine is refused while
        # authorization is on (RoamEngine and the roam part of AllAsBrcmfmac); watch item - AUTHO
        # re-checked after every key install and every associated scan, repaired once
        # (bcm_scb_event AUTHO_LOST); the connection class decides open vs secured, and the
        # place to add a new AKM is marked with the refuse-at-connect rule.
        keys = body(MP, "static VOID WlanBrcmfmacKeys(_In_ WDFDEVICE Device, _In_ PWLAN_CONTEXT w, _In_ PBCM_BUS bus)\n{")
        self.assertLess(keys.index('bcm_roam_engine_allowed(WlanReadVarOr(Device, L"ScbAuthorize", 1, 1), v)'),
                        keys.index('WlanKvKey(bus, w->RoamRefused ? 0u : v, &w->WrRoam, roam, 2, "roam_off", w->KRoam);'))
        sta = body(MP, "static VOID WlanStaInfoRead(_In_ WDFDEVICE Device, _In_ ULONG Point)\n{")
        self.assertIn("if (Point >= 1)\n        WlanScbCheck(Device, ok, f);", sta)   # 0.1.65.0: helper
        chk = body(MP, "static VOID WlanScbCheck(_In_ WDFDEVICE Device, _In_ BOOLEAN Ok, _In_ ULONG Flags)\n{")
        self.assertIn("bcm_scb_autho(&w->Scb,", chk)                          # 0.1.66.0: debounced
        dk = body(MP, "static VOID WlanDoKeys(_In_ WDFDEVICE Device, _In_ PWLAN_WORK Work)\n{")
        self.assertIn("if (w->ScbKeyP && w->ScbKeyG)\n            WlanStaInfoRead(Device, 1);", dk)
        self.assertIn("ADD A NEW AKM / CIPHER ONLY IN bcm_conn_class", MP)
        self.assertIn("an unknown AKM is refused here at the connect, never authorized", MP)
        self.assertIn("c->ConnClass = bcm_conn_class(psk, open, uc, ucNone, mc, mcNone);", MP)
        self.assertIn("ADD A NEW AKM OR CIPHER ONLY HERE", (W / "common/bcm_join.h").read_text())
        for r in ("ScbRepairs", "ScbAuthoLost", "ScbChecks", "WlanRoamRefused"):
            self.assertIn(f'L"{r}"', MP)

    def test_linkq_merge_0165(self):
        # 0.1.65.0 (WIFI-DONE-PLAN, merge step 1): 0.1.34.0 link quality on the authorization
        # line; the 2-s sample carries the AUTHO watch; DropLinkNow = an AP-side loss Windows must
        # recover from by itself; the connect list reported as counts only.
        self.assertIn("WLAN_WORK_LINKQ = 12,", MP)
        self.assertIn("WLAN_WORK_DROPLINK = 13,", MP)                        # 0.1.67.0: O2 = 14 follows
        sample = body(MP, "static VOID WlanLinkSample(_In_ WDFDEVICE Device)\n{")
        self.assertIn("WlanScbCheck(Device, TRUE, fl);", sample)
        chk = body(MP, "static VOID WlanScbCheck(_In_ WDFDEVICE Device, _In_ BOOLEAN Ok, _In_ ULONG Flags)\n{")
        self.assertIn("if (!w->Scb.authorized)", chk)
        self.assertIn("WlanScbRun(Device, a);", chk)                          # 0.1.66.0: debounced
        sta = body(MP, "static VOID WlanStaInfoRead(_In_ WDFDEVICE Device, _In_ ULONG Point)\n{")
        self.assertIn("WlanScbCheck(Device, ok, f);", sta)
        drop = MP[MP.index("case WLAN_WORK_DROPLINK:"):MP.index("case WLAN_WORK_LINKDOWN:")]
        self.assertLess(drop.index("BcmBusDisconnect(bus, w->Bssid, 3u, &dfw)"), drop.index("WlanDropPeer(device);"))
        self.assertLess(drop.index("WlanDropPeer(device);"),
                        drop.index("WlanIndicateDisassociation(device, w->ConnPort, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);"))
        self.assertIn('BcmWriteReceipt(device, L"DropLinkNow", 0);', MP)
        self.assertIn("w->ConnBssDistinct = bcm_bss_distinct(macs, c->NBss);", MP)
        for r in ("DropLinkRuns", "ConnBssOffered", "ConnBssDistinct", "ConnBss2G", "ConnBss5G"):
            self.assertIn(f'L"{r}"', MP)

    def test_review_fixes_0166(self):
        # 0.1.66.0 (cross-review of 0.1.65.0): W2 DropLinkNow takes the TASK_DISCONNECT order so
        # the firmware's link-down event is consumed (DISCONNECTING + wait); W3 the AUTHO watch
        # goes through the debounce (bcm_scb_autho, host-tested); W1 no zero speed (common);
        # every DISASSOCIATION on the connect port, as LINK_STATE_CHANGE (Learn: Port object).
        drop = MP[MP.index("case WLAN_WORK_DROPLINK:"):MP.index("case WLAN_WORK_LINKDOWN:")]
        disc = MP[MP.index("case WLAN_WORK_DISCONNECT:"):MP.index("case WLAN_WORK_CHANSPEC:")]
        order = ["KeClearEvent(&w->LinkEvent);", "InterlockedExchange(&w->ConnState, WLAN_CONN_DISCONNECTING);",
                 "InterlockedExchange(&w->Associated, 0);", "(VOID)WlanWaitLink(w, WLAN_DISCONNECT_TIMEOUT_MS);",
                 "WlanDropPeer(device);"]
        for part in (drop, disc):
            idx = [part.index(x) for x in order]
            self.assertEqual(idx, sorted(idx))
        chk = body(MP, "static VOID WlanScbCheck(_In_ WDFDEVICE Device, _In_ BOOLEAN Ok, _In_ ULONG Flags)\n{")
        self.assertIn("a = bcm_scb_autho(&w->Scb, Ok ? 1u : 0u, (Flags & BCM_STA_AUTHO) ? 1u : 0u);", chk)
        self.assertNotIn("BCM_SCBE_AUTHO_LOST", chk)
        self.assertNotRegex(MP, r"WlanIndicateDisassociation\((device|Device), 0,")
        self.assertIn("if (!(tx_kbps ? tx_kbps : l->tx) || !(rx_kbps ? rx_kbps : l->rx))",
                      (W / "common/bcm_join.c").read_text())
        self.assertIn('L"ScbAuthoClear"', MP)

    def test_o2_default_and_r1_0167(self):
        # 0.1.67.1 (WIFI-DONE-PLAN merge step 2): the O2 guard from 0.1.38.0, merged but OFF by
        # default (architect: no evidence for it yet; bring it back with data); R1: an
        # unknown link speed in one direction takes the other one's (common, host-tested)
        self.assertIn("WLAN_WORK_O2 = 14 };", MP)
        self.assertNotIn("GuardAssocScan", MP)          # 0.1.36.0 stays out (WIFI-DONE-PLAN 2)
        self.assertNotIn("ResetDiag", MP)               # 0.1.35.0 comes as its own step
        j = (W / "common/bcm_join.c").read_text()
        self.assertIn("rx_kbps = tx_kbps ? tx_kbps : l->tx;", j)
        self.assertIn("tx_kbps = rx_kbps ? rx_kbps : l->rx;", j)

    def test_recovery_contract_0168(self):
        # 0.1.68.0 (WIFI-RESET-CONTRACT, architect 2026-11-18): one owner - ioctl time-outs join
        # the trap's FwHealth -> FwDead -> planner path; the final-stop reset is chosen by
        # Parameters RecoverStopReset for both paths (0 / absent = the validated watchdog,
        # 1 = FLR of function 0 through the reset interface, 2 = none), recorded before it;
        # the reset interface is queried read-only (R0) and released; injection is bench-only.
        self.assertIn("WdfFdoQueryForInterface(Device, &GUID_DEVICE_RESET_INTERFACE_STANDARD", BUS)
        for r in ("ResetIfaceFound", "ResetTypesSupported", "RecoverStopReset", "StopResetPath", "StopResetUsed",
                  "FlrStatus", "IoctlTimeouts", "InjectedTimeouts"):
            self.assertIn(f'L"{r}"', BUS)
        q = body(BUS, "VOID BcmBusQuiesceChip(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        self.assertIn('BcmParamDword(WdfDeviceGetDriver(Device), L"RecoverStopReset", 2)', q)
        self.assertLess(q.index('L"StopResetUsed"'), q.index("bcm_bp_watchdog_fire(&bp, Ctx->Cores);"))
        self.assertLess(q.index("bcm_bp_cr4_set_passive(&bp, Ctx->Cores);"),
                        q.index("Ctx->ResetIf.DeviceReset(Ctx->ResetIf.Context, FunctionLevelDeviceReset, 0, NULL);"))
        self.assertLess(q.index("Ctx->ResetIf.DeviceReset("), q.index("BcmBusMasterOff(Ctx);                          /* 0.1.48.0: after the reset"))
        self.assertIn("BCM_STOPRST_WATCHDOG", q)
        dead = body(BUS, "static VOID BcmFwDeadEnter(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        self.assertIn("BCM_RCV_E_FAULT_IOCTL", dead)
        self.assertIn("bcm_fwhealth_fault(&Ctx->FwHealth, Ctx->IoctlFaultSource, BcmTraceMs(Ctx))", BUS)
        # 0.1.68.1 (review F2): report-only by default - the fault needs IoctlTimeoutFault 1
        gate = BUS[BUS.index("InterlockedIncrement(&Ctx->IoctlFaultDue);"):]
        gate = gate[:gate.index("BcmFwDeadEnter(Device, Ctx);") + 30]
        self.assertLess(gate.index('BcmParamDword(WdfDeviceGetDriver(Device), L"IoctlTimeoutFault", 1) == 1'),
                        gate.index("bcm_fwhealth_fault("))
        self.assertIn('L"IoctlFaultDue"', BUS)
        self.assertIn("ctx->ResetIf.InterfaceDereference(ctx->ResetIf.Context);", BUS)
        self.assertIn('WlanReadVar(device, L"FaultInjectIoctlTimeout", 10)', MP)

    def test_txstatus_bursts_and_link_class_0169(self):
        # 0.1.69.0 (EXP2707 soak observations): the association's link class (band, width, DFS,
        # no channel number) and TX statuses per association with the first / last burst
        # second (when, how many, the codes, scan running), so the next soak names the codes
        tick = body(BUS, "BOOLEAN BcmBusLiveTick(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        self.assertIn("BcmTxBurstTick(Device, Ctx);", tick)
        bt = body(BUS, "static VOID BcmTxBurstTick(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        self.assertIn("bcm_txburst_tick(&Ctx->TxBurst,", bt)
        for r in ("TxNzAssoc", "TxHistAssoc", "TxBursts", "TxBurstFirst", "TxBurstLast"):
            self.assertIn(f'L"{r}"', bt)
        self.assertIn('L"AssocChanClass"', MP)
        # 0.1.69.1: the steady non-zero count split by "a scan was running"
        self.assertIn("InterlockedIncrement(&Ctx->TxNzInScan);", BUS)
        self.assertIn('L"TxNzInScanAssoc"', BUS)
        # review N1: deltas clamped at 0 and no stale association mark across a start
        bt = body(BUS, "static VOID BcmTxBurstTick(_In_ WDFDEVICE Device, _In_ PBCM_BUS Ctx)\n{")
        self.assertIn("bcm_delta_u32((uint32_t)nz, (uint32_t)Ctx->TxNzPrevTick)", bt)
        self.assertIn("d[k] = bcm_delta_u32(now[k], Ctx->TxHistAssocBase[k]);", bt)
        self.assertNotRegex(bt, r"\(ULONG\)\(nz - ")
        self.assertIn("InterlockedExchange(&ctx->AssocMarked, 0);", BUS)
        self.assertIn("bcm_chanspec_pack(band, width, dfs)", MP)
        drop = body(MP, "static VOID WlanDropPeer(_In_ WDFDEVICE Device)\n{")
        self.assertIn("BcmBusAssocClear(bus);", drop)
        self.assertNotRegex(MP[MP.index('L"AssocChanClass"') - 400:MP.index('L"AssocChanClass"') + 80], r"ChanspecLast")

    def test_linkq_buffer_rate_fallback_and_stop_record(self):
        # EXP2728 L1-d: the 2-s sample asked sta_info with 256 bytes while this firmware's
        # structure is 280 (ver 4, len 0x118); the read now uses 512, records the reply length
        # and ver/len, and takes the tx rate from GET_RATE (ioctl 12, 500 kbit/s units, the
        # brcmfmac fallback) when sta_info gives none.  The stop record carried across the
        # receipt clear now includes the 0.1.68.0 stop-reset receipts.
        sample = body(MP, "static VOID WlanLinkSample(_In_ WDFDEVICE Device)\n{")
        self.assertIn("UCHAR out[WLAN_STA_INFO_BUF];", sample)
        self.assertIn("#define WLAN_STA_INFO_BUF 512u", MP)
        self.assertNotIn("UCHAR out[256];", sample)
        self.assertIn('L"WlanLinkQStaLen"', MP)
        self.assertIn("BcmBusIntIoctl(bus, BCM_C_GET_RATE, FALSE, &rate, &rfw)", sample)
        # review R-a (0.1.70.0): no rate from either source -> the source receipt reads 0, not stale
        rate = sample[sample.index("if (!si.tx_kbps) {"):sample.index("q = bcm_rssi_to_quality(rssi);")]
        self.assertIn("InterlockedExchange(&w->LinkQRateSrc, 0);", rate)
        self.assertIn("#define BCM_C_GET_RATE              12u", BUS_H)
        for n in ("StopResetPath", "StopResetUsed", "FlrStatus"):
            self.assertIn(f'L"{n}"', BUS[BUS.index("static const PCWSTR BcmStopRecord["):BUS.index("static VOID BcmClearReceipts(")])
            self.assertIn(f'L"Prev{n}"', BUS)

    def test_platform_mac_from_acpi_d17(self):
        # D17 (package after 0.1.70.0): the MAC from ACPI _DSD (Mu MUCPCWIFI002), the Parameters
        # value only as the bench override, else the download refuses; the bytes appear in no
        # receipt, log or print; an old Mu without Device (WLAN) fails the evaluation cleanly
        fn = body(BUS, "static int BcmAcpiDsdMac(_In_ WDFDEVICE Device, _Out_writes_bytes_(6) UCHAR *Mac, _Out_ NTSTATUS *St)\n{")
        self.assertIn("IOCTL_ACPI_EVAL_METHOD", fn)
        self.assertIn("ACPI_EVAL_INPUT_BUFFER_SIGNATURE", fn)
        self.assertIn("WDF_REQUEST_SEND_OPTION_TIMEOUT", fn)
        self.assertIn(": BCM_ACPI_MAC_EVAL_FAILED;", fn)              # any IOCTL failure = absent
        self.assertIn("RtlSecureZeroMemory(out, BCM_ACPI_OUT_LEN);", fn)
        dl = BUS[BUS.rindex("static DOWNLOAD_STATUS BcmDownload("):]            # the definition
        dl = dl[:dl.index("WdfStringGetUnicodeString(fwPath, &us);")]
        self.assertLess(dl.index("BcmAcpiDsdMac(Device, Ctx->Mac, &as)"), dl.index("BcmParamMac(WdfDeviceGetDriver(Device), pm)"))
        self.assertIn("src = bcm_mac_source(arc, pv ? 1 : 0);", dl)
        self.assertIn("st = DlNoMac;", dl)
        self.assertIn("RtlSecureZeroMemory(pm, sizeof(pm));", dl)
        for r in ("MacPresent", "MacSource", "MacAcpiResult", "MacAcpiStatus"):
            self.assertIn(f'L"{r}"', dl)
        self.assertNotRegex(BUS, r"BcmWriteReceipt(Binary)?\(Device, L\"[A-Za-z]*\", *(Ctx->Mac|pm|mac)\b")
        self.assertNotRegex(BUS, r"DbgPrint[A-Za-z]*\([^;]*Ctx->Mac")

if __name__ == "__main__":
    unittest.main()
