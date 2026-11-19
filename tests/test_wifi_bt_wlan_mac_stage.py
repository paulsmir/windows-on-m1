"""wlan_mac_stage.py: the Wi-Fi MAC reaches the guest only via ssh stdin, is never printed,
and the redaction gate finds it in every form (EXP2513 follow-up)."""
import io
import os
import re
import stat
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import wlan_mac_stage as w  # noqa: E402

MAC = bytes([0x02, 0x00, 0x5E, 0x10, 0xAB, 0xCD])  # synthetic, locally administered
FORMS = [b"02:00:5e:10:ab:cd", b"02-00-5E-10-AB-CD", b"02005e10abcd"]

FAKE_SSH = r'''#!/bin/sh
printf '%s\n' "$@" > "$CAP_ARGV"
cat > "$CAP_STDIN"
echo "${FAKE_FILES:-FILES fw=True nv=True}"
echo "${FAKE_BLOBS:-BLOBFILES clm=True txcap=True}"
if [ -n "$FAKE_CAL" ]; then echo "$FAKE_CAL"; fi
echo "${FAKE_REPLY:-MAC_STAGED ok=True len=6}"
'''


class Stage(unittest.TestCase):
    def setUp(self):
        self.t = Path(tempfile.mkdtemp())
        os.environ["WLAN_MAC_FILE"] = str(self.t / "cfg/wlan-mac.bin")
        os.environ["WLAN_CAL_FILE"] = str(self.t / "cfg/wlan-cal.bin")
        for k in ("FAKE_CAL", "FAKE_BLOBS"):
            os.environ.pop(k, None)
        ssh = self.t / "ssh"
        ssh.write_text(FAKE_SSH)
        ssh.chmod(0o755)
        os.environ.update(WLAN_MAC_SSH=str(ssh), AGX_GUEST_SSH="guest", CAP_ARGV=str(self.t / "argv"),
                          CAP_STDIN=str(self.t / "stdin"))
        os.environ.pop("FAKE_REPLY", None)
        os.environ.pop("FAKE_FILES", None)
        (self.t / "kh").write_text("pinned\n")
        (self.t / "key").write_text("k\n")
        w.KNOWN_HOSTS, w.SSH_KEY = self.t / "kh", self.t / "key"

    def run_main(self, *argv):
        buf = io.StringIO()
        with redirect_stdout(buf):
            try:
                rc = w.main(list(argv))
            except SystemExit as e:
                rc = e.code
        return rc, buf.getvalue()

    def assert_no_mac(self, text):
        low = text.lower().encode()
        for f in FORMS:
            self.assertNotIn(f.lower(), low)
        self.assertNotIn("5e10", text.lower())

    def test_save_is_private_and_validated(self):
        p = w.save(MAC)
        self.assertEqual(stat.S_IMODE(p.stat().st_mode), 0o600)
        self.assertEqual(w.load(), MAC)
        for bad in (b"\0" * 6, bytes([1, 2, 3, 4, 5, 6]), MAC[:5], b"\xff" * 6):
            with self.assertRaises(SystemExit):
                w.save(bad)

    def test_source_rule(self):
        self.assertEqual(w.pick(MAC, MAC), 1)
        self.assertEqual(w.pick(MAC, b""), 0)
        for chosen, node in ((b"", MAC), (MAC, bytes([2, 0, 0, 0, 0, 1]))):
            with self.assertRaises(SystemExit):
                w.pick(chosen, node)

    def test_file_inside_repo_refused(self):
        os.environ["WLAN_MAC_FILE"] = str(ROOT / ".local/wlan-mac.bin")
        with self.assertRaises(SystemExit):
            w.save(MAC)

    def test_stage_uses_stdin_only_and_never_prints(self):
        w.save(MAC)
        rc, out = self.run_main("stage")
        self.assertEqual(rc, 0)
        self.assertIn("WLAN_MAC_STAGED ok len=6", out)
        self.assert_no_mac(out)
        self.assert_no_mac((self.t / "argv").read_text())
        script = (self.t / "stdin").read_text()
        self.assertIn("$b=[byte[]](0x02,0x00,0x5e,0x10,0xab,0xcd)", script)
        self.assertIn(r"Services\AppleBcmProbe\Parameters", script)
        self.assertIn("-PropertyType Binary", script)

    def test_stage_uses_bench_ssh_contract_and_restages_files(self):
        w.save(MAC)
        rc, out = self.run_main("stage")
        self.assertEqual(rc, 0)
        argv = (self.t / "argv").read_text().split("\n")
        self.assertIn("UserKnownHostsFile=%s" % (self.t / "kh"), argv)
        self.assertIn("StrictHostKeyChecking=yes", argv)
        self.assertEqual(argv[argv.index("-i") + 1], str(self.t / "key"))
        script = (self.t / "stdin").read_text()
        self.assertIn("-Name FirmwareFile -PropertyType String -Value '\\??\\C:\\ProgramData\\AppleBcm\\firmware\\shikoku.trx'", script)
        self.assertIn("-Name NvramFile", script)
        self.assertIn("WLAN_PARAMS FILES fw=True nv=True", out)
        os.environ["FAKE_FILES"] = "FILES fw=False nv=True"
        rc, out = self.run_main("stage")
        self.assertEqual(rc, 2)

    def test_known_hosts_is_the_airssh_file(self):
        lab = self.t / "agx-lab.env"
        lab.write_text("X=1\nAGX_GUEST_KNOWN_HOSTS=/x/EXP641-standard-present/air_known_hosts\n")
        self.assertEqual(w.bench_known_hosts({}, lab), Path("/x/EXP641-standard-present/air_known_hosts"))
        self.assertEqual(w.bench_known_hosts({"AGX_GUEST_KNOWN_HOSTS": "/e"}, lab), Path("/e"))
        self.assertEqual(w.bench_known_hosts({"WLAN_MAC_KNOWN_HOSTS": "/w", "AGX_GUEST_KNOWN_HOSTS": "/e"}, lab), Path("/w"))
        self.assertIsNone(w.bench_known_hosts({}, self.t / "missing.env"))

    def test_stage_refuses_without_pinned_known_hosts(self):
        w.save(MAC)
        w.KNOWN_HOSTS = self.t / "nope"
        rc, _ = self.run_main("stage")
        self.assertIn("no pinned known_hosts", str(rc))
        self.assertFalse((self.t / "argv").exists())

    def test_cal_blob_staged_by_stdin_checked_and_gated(self):
        cal = bytes((i * 7 + 3) & 0xFF for i in range(2112))
        w.save(MAC)
        w.save_cal(cal)
        self.assertEqual(stat.S_IMODE(Path(os.environ["WLAN_CAL_FILE"]).stat().st_mode), 0o600)
        os.environ["FAKE_CAL"] = "CAL_STAGED len=2112"
        rc, out = self.run_main("stage")
        self.assertEqual(rc, 0, out)
        script = (self.t / "stdin").read_text()
        self.assertIn("-Name CalBlob -PropertyType Binary", script)
        self.assertIn("-Name DmaWindowBase -PropertyType DWord -Value 1048576", script)
        self.assertIn("-Name DmaWindowLength -PropertyType DWord -Value 1072693248", script)
        self.assertIn("-Name ClmFile", script)
        self.assertIn("-Name LiveReceipts -PropertyType DWord -Value 1", script)   # D16: bench keeps per-second
        self.assertNotIn("0x03,0x0a", (self.t / "argv").read_text())
        self.assertNotIn("0x", out)
        os.environ["FAKE_CAL"] = "CAL_STAGED len=12"
        rc, _ = self.run_main("stage")
        self.assertEqual(rc, 2)
        d = self.t / "ev2"
        d.mkdir()
        (d / "leak.bin").write_bytes(b"x" * 9 + cal[512:600])
        (d / "ok.bin").write_bytes(b"CalLen 2112\n")
        rc, out = self.run_main("check", str(d))
        self.assertEqual(rc, 1)
        self.assertIn("leak.bin", out)
        self.assertNotIn("ok.bin", out)

    def test_read_adt_dump(self):
        import struct
        def node(props, children=()):
            b = struct.pack("<II", len(props), len(children))
            for k, v in props:
                b += k.encode().ljust(32, b"\0") + struct.pack("<I", len(v)) + v + b"\0" * (-len(v) % 4)
            return b + b"".join(children)
        cal = bytes(range(200)) * 3
        wlan = node([("name", b"wlan\0"), ("local-mac-address", MAC), ("wifi-calibration-msf", cal)])
        armio = node([("name", b"arm-io\0")], [wlan])
        chosen = node([("name", b"chosen\0"), ("mac-address-wifi0", MAC)])
        root = node([("name", b"device-tree\0")], [chosen, armio])
        dump = self.t / "adt.bin"
        dump.write_bytes(root)
        rc, out = self.run_main("read-adt", str(dump))
        self.assertEqual(rc, 0, out)
        self.assertIn("cal_len=600", out)
        self.assertEqual(w.load(), MAC)
        self.assertEqual(w.load_cal(), cal)
        self.assert_no_mac(out)
        w.save(bytes([2, 0, 0, 0, 0, 9]))
        rc, out = self.run_main("read-adt", str(dump))
        self.assertIn("another machine", str(rc))

    def test_gate_flags_bssid_text_and_listed_ssids(self):
        w.save(MAC)
        d = self.t / "ev3"
        d.mkdir()
        (d / "bssid.txt").write_text("seen 3c:22:fb:01:02:0A on ch 36\n")
        (d / "bssid16.txt").write_bytes("AA-BB-CC-DD-EE-01".encode("utf-16-le"))
        (d / "placeholder.txt").write_text("macaddr=xx:xx:xx:xx:xx:xx 00:00:00:00:00:00 ff:ff:ff:ff:ff:ff\n")
        (d / "receipt.txt").write_text("BssUnique 17 Bss5G 9 RssiMax -41 ChanHistEntries 6 0x10034378\n")
        (d / "ssid.txt").write_text("network HomeNet5 found\n")
        ssids = self.t / "ssids.local"
        ssids.write_text("HomeNet5\nab\n")
        rc, out = self.run_main("check", str(d), "--ssid-list", str(ssids))
        self.assertEqual(rc, 1)
        leaks = sorted(re.findall(r"WLAN_MAC_LEAK \S+/(\S+)", out))
        self.assertEqual(leaks, ["bssid.txt", "bssid16.txt", "ssid.txt"])

    def test_gate_allowlist_exact_non_real_values(self):
        # architect 2026-11-18: the D17 files carry Mu's multicast placeholder and two fixed fake
        # addresses; the BSSID-text heuristic must pass exactly those and nothing else, and the
        # real-address check stays first and untouched
        allow = w.KNOWN_NOT_REAL
        self.assertEqual(set(allow), {b"a55ac33c9669", b"02005e100001", b"020001000100"})
        for flat, reason in allow.items():
            self.assertEqual(len(flat), 12)
            self.assertTrue(reason)
            self.assertTrue(int(flat[:2], 16) & 0x03)          # multicast or locally administered: never a factory address
        with tempfile.TemporaryDirectory() as d:
            ok = Path(d, "ok.md")
            ok.write_text("fake 02:00:5e:10:00:01, 02-00-5E-10-00-01, 02:00:01:00:01:00, A5:5A:C3:3C:96:69\n")
            ok16 = Path(d, "ok16.md")
            ok16.write_bytes("02:00:5e:10:00:01 a5-5a-c3-3c-96-69".encode("utf-16-le"))
            self.assertEqual(w.scan([str(ok16)], MAC), [])
            bad16 = Path(d, "bad16.md")
            bad16.write_bytes("02:00:5e:10:00:01 a5-5a-c3-3c-96-68".encode("utf-16-le"))
            self.assertEqual(w.scan([str(bad16)], MAC), [str(bad16)])
            other = Path(d, "other.md")
            other.write_text("unknown 02:00:5e:10:00:02\n")              # one byte off: not allowlisted
            mixed = Path(d, "mixed.md")
            mixed.write_text("fake 02:00:5e:10:00:01 and 10:20:30:40:50:60\n")
            self.assertEqual(w.scan([str(ok)], MAC), [])
            self.assertEqual(w.scan([str(other)], MAC), [str(other)])
            self.assertEqual(w.scan([str(mixed)], MAC), [str(mixed)])
            real = Path(d, "real.md")
            real.write_text("x " + ":".join("%02x" % c for c in MAC) + " 02:00:5e:10:00:01\n")
            self.assertEqual(w.scan([str(real)], MAC), [str(real)])             # the real address always fails
            fake = bytes.fromhex("02005e100001")
            self.assertEqual(w.scan([str(ok)], fake), [str(ok)])  # scan is unchanged: the address given fails first
        fake = bytes.fromhex("02005e100001")
        with self.assertRaises(SystemExit):
            w.save(fake)                                           # an allowlisted value is never staged as the real one
        w.mac_file().parent.mkdir(parents=True, exist_ok=True)
        w.mac_file().write_bytes(fake)
        with self.assertRaises(SystemExit):
            w.load()

    def test_param_service_switch(self):
        import importlib, subprocess
        env = dict(os.environ, WLAN_PARAM_SERVICE="AppleBcmWlan", PYTHONPATH=str(ROOT / "tools/wifi_bt"))
        out = subprocess.run([sys.executable, "-c", "import wlan_mac_stage as w; print(w.PARAM_KEY)"],
                             env=env, capture_output=True, text=True).stdout
        self.assertIn(r"Services\AppleBcmWlan\Parameters", out)
        env["WLAN_PARAM_SERVICE"] = "Other"
        rc = subprocess.run([sys.executable, "-c", "import wlan_mac_stage"], env=env, capture_output=True).returncode
        self.assertNotEqual(rc, 0)

    def test_stage_requires_blob_files(self):
        w.save(MAC)
        os.environ["FAKE_BLOBS"] = "BLOBFILES clm=False txcap=True"
        rc, _ = self.run_main("stage")
        self.assertEqual(rc, 2)

    def test_stage_fails_closed_on_bad_reply(self):
        w.save(MAC)
        os.environ["FAKE_REPLY"] = "MAC_STAGED ok=False len=0"
        rc, out = self.run_main("stage")
        self.assertEqual(rc, 2)
        self.assert_no_mac(out)

    def test_check_finds_every_form(self):
        w.save(MAC)
        d = self.t / "ev"
        d.mkdir()
        (d / "clean.txt").write_text("macaddr=xx:xx:xx:xx:xx:xx MacPresent 1\n")
        forms = FORMS + [MAC, "02:00:5E:10:AB:CD".encode("utf-16-le")]
        for i, f in enumerate(forms):
            (d / ("leak%d.bin" % i)).write_bytes(b"pre" + f + b"post")
        rc, out = self.run_main("check", str(d))
        self.assertEqual(rc, 1)
        self.assertEqual(sorted(re.findall(r"leak\d+\.bin", out)), sorted("leak%d.bin" % i for i in range(len(forms))))
        self.assertNotIn("clean.txt", out)
        self.assert_no_mac(out)
        rc, out = self.run_main("check", str(d / "clean.txt"))
        self.assertEqual(rc, 0)


class ProxyScript(unittest.TestCase):
    SRC = (ROOT / "tools/wifi_bt/proxy_bcm_refdownload.py").read_text()

    def test_mac_only_feeds_nvram_and_redaction(self):
        uses = [l.strip() for l in self.SRC.splitlines() if "wlan_mac" in l and "wlan_mac =" not in l]
        for l in uses:
            self.assertRegex(l, r"nvram_image\(|redact_mac\(", l)

    def test_v7_decode_variant(self):
        self.assertRegex(self.SRC, r'"V7": dict\(seed=True, footer=True, end_rtlv=False, macaddr=True, decode=True')
        self.assertIn("R4_OFFLINE_PARSE", self.SRC)


if __name__ == "__main__":
    unittest.main()
