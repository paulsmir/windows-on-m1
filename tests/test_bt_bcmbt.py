"""AppleBcmBt (BCM4378 Bluetooth over PCIe): host contracts, offline and synthetic only.

Catches: a wire-layout or ring-engine regression (C harness, ASan/UBSan); the INF, the
vcxproj and the driver disagreeing on the version (Code 31 rule) or on the chip list;
vendor firmware or per-machine data landing in the tree; the bench stager leaking the
BD address or calibration into its output, or accepting inconsistent ADT data.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BT = ROOT / "drivers/apple-bcm-bt"
sys.path.insert(0, str(ROOT / "tools/bt"))
import bt_param_stage as st  # noqa: E402
import bt_caps_decode as cd  # noqa: E402


def adt_node(props: dict[str, bytes], children: list[bytes]) -> bytes:
    out = struct.pack("<II", len(props), len(children))
    for k, v in props.items():
        out += k.encode().ljust(32, b"\0") + struct.pack("<I", len(v)) + v + b"\0" * ((-len(v)) % 4)
    return out + b"".join(children)


ADDR = bytes([0x02, 0x11, 0x22, 0x33, 0x44, 0x55])   # synthetic, locally administered
CAL = bytes((i * 37 + 11) & 0xFF for i in range(4688))
CALBF = bytes((i * 53 + 7) & 0xFF for i in range(4688))


def synthetic_adt(addr=ADDR, local=ADDR, board=b"shikoku\0") -> bytes:
    bt_props = {"name": b"bluetooth\0", "bluetooth-taurus-calibration": CAL,
                "bluetooth-taurus-calibration-bf": CALBF}
    if local is not None:
        bt_props["local-mac-address"] = local
    bt = adt_node(bt_props, [])
    wlan = adt_node({"name": b"wlan\0", "module-instance": board}, [])
    armio = adt_node({"name": b"arm-io\0"}, [bt, wlan])
    chosen = adt_node({"name": b"chosen\0", "mac-address-bluetooth0": addr}, [])
    return adt_node({"name": b"device-tree\0"}, [chosen, armio])


class HostC(unittest.TestCase):
    def test_c_harness(self):
        r = subprocess.run(["sh", str(BT / "common/tests/run.sh")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("bcmbt: all tests passed", r.stdout)


class Package(unittest.TestCase):
    def test_version_agrees(self):
        inf = (BT / "windows/AppleBcmBt.inf").read_text()
        proj = (BT / "windows/AppleBcmBt.vcxproj").read_text()
        src = (BT / "windows/AppleBcmBt.c").read_text()
        ver = re.search(r"DriverVer=[\d/]+,([\d.]+)", inf).group(1)
        self.assertIn(f"<TimeStamp>{ver}</TimeStamp>", proj)
        self.assertIn(f'BT_VERSION_STR L"{ver}"', src)
        self.assertNotIn("VERSIONINFO", src)

    def test_receipt_generations(self):
        """0.0.16.0 receipt hygiene: ReceiptGen is the first receipt of a start; every group
        ends with its stamp; LeMeta is written for every subevent (no non-zero-only values);
        every common source is in the project; every formatted receipt name fits its 24-WCHAR buffer."""
        src = (BT / "windows/AppleBcmBt.c").read_text()
        proj = (BT / "windows/AppleBcmBt.vcxproj").read_text()

        def body(fn):
            i = src.index(f"static VOID {fn}(") if f"static VOID {fn}(" in src else src.index(f"static NTSTATUS {fn}(")
            j = src.index("\n}\n", i)
            return src[i:j]
        prep = body("BtPrepare")
        self.assertLess(prep.index('L"ReceiptGen"'), prep.index("BtReceipt(Device, L\"BtFailStep\""))
        for fn, stamp in (("BtWriteCmdLog", "LogGen"), ("BtWriteCounters", "CountersGen")):
            b = body(fn)
            self.assertTrue(b.rstrip().endswith(f'BtReceipt({"Ctx->Device" if fn == "BtWriteCmdLog" else "Device"}, L"{stamp}", '
                                                f'{"Ctx" if fn == "BtWriteCmdLog" else "ctx"}->ReceiptGen);   /* '
                                                + ("written last */" if fn == "BtWriteCmdLog" else "0.0.16.0: written last */")),
                            fn)
        self.assertIn('L"FailGen"', body("BtFail"))
        self.assertIn('L"SetupGen"', body("BtStage5"))
        self.assertNotIn("!snap.le_meta[i]", src)
        for c in sorted((BT / "common").glob("*.c")):
            self.assertIn(f"..\\common\\{c.name}", proj)
        for name in re.findall(r'RtlStringCchPrintfW\(name, 24, L"([A-Za-z0-9%]+)"', src):   # formatted names only
            self.assertLess(len(name.replace("%02u", "00").replace("%u", "0").replace("%hs", "")), 24, name)
        les = (BT / "common/bcmbt_lescan.c").read_text()
        for n in re.findall(r'"([A-Za-z0-9]+)"', les[les.index("names[BCMBT_LES_WORDS]"):]):
            self.assertLess(len("Les" + n), 24, n)

    def test_inf_ids_match_chip_table(self):
        inf = (BT / "windows/AppleBcmBt.inf").read_text()
        table = (BT / "common/bcmbt_hci.c").read_text()
        inf_ids = set(re.findall(r"PCI\\VEN_14E4&DEV_([0-9A-F]{4})&CC_0280", inf))
        table_ids = {m.upper() for m in re.findall(r"\{ 0x(5f[0-9a-f]{2}), 0x43", table)}
        # the 4377 is a T2-era Intel Mac chip: in the table for completeness, not packaged
        self.assertEqual(inf_ids, table_ids - {"5FA0"})

    def test_radio_off_by_default(self):
        inf = (BT / "windows/AppleBcmBt.inf").read_text()
        self.assertRegex(inf, r"HKR,Parameters,RadioPolicy,0x00010003,1\b")
        src = (BT / "windows/AppleBcmBt.c").read_text()
        self.assertIn("bcmbt_policy_check(&ctx->Policy", src)
        bare = st.stage_script({"board": b"shikoku"}, 6, (0x100000, 0x3FF00000))
        self.assertIn("Name RadioPolicy -PropertyType DWord -Value 1", bare)
        opened = st.stage_script({"board": b"shikoku"}, 6, (0x100000, 0x3FF00000), None, False, True)
        self.assertIn("Name RadioPolicy -PropertyType DWord -Value 0", opened)
        # tiers (0.0.8.0): discovery 2, pairing 3; exclusive with --allow-transmit
        for tier, v in (("discovery", 2), ("pairing", 3), ("host", 4)):
            t = st.stage_script({"board": b"shikoku"}, 6, (0x100000, 0x3FF00000), None, False, False, False, tier)
            self.assertIn(f"Name RadioPolicy -PropertyType DWord -Value {v}", t)
        with self.assertRaises(st.StageError):
            st.stage_script({"board": b"shikoku"}, 6, (0x100000, 0x3FF00000), None, False, True, False, "pairing")
        with self.assertRaises(st.StageError):
            st.stage_script({"board": b"shikoku"}, 6, (0x100000, 0x3FF00000), None, False, False, False, "open")
        self.assertIn("bcmbt_policy_mode_from_reg(rp)", src)
        # 0.0.9.0: BD address read-back is receipted as counts only, never the value
        self.assertIn('L"StackBdAddrSame", caps.bdaddr_same', src)
        self.assertNotRegex(src, r'BtReceiptBin\([^;]*(SetupBdAddr|bdaddr)')
        # 0.0.10.0 (cross-review): the command is copied once and the copy is checked and sent
        w = src[src.index("case IOCTL_BTHX_WRITE_HCI"):src.index("case IOCTL_BTHX_READ_HCI")]
        self.assertLess(w.index("RtlCopyMemory(cmdCopy, pkt, len)"), w.index("bcmbt_policy_check("))
        self.assertIn("pkt = cmdCopy;", w)
        self.assertLess(w.index("pkt = cmdCopy;"), w.index("BtSend("))
        # a refusal is logged only when it was queued for the stack
        self.assertRegex(w, r"if \(queued\) \{[^}]*bcmbt_cmdlog_refused")
        # the periodic receipt writer skips unchanged state; D0Exit forces
        self.assertIn("BtWriteCmdLog(ctx, FALSE)", src)
        self.assertIn("BtWriteCmdLog(ctx, TRUE)", src)
        # 0.0.11.0 (re-review 1a): a failed send of an admitted command gives the credit back
        self.assertRegex(w, r"TxFull\);\s*if \(type == BTHX_TYPE_COMMAND\) \{[^}]*bcmbt_policy_send_failed\(&ctx->Policy, epoch\)")
        self.assertIn("bcmbt_policy_power_reset(&ctx->Policy)", src)
        proj = (BT / "windows/AppleBcmBt.vcxproj").read_text()
        self.assertIn("bcmbt_conn.c", proj)
        # 0.0.12.0: ACL data is never passed to the policy (commands only) and is receipted
        # as packet counts; an oversize D2H ACL packet is counted and dropped
        self.assertLess(w.index("if (type == BTHX_TYPE_COMMAND) {"), w.index("bcmbt_policy_check("))
        self.assertEqual(w.count("bcmbt_policy_check("), 1)
        self.assertIn("BCMBT_XFER_ACL_H2D", w)
        self.assertIn("InterlockedIncrement(&Ctx->AclRxOversize)", src)
        # 0.0.15.0: full-length refusals need a buffer of BCMBT_POLICY_RESP_MAX; live receipts
        self.assertIn("UCHAR resp[BCMBT_POLICY_RESP_MAX]", w)
        self.assertIn('BtParamUlong(ctx->Device, L"ReceiptNow", &now)', src)
        self.assertIn("bcmbt_cmdlog_acl(&Ctx->CmdLog, 0, Data, Len)", src)
        self.assertNotRegex(src, r'BtReceiptBin\([^;]*(AclFifo|p->Data|Pkt\[)')
        # clear returns the guest to the radio-off defaults (0.0.7.0; bench did it by hand after B6a)
        self.assertIn("Name PassiveScanAllowed -PropertyType DWord -Value 0", st.CLEAR_SCRIPT)
        self.assertIn("Name RadioPolicy -PropertyType DWord -Value 1", st.CLEAR_SCRIPT)
        self.assertNotIn("-Value 0 -Force | Out-Null }", st.CLEAR_SCRIPT.split("RadioPolicy")[1])
        # the controller's Command Complete feeds the policy (scan type confirmed, not admitted)
        self.assertIn("bcmbt_policy_event(&Ctx->Policy, Data, Len)", src)

    def test_allow_list_matches_sdk(self):
        """Every allowed opcode carries the name Apple's IOBluetooth SDK header gives that
        (group, command); skipped when the SDK is not installed."""
        hdr = Path("/Library/Developer/CommandLineTools/SDKs/MacOSX15.5.sdk/System/Library/Frameworks/"
                   "IOBluetooth.framework/Versions/A/Headers/Bluetooth.h")
        if not hdr.exists():
            self.skipTest("IOBluetooth SDK header not present")
        text = hdr.read_text(errors="replace")
        start = text.index("kBluetoothHCIOpCodeNoOp")
        groups, names, group = {}, {}, None
        for line in text[start:start + 40000].splitlines():
            m = re.match(r"\s*kBluetoothHCICommandGroup(\w+)\s*=\s*(0x[0-9A-Fa-f]+)", line)
            if m:
                group = int(m.group(2), 16)
                if m.group(1) == "Max":
                    break
                continue
            m = re.match(r"\s*kBluetoothHCICommand(\w+)\s*=\s*(0x[0-9A-Fa-f]+)", line)
            if m and group is not None:
                names[(group << 10) | int(m.group(2), 16)] = m.group(1)
        src = (BT / "common/bcmbt_policy.c").read_text()
        entries = re.findall(r'\{ OP\(0x([0-9A-F]{2}), 0x([0-9A-F]{4})\), BCMBT_\w+, "(-?\w+)" \}', src)
        self.assertGreater(len(entries), 50)
        # entries absent from the SDK header, each with a documented source at the entry
        not_in_sdk = {0x100C: "ReadLocalSimplePairingOptions"}   # EXP2587 + architect classification
        for g, c, name in entries:
            op = (int(g, 16) << 10) | int(c, 16)
            if name.startswith("-"):
                self.assertNotIn(op, names, hex(op))
                self.assertEqual(not_in_sdk.get(op), name[1:], hex(op))
            else:
                self.assertEqual(names.get(op), name, hex(op))
        self.assertEqual({op for op in not_in_sdk},
                         {(int(g, 16) << 10) | int(c, 16) for g, c, n in entries if n.startswith("-")})

    def test_caps_decoder(self):
        """bt_caps_decode: SDK names for feature bits by the header's own byte comments, no
        command names without a map, link-key commands listed from a supplied map."""
        if not cd.SDK_HEADER.exists():
            self.skipTest("IOBluetooth SDK header not present")
        hdr = cd.SDK_HEADER.read_text(errors="replace")
        feat, le = cd.sdk_feature_bits(hdr)
        self.assertEqual(feat[(0, 0, 2)], ["kBluetoothFeatureEncryption"])
        self.assertEqual(feat[(0, 6, 3)], ["kBluetoothFeatureSecureSimplePairing"])
        self.assertEqual(feat[(1, 0, 0)], ["kBluetoothExtendedFeatureSimpleSecurePairingHostMode"])
        self.assertEqual(feat[(2, 0, 0)], ["kBluetoothExtendedFeatureSecureConnectionsControllerSupport"])
        self.assertEqual(le[0], ["kBluetoothLEFeatureLEEncryption"])
        reg = ("HKEY_LOCAL_MACHINE\\X\n    CapsLocalFeatures    REG_BINARY    0400000000000880\n"
               "    CapsLocalCommands    REG_BINARY    " + "00" * 6 + "40" + "00" * 57 + "\n"
               "    CapsUpdates    REG_DWORD    0x4\n")
        vals = cd.parse_reg(reg)
        self.assertEqual(set(vals), {"CapsLocalFeatures", "CapsLocalCommands"})
        out = "\n".join(cd.decode(vals, hdr, None))
        self.assertIn("yes p0 byte0 bit2 kBluetoothFeatureEncryption", out)
        self.assertIn("yes p0 byte6 bit3 kBluetoothFeatureSecureSimplePairing", out)
        self.assertIn("NOT DECODED", out)
        self.assertIn("set: 6.6", out)
        # a map (here synthetic, not spec positions) names the unsupported link-key commands
        cmap = {(6, 6): "Fake Stored Link Key A", (6, 7): "Fake Link Key B", (0, 0): "Fake Other"}
        out = "\n".join(cd.decode(vals, hdr, cmap))
        self.assertIn("Unsupported link-key commands: Fake Link Key B", out)
        self.assertNotIn("Fake Stored Link Key A,", out)
        with self.assertRaises(cd.DecodeError):
            cd.decode({}, hdr, None)

    def test_no_vendor_data_in_tree(self):
        for p in BT.rglob("*"):
            if p.is_file():
                self.assertNotIn(p.suffix.lower(), {".bin", ".ptb", ".trx", ".clmb", ".txcb", ".hcd"}, p)
                self.assertLess(p.stat().st_size, 256 * 1024, p)


class Stager(unittest.TestCase):
    def test_extract(self):
        import adt_raw
        d = st.extract(adt_raw.parse(synthetic_adt()))
        self.assertEqual((d["bdaddr"], d["cal"], d["cal_bf"], d["board"]), (ADDR, CAL, CALBF, b"shikoku"))
        d = st.extract(adt_raw.parse(synthetic_adt(local=None)))
        self.assertEqual(d["bdaddr"], ADDR)

    def test_extract_refuses(self):
        import adt_raw
        for kw in ({"local": bytes(6)}, {"addr": bytes(6), "local": None},
                   {"addr": b"\x01" + ADDR[1:], "local": None}, {"board": b"\0"}, {"board": b"shi koku\0"}):
            with self.assertRaises(st.StageError, msg=kw):
                st.extract(adt_raw.parse(synthetic_adt(**kw)))

    def test_stage_script(self):
        d = {"bdaddr": ADDR, "cal": CAL, "cal_bf": CALBF, "board": b"shikoku"}
        s = st.stage_script(d, 3, (0x100000, 0x3FF00000))
        self.assertIn("Name Stage -PropertyType DWord -Value 3", s)
        self.assertIn("DmaWindowLength -PropertyType DWord -Value 1072693248", s)
        self.assertIn(r"\??\C:\ProgramData\AppleBcm\firmware\bluetooth\BCM4378B1_22.5.539.3932", s)
        # the guest echo carries lengths only
        echo = [l for l in s.splitlines() if l.startswith("'")]
        self.assertTrue(all("0x" not in l for l in echo))
        with self.assertRaises(st.StageError):
            st.stage_script(d, 7, (0, 1))
        bare = st.stage_script({"board": b"shikoku"}, 4, (0x100000, 0x3FF00000))
        self.assertNotIn("BdAddr -PropertyType", bare)
        self.assertNotIn("CalBlob -PropertyType", bare)
        self.assertIn("Name Board -PropertyType String -Value 'shikoku'", bare)
        # posted window: removed unless explicitly given (EXP2579 fail-closed gate)
        self.assertIn("Remove-ItemProperty -Path $k -Name $n", bare)
        self.assertNotIn("PostedBarWindowBase -PropertyType", bare)
        win = st.stage_script({"board": b"shikoku"}, 3, (0x100000, 0x3FF00000), st.posted_window("0xC0000000:0x1000000"))
        self.assertIn("PostedBarWindowBase -PropertyType DWord -Value 3221225472", win)
        self.assertIn("PostedBarWindowLength -PropertyType DWord -Value 16777216", win)
        self.assertIsNone(st.posted_window(""))
        # one-shot arm: explicit only, never for read-only stages
        self.assertIn("Name Arm -PropertyType DWord -Value 0", bare)
        armed = st.stage_script({"board": b"shikoku"}, 3, (0x100000, 0x3FF00000), None, True)
        self.assertIn("Name Arm -PropertyType DWord -Value 1", armed)
        with self.assertRaises(st.StageError):
            st.stage_script({"board": b"shikoku"}, 2, (0x100000, 0x3FF00000), None, True)
        for bad in ("0xC0000000", "0xFFFF0000:0x20000", "x:y"):
            with self.assertRaises(st.StageError):
                st.posted_window(bad)

    def test_persistent_staging(self):
        """0.0.17.0 review R1/point 4: persistence is a separate verb bound to a proven version;
        it never removes BdAddr/CalBlob/CalBfBlob; experiment staging and clear return to
        one-shot mode."""
        d = {"bdaddr": ADDR, "cal": CAL, "cal_bf": CALBF, "board": b"shikoku"}
        p = st.persist_script("0.0.17.0")
        self.assertIn("Name StartMode -PropertyType DWord -Value 1", p)
        self.assertIn("Name PersistentForVersion -PropertyType String -Value '0.0.17.0'", p)
        self.assertNotIn("Remove-ItemProperty", p)
        for n in ("BdAddr", "CalBlob", "CalBfBlob"):
            self.assertNotIn(f"-Name {n} ", p)
        # refuses unless the guest already holds a stage-6 setup with address and calibration
        self.assertIn("BT_PERSIST_REFUSED", p)
        self.assertIn("exit 3", p)
        echo = [l for l in p.splitlines() if l.startswith("'")]
        self.assertTrue(all("0x" not in l for l in echo))
        self.assertIn("SkipNextStart -PropertyType DWord -Value 1", st.persist_script("0.0.17.0", skip_next=True))
        self.assertIn("ResetFailures -PropertyType DWord -Value 1", st.persist_script("0.0.17.0", reset_failures=True))
        off = st.persist_script(None)
        self.assertIn("Name StartMode -PropertyType DWord -Value 0", off)
        # cross-review B4 fallback: one flag, only with a persistent version
        self.assertIn("ClearAtShutdown -PropertyType DWord -Value 1", st.persist_script("0.0.18.0", clear_at_shutdown=1))
        self.assertIn("ClearAtShutdown -PropertyType DWord -Value 0", st.persist_script("0.0.18.0", clear_at_shutdown=0))
        # P1 (EXP2710-2714): the D0Exit write at system shutdown is lost (EXP2712), the
        # shutdown-notification write is kept (EXP2714) -> ClearAtShutdown 1 is the default,
        # explicit 0 still possible; the echo says which and why
        dflt = st.persist_script("0.0.19.0")
        self.assertIn("ClearAtShutdown -PropertyType DWord -Value 1", dflt)
        self.assertIn("clearatshutdown_source=default", dflt)
        self.assertIn("EXP2712", dflt)
        self.assertIn("clearatshutdown_source=explicit", st.persist_script("0.0.19.0", clear_at_shutdown=0))
        self.assertNotIn("ClearAtShutdown -PropertyType", st.persist_script(None))
        with self.assertRaises(st.StageError):
            st.persist_script(None, clear_at_shutdown=1)
        with self.assertRaises(st.StageError):
            st.persist_script("0.0.18.0", clear_at_shutdown=2)
        # cross-review B5: both forms disarm a stale one-shot Arm
        for q in (p, off):
            self.assertIn("Name Arm -PropertyType DWord -Value 0", q)
        self.assertNotIn("PersistentForVersion -PropertyType", off)
        for bad in ("0.0.17", "0.0.17.0; rm", "", "1.2.3.4.5"):
            with self.assertRaises(st.StageError):
                st.persist_script(bad)
        # experiment staging and clear are one-shot
        self.assertIn("Name StartMode -PropertyType DWord -Value 0", st.stage_script(d, 6, (0x100000, 0x3FF00000)))
        self.assertIn("StartMode -PropertyType DWord -Value 0", st.CLEAR_SCRIPT)
        self.assertIn("'PersistentForVersion'", st.CLEAR_SCRIPT)

    def test_start_decision_order(self):
        """Persistent start glue (0.0.17.0 review point 1, cross-review B1-B4): the decision
        (StartLive with it, flushed and read back) precedes every BAR write and the firmware
        load in stage 3; nothing is written at the child any more; only a D0Exit that ends the
        boot (D3Final or a system shutdown action) is the orderly exit; the shutdown
        notification is registered only for persistent starts, unregistered at release, and
        with ClearAtShutdown stops the chip before ending the live period."""
        src = (BT / "windows/AppleBcmBt.c").read_text()
        self.assertNotIn("BtConsumeArm", src)
        self.assertNotIn("BtStartEvent", src)
        def body(sig):
            i = src.index(sig)
            return src[i:src.index("\n}\n", i)]
        b3 = body("static NTSTATUS BtStage3(")
        d = b3.index("BtStartDecide(")
        for w in ("BtWr(", "BtApply(", "BtApplyTraced(", "BtKick(", "BtLoadVerified("):
            if w in b3:
                self.assertLess(d, b3.index(w), w)
        dec = body("static ULONG BtStartDecide(")
        self.assertLess(dec.index("BtStatePut(key, &o.st)"), dec.index("ZwFlushKey"))
        self.assertLess(dec.index("ZwFlushKey"), dec.index("BtStateCheck(key"))
        self.assertIn("if (o.start && ok)", dec)
        self.assertIn("in.same_boot = Ctx->StartBoot.started", dec)
        # cross-review B6: every start-state read reports "unknown", only absence reads as 0
        ku = body("static ULONG BtKeyU(")
        self.assertIn("st != STATUS_OBJECT_NAME_NOT_FOUND && Unknown", ku)
        for n in ("Arm", "SkipNextStart", "ResetFailures", "StartLive", "BadBoots", "LiveSeq", "ShutdownSeq", "ExitClearSeq"):
            self.assertIn(f'BtKeyU(key, L"{n}", &unk)', dec)
        self.assertIn("in.unreadable = (uint8_t)(unk != FALSE)", dec)
        self.assertIn("case BCMBT_SD_UNREADABLE:", b3)
        self.assertLess(dec.index("if (Ctx->Persistent)"), dec.index("IoRegisterShutdownNotification"))
        put = body("static BOOLEAN BtStatePut(")
        for n in ("StartLive", "BadBoots", "LiveSeq", "ShutdownSeq", "ExitClearSeq"):
            self.assertIn(f'L"{n}"', put)
        self.assertNotIn("BtStartPoint", body("static NTSTATUS BtSelfIoInit("))
        x = body("static NTSTATUS BtD0Exit(")
        self.assertIn("Target == WdfPowerDeviceD3Final || a == PowerActionShutdown", x)
        # cross-review N1: the orderly exit is written only after the chip stop (BME off,
        # FLR, or the quiesce write), so a stalled stop stays counted
        for stop in ("BtDeviceStop(", "BtHostStop(", "BCMBT_SLEEP_QUIESCE"):
            self.assertLess(x.index(stop), x.index("BCMBT_PT_EXIT"), stop)
        sh = body("static NTSTATUS BtWdmShutdown(")
        self.assertLess(sh.index("BtDeviceStop(ctx)"), sh.index("BCMBT_PT_SHUTDOWN"))
        self.assertIn("ctx->ClearAtShutdown == 1", sh)
        self.assertIn("IoUnregisterShutdownNotification", body("static NTSTATUS BtRelease("))
        i = src.rindex("static NTSTATUS BtD0EntryLocked(")
        e = src[i:src.index("\n}\n", i)]
        self.assertNotIn("BCMBT_PT_EXIT", e)
        self.assertIn("BCMBT_PT_READY : BCMBT_PT_CLEAN_FAIL", e)
        # 0.0.23.0 (c2, model: test_start_walk WALK_EARLY): the chip start, the shutdown
        # notification and D0Exit's stop + exit write are serialised by one wait lock; the
        # notification marks ShutdownSeen before it stops anything; the decision's gates
        # exclude a start once a shutdown was seen
        w = body("static NTSTATUS BtD0Entry(")
        self.assertLess(w.index("WdfWaitLockAcquire(ctx->StartLock"), w.index("BtD0EntryLocked(Device, Prev)"))
        self.assertLess(w.index("BtD0EntryLocked(Device, Prev)"), w.index("WdfWaitLockRelease(ctx->StartLock)"))
        self.assertLess(sh.index("WdfWaitLockAcquire(ctx->StartLock"), sh.index("ctx->ShutdownSeen = TRUE"))
        self.assertLess(sh.index("ctx->ShutdownSeen = TRUE"), sh.index("BtDeviceStop(ctx)"))
        self.assertLess(sh.index("BCMBT_PT_SHUTDOWN"), sh.index("WdfWaitLockRelease(ctx->StartLock)"))
        self.assertLess(x.index("WdfWaitLockAcquire(ctx->StartLock"), x.index("BtDeviceStop("))
        self.assertLess(x.index("BCMBT_PT_EXIT"), x.index("WdfWaitLockRelease(ctx->StartLock)"))
        self.assertIn("BtStartDecide(Ctx, (BOOLEAN)(Ctx->BarWritesAllowed && !Ctx->ShutdownSeen), &start)", b3)
        self.assertNotIn("FAST_MUTEX", src)   # the start path calls the registry: PASSIVE_LEVEL

    def test_guest_echo_contract(self):
        """EXP2710 (bench ledger 14604171b): `persist` printed nothing and exited 0.  Every
        verb that runs a script on the guest must find its own echo line, else exit non-zero;
        a refusal is exit 3; a remote failure is non-zero even with an echo."""
        er = st.echo_result
        self.assertEqual(er("", 0, "persist"), 2)                       # the EXP2710 case
        self.assertEqual(er("\n  \n", 0, "persist"), 2)
        self.assertEqual(er("BT_PERSIST mode=1 version=0.0.19.0 arm=0\n", 0, "persist"), 0)
        self.assertEqual(er("BT_PERSIST_REFUSED stage=4 addr=0 cal=0\n", 3, "persist"), 3)
        self.assertEqual(er("BT_PERSIST_REFUSED stage=4 addr=0 cal=0\n", 0, "persist"), 3)
        self.assertEqual(er("BT_PERSIST mode=1\n", 1, "persist"), 2)    # remote failure after the echo
        self.assertEqual(er("FILES fw=True ptb=True\nBT_STAGED stage=6 arm=0\n", 0, "stage"), 0)
        self.assertEqual(er("FILES fw=True ptb=True\n", 0, "stage"), 2)  # files line alone is not the echo
        self.assertEqual(er("BT_CLEARED addr=False passive=0 radio=1\n", 0, "clear"), 0)
        self.assertEqual(er("BT_STAGED stage=6\n", 0, "clear"), 2)      # another verb's echo does not count
        with self.assertRaises(KeyError):
            er("x", 0, "unknown-verb")
        # the CLI end to end with a guest that answers nothing: non-zero and a loud error
        import io, contextlib
        old = st.guest_run
        try:
            st.guest_run = lambda script, timeout: ("", 0)
            for argv in (["persist", "--version", "0.0.19.0"], ["persist", "--off"]):
                buf = io.StringIO()
                with contextlib.redirect_stdout(buf):
                    rc = st.main(argv)
                self.assertEqual(rc, 2, argv)
                self.assertIn("BT_STAGE_ERROR", buf.getvalue())
            st.guest_run = lambda script, timeout: ("BT_PERSIST mode=1 version=0.0.19.0\n", 0)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(st.main(["persist", "--version", "0.0.19.0"]), 0)
        finally:
            st.guest_run = old
        # every remote call in the CLI goes through the checked runner, none through wms.guest
        src = (ROOT / "tools/bt/bt_param_stage.py").read_text()
        self.assertNotIn("wms.guest(", src)

    def test_guest_transport(self):
        """Transport: a fixed bootstrap passed as -EncodedCommand (no `$`, quotes or spaces
        for the remote login shell to interpret) reads the whole script from stdin into a
        temporary .ps1, runs it with -File (one parse; multi-line blocks intact; its exit
        code returned) and deletes it."""
        import base64
        argv = st.guest_argv("user@guest", Path("/nonexistent-key"), Path(__file__))
        remote = argv[-1]
        self.assertTrue(remote.startswith("powershell -NoProfile -NonInteractive -EncodedCommand "))
        b64 = remote.split()[-1]
        self.assertRegex(b64, r"^[A-Za-z0-9+/=]+$")
        self.assertLess(len(remote), 8000)                              # cmd.exe line limit
        boot = base64.b64decode(b64).decode("utf-16-le")
        for need in ("[Console]::In.ReadToEnd()", "-File", "Remove-Item", "exit $c", "finally"):
            self.assertIn(need, boot)
        self.assertIn("StrictHostKeyChecking=yes", argv)
        self.assertNotIn("-Command -", " ".join(argv))

    def test_package_0020_items(self):
        """0.0.20.0, four independent items: tier 4 HOST (C tests pin tiers 1-3 by digest);
        driver default ClearAtShutdown 1 (EXP2712/EXP2714) with an explicit 0 honoured;
        Hardware Error / Data Buffer Overflow receipts in the log group; the chip-start time
        receipt after the start decision and before bus master and the firmware-load writes."""
        src = (BT / "windows/AppleBcmBt.c").read_text()
        def body(sig):
            i = src.index(sig)
            return src[i:src.index("\n}\n", i)]
        add = body("static NTSTATUS BtAdd(")
        self.assertIn('BtParamUlong(dev, L"ClearAtShutdown", &ctx->ClearAtShutdown) || ctx->ClearAtShutdown != 0', add)
        self.assertIn("ctx->ClearAtShutdown = 1;", add)
        self.assertIn("EXP2712", add)
        log = body("static VOID BtWriteCmdLog(")
        for n in ("EvHwError", "EvHwErrorLastCode", "EvBufOverflow", "EvBufOverflowLastType",
                  "StackFailOther", "StackFailOtherLastOp", "StackFailOtherLastStat", "StackFailOtherLastSeq"):
            self.assertIn(f'L"{n}"', log)
        # 0.0.22.0: timing receipts written from the snapshot, taken in the tick and ACL path
        self.assertIn("bcmbt_timing_name(i)", log)
        self.assertIn("bcmbt_timing_tick(&ctx->Timing, KeQueryInterruptTime())", body("static VOID BtTick("))
        self.assertIn("bcmbt_timing_acl(&Ctx->Timing, KeQueryInterruptTime())", src)
        self.assertLess(log.index('L"EvHwError"'), log.index('L"LogGen"'))
        b3 = body("static NTSTATUS BtStage3(")
        t = b3.index('L"ChipStartSysTimeLo"')
        self.assertLess(b3.index("BtStartDecide("), t)
        self.assertLess(t, b3.index("BtCommand(Ctx, TRUE)"))
        self.assertLess(t, b3.index("BtApplyTraced(Ctx, w, n)"))
        for n in ("ChipStartSysTimeHi", "ChipStartIntTimeLo", "ChipStartIntTimeHi", "ChipStartGen"):
            self.assertIn(f'L"{n}"', b3)

    def test_redaction_gate(self):
        d = {"bdaddr": ADDR, "cal": CAL, "cal_bf": CALBF, "board": b"shikoku"}
        with tempfile.TemporaryDirectory() as t:
            tp = Path(t)
            (tp / "clean.txt").write_text("BdAddrDecision 1\n")
            (tp / "hci.bin").write_bytes(b"xx" + ADDR[::-1] + b"yy")            # HCI order
            (tp / "text.log").write_text("addr 02:11:22:33:44:55\n")
            (tp / "cal.reg").write_bytes(b"z" + CALBF[512:600])
            hits = {Path(h).name for h in st.secrets_found([t], d)}
        self.assertEqual(hits, {"hci.bin", "text.log", "cal.reg"})

    def test_private_files_roundtrip(self):
        d = {"bdaddr": ADDR, "cal": CAL, "cal_bf": CALBF, "board": b"shikoku"}
        with tempfile.TemporaryDirectory() as t:
            st.save(d, Path(t))
            self.assertEqual(st.load(Path(t)), d)
            self.assertEqual(os.stat(Path(t) / st.F_ADDR).st_mode & 0o777, 0o600)

    def test_cli_prints_no_secret(self):
        with tempfile.TemporaryDirectory() as t:
            adt = Path(t) / "adt.bin"
            adt.write_bytes(synthetic_adt())
            env = dict(os.environ, BT_PRIVATE_DIR=str(Path(t) / "priv"))
            r = subprocess.run([sys.executable, "-I", str(ROOT / "tools/bt/bt_param_stage.py"),
                                "extract", "--adt", str(adt)], capture_output=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            out = r.stdout + r.stderr
            self.assertNotIn(ADDR, out)
            self.assertNotIn(b"02:11:22", out.lower())
            self.assertNotIn(b"021122", out.lower())
            self.assertIn(b"BT_EXTRACT ok addr=6 cal=4688 calbf=4688 board=shikoku", out)


if __name__ == "__main__":
    unittest.main()
