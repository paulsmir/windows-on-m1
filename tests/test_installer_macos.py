"""Offline invariants of tools/installer (J313 Windows installer run from macOS).

Nothing here touches a disk: every host query is answered by a fake, and the fake
executor raises if a destructive action is attempted while not executing.
"""

import contextlib
import hashlib
import io
import json
import plistlib
import re
import struct
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "installer"))

import j313_installer as inst  # noqa: E402

GIB = inst.GIB
J313_IOREG = '+-o J313AP  <class IOPlatformExpertDevice>\n    "target-type" = <"J313">\n'
OTHER_IOREG = '    "target-type" = <"J616s">\n'


def asahi_layout(free_gib=120, with_windows=False):
    """macOS container, Asahi stub, Asahi ESP, free extent, recovery (J313-like)."""
    parts = [
        ("disk0s1", "Apple_APFS_ISC", "", 0x6000, int(0.5 * GIB)),
        ("disk0s2", "Apple_APFS", "", int(0.5 * GIB) + 0x6000, 100 * GIB),
        ("disk0s4", "Apple_APFS", "", int(100.5 * GIB) + 0x6000, int(2.5 * GIB)),
        ("disk0s5", "EFI", "EFI - WINDO", int(103 * GIB) + 0x6000, 500 * 1024 * 1024),
    ]
    end_esp = parts[-1][3] + parts[-1][4]
    if with_windows:
        parts.append(("disk0s6", "Microsoft Basic Data", "WINDOWS", end_esp, 10 * GIB))
    rec_offset = end_esp + free_gib * GIB
    parts.append(("disk0s3", "Apple_APFS_Recovery", "", rec_offset, int(5.4 * GIB)))
    size = rec_offset + int(5.4 * GIB) + 2 * 1024 * 1024
    return size, parts


class FakeExecutor(inst.Executor):
    def __init__(self, ioreg=J313_IOREG, model="MacBookAir10,1", layout=None, usb=None):
        super().__init__()
        self.ioreg, self.model = ioreg, model
        self.size, self.parts = layout or asahi_layout()
        self.usb = usb or {}
        self.queries = []

    def say(self, text=""):
        self.out.append(text)

    def query(self, argv):
        self.queries.append(argv)
        if argv[:2] == ["sysctl", "-n"]:
            return self.model + "\n"
        if argv[0] == "ioreg":
            return self.ioreg
        if argv[0] == "openssl":
            raise AssertionError("openssl not expected in this test")
        if "artifact_manifest.py" in " ".join(argv):
            return "validated j313 release artifacts\n"
        raise AssertionError(f"unexpected query {argv}")

    def query_bytes(self, argv):
        self.queries.append(argv)
        assert argv[0] == "diskutil" and argv[1] in ("info", "list"), argv
        ident = argv[-1]
        if argv[1] == "list":
            return plistlib.dumps({"AllDisksAndPartitions": [{"DeviceIdentifier": "disk0", "Partitions": [
                {"DeviceIdentifier": p[0]} for p in self.parts]}]})
        if ident == "disk0":
            return plistlib.dumps({"Size": self.size, "DeviceBlockSize": 4096})
        if ident in self.usb:
            return plistlib.dumps(self.usb[ident])
        p = next(p for p in self.parts if p[0] == ident)
        return plistlib.dumps({"Content": p[1], "VolumeName": p[2],
                               "PartitionMapPartitionOffset": p[3], "Size": p[4]})

    def action(self, argv, why, shown=None):
        if not self.execute:
            self.out.append("[dry-run] " + " ".join(argv))
            return
        raise AssertionError(f"destructive action attempted in a test: {argv}")

    def write_file(self, path, data, why):
        if self.execute:
            raise AssertionError(f"write attempted in a test: {path}")
        self.out.append(f"[dry-run] write {path}")

    def copy_file(self, source, dest, expected, why):
        if self.execute:
            raise AssertionError(f"copy attempted in a test: {dest}")
        self.out.append(f"[dry-run] copy {dest}")


def run(argv, ex):
    with contextlib.redirect_stdout(io.StringIO()):
        rc = inst.main(argv, executor=ex)
    return rc, "\n".join(ex.out)


class ManifestTests(unittest.TestCase):
    def test_manifest_schema_and_pins(self):
        manifest = inst.load_manifest()
        groups = manifest["groups"]
        self.assertEqual(manifest["platform"], {"hw_model": "MacBookAir10,1", "target_type": "J313"})
        for name in inst.BUNDLE_GROUPS:
            self.assertEqual(groups[name]["status"], "available", name)
            self.assertTrue(groups[name]["files"], name)
        self.assertEqual(groups["boot_working_profile"]["status"], "missing")
        self.assertEqual(groups["boot_working_profile"]["files"], [])
        self.assertIn("autonomous runtime", groups["boot_working_profile"]["blocker"])

    def test_no_experiment_switch_is_shipped(self):
        text = "".join(p.read_text(errors="replace") for p in (ROOT / "tools" / "installer").rglob("*")
                       if p.is_file() and p.suffix in (".ps1", ".cmd", ".xml"))
        self.assertIsNone(re.search(r"Wom1[A-Za-z0-9]+", text))

    def test_repo_payload_pins_match_tree(self):
        manifest = inst.load_manifest()
        for group in manifest["groups"].values():
            for item in group["files"]:
                if item["root"] == "repo":
                    self.assertEqual(inst.sha256_file(ROOT / item["path"]), item["sha256"], item["path"])

    def test_missing_group_cannot_list_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = json.loads(inst.MANIFEST_PATH.read_text())
            data["groups"]["boot_working_profile"]["files"] = [
                {"root": "artifacts", "path": "x", "sha256": "0" * 64}]
            path = Path(tmp) / "m.json"
            path.write_text(json.dumps(data))
            with self.assertRaises(inst.InstallerError):
                inst.load_manifest(path)


class HashTests(unittest.TestCase):
    def manifest_for(self, root, content, pinned):
        (root / "a.bin").write_bytes(content)
        return {"groups": {"g": {"status": "available", "files": [
            {"root": "artifacts", "path": "a.bin", "sha256": pinned}]}}}

    def test_hash_match_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            m = self.manifest_for(root, b"abc", hashlib.sha256(b"abc").hexdigest())
            self.assertTrue(all(c.ok for c in inst.require_groups(m, root, ["g"])))

    def test_hash_mismatch_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            m = self.manifest_for(root, b"abd", hashlib.sha256(b"abc").hexdigest())
            with self.assertRaisesRegex(inst.InstallerError, "verification failed"):
                inst.require_groups(m, root, ["g"])

    def test_missing_file_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            m = {"groups": {"g": {"status": "available", "files": [
                {"root": "artifacts", "path": "nope", "sha256": "0" * 64}]}}}
            with self.assertRaisesRegex(inst.InstallerError, "MISSING FILE"):
                inst.require_groups(m, Path(tmp), ["g"])

    def test_missing_group_refuses(self):
        m = {"groups": {"g": {"status": "missing", "files": [], "blocker": "not built"}}}
        with self.assertRaisesRegex(inst.InstallerError, "not built"):
            inst.require_groups(m, Path("/nonexistent"), ["g"])


class LayoutTests(unittest.TestCase):
    def test_asahi_layout_is_understood(self):
        ex = FakeExecutor()
        plan = inst.analyse_layout(inst.read_layout(ex, "disk0"))
        self.assertEqual(plan.asahi_esp.ident, "disk0s5")
        self.assertEqual(plan.stub.ident, "disk0s4")
        self.assertEqual(plan.free_size, 120 * GIB)

    def test_existing_windows_volume_refuses(self):
        ex = FakeExecutor(layout=asahi_layout(with_windows=True))
        with self.assertRaisesRegex(inst.InstallerError, "already exists"):
            inst.analyse_layout(inst.read_layout(ex, "disk0"))

    def test_no_asahi_esp_refuses(self):
        size, parts = asahi_layout()
        parts = [p for p in parts if p[1] != "EFI"]
        ex = FakeExecutor(layout=(size, parts))
        with self.assertRaisesRegex(inst.InstallerError, "Asahi ESP"):
            inst.analyse_layout(inst.read_layout(ex, "disk0"))

    def test_no_free_extent_refuses(self):
        ex = FakeExecutor(layout=asahi_layout(free_gib=0))
        with self.assertRaisesRegex(inst.InstallerError, "no free extent"):
            inst.analyse_layout(inst.read_layout(ex, "disk0"))


class RefusalTests(unittest.TestCase):
    def test_non_j313_refuses_disk_steps(self):
        for argv in (["preflight"], ["partition"], ["stage-esp", "--esp", "disk0s5"]):
            ex = FakeExecutor(ioreg=OTHER_IOREG, model="Mac16,7")
            rc, out = run(argv, ex)
            self.assertEqual(rc, 2, argv)
            self.assertIn("runs only on a MacBookAir10,1 / J313", out)
            self.assertNotIn("[dry-run] diskutil addPartition", out)

    def test_working_profile_refuses_with_blocker(self):
        rc, out = run(["stage-esp", "--esp", "disk0s5", "--profile", "working"], FakeExecutor())
        self.assertEqual(rc, 2)
        self.assertIn("working-profile boot.bin does not exist", out)

    def test_execute_without_token_refuses_before_any_action(self):
        ex = FakeExecutor()
        rc, out = run(["--execute", "partition"], ex)
        self.assertEqual(rc, 2)
        self.assertIn("needs --confirm PARTITION-disk0", out)

    def test_execute_with_wrong_token_refuses(self):
        ex = FakeExecutor()
        rc, out = run(["--execute", "--confirm", "PARTITION-disk1", "partition"], ex)
        self.assertEqual(rc, 2)

    def test_too_small_free_extent_refuses(self):
        rc, out = run(["preflight"], FakeExecutor(layout=asahi_layout(free_gib=20)))
        self.assertEqual(rc, 2)
        self.assertIn("below WINESP", out)

    def test_media_refuses_internal_disk(self):
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp)
            (bundle / "f").write_bytes(b"x")
            (bundle / "SHA256SUMS").write_text(f"{hashlib.sha256(b'x').hexdigest()}  f\n")
            ex = FakeExecutor(usb={"disk0": {"Internal": True, "Removable": False, "Size": 500 * GIB}})
            rc, out = run(["media", "--usb", "disk0", "--iso", "/x.iso", "--bundle", str(bundle),
                           "--install-id", "ABCDEF123456", "--edition-index", "6"], ex)
            self.assertEqual(rc, 2)
            self.assertIn("internal or not removable", out)

    def test_media_refuses_changed_bundle(self):
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp)
            (bundle / "f").write_bytes(b"changed")
            (bundle / "SHA256SUMS").write_text(f"{hashlib.sha256(b'x').hexdigest()}  f\n")
            rc, out = run(["media", "--usb", "disk4", "--iso", "/x.iso", "--bundle", str(bundle),
                           "--install-id", "ABCDEF123456", "--edition-index", "6"], FakeExecutor())
            self.assertEqual(rc, 2)
            self.assertIn("changed since bundling", out)


class DryRunTests(unittest.TestCase):
    def test_partition_dry_run_writes_nothing(self):
        ex = FakeExecutor()
        rc, out = run(["partition", "--install-id", "ABCDEF123456"], ex)
        self.assertEqual(rc, 0, out)
        self.assertIn("[dry-run] diskutil addPartition disk0s5 MS-DOS FAT32 WINESP 512M", out)
        self.assertIn("--execute --confirm PARTITION-disk0", out)
        self.assertFalse(ex.performed)

    def test_stage_esp_dry_run_writes_nothing(self):
        ex = FakeExecutor()
        rc, out = run(["stage-esp", "--esp", "disk0s5"], ex)
        if rc == 2 and "artifact" in out:
            self.skipTest("install-vehicle artifacts not present on this host")
        self.assertEqual(rc, 0, out)
        self.assertIn("install-esp.sh install --disk disk0s5", out)
        self.assertFalse(ex.performed)

    def test_media_dry_run_writes_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp)
            (bundle / "f").write_bytes(b"x")
            (bundle / "SHA256SUMS").write_text(f"{hashlib.sha256(b'x').hexdigest()}  f\n")
            before = sorted(p.name for p in bundle.iterdir())
            ex = FakeExecutor(usb={"disk4": {"Internal": False, "Removable": True, "Size": 32 * GIB}})
            rc, out = run(["media", "--usb", "disk4", "--iso", "/x.iso", "--bundle", str(bundle),
                           "--install-id", "ABCDEF123456", "--edition-index", "6"], ex)
            self.assertEqual(rc, 0, out)
            self.assertIn("[dry-run] diskutil eraseDisk ExFAT J313WININST GPT disk4", out)
            self.assertEqual(before, sorted(p.name for p in bundle.iterdir()))
            self.assertFalse(ex.performed)

    def test_bundle_dry_run_creates_no_directory(self):
        manifest = inst.load_manifest()
        root = inst.default_artifact_root()
        if not all(c.ok for c in inst.verify_groups(manifest, root, inst.BUNDLE_GROUPS)):
            self.skipTest("bundle artifacts not present on this host")
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "bundle"
            ex = inst.Executor()
            with contextlib.redirect_stdout(io.StringIO()):
                rc = inst.main(["bundle", "--out", str(out_dir)], executor=ex)
            self.assertEqual(rc, 0, "\n".join(ex.out))
            self.assertFalse(out_dir.exists())
            self.assertFalse(ex.performed)


class WimTests(unittest.TestCase):
    def test_editions_from_xml_resource(self):
        xml = ('﻿<WIM><IMAGE INDEX="1"><NAME>Windows 11 Home</NAME></IMAGE>'
               '<IMAGE INDEX="6"><NAME>Windows 11 Pro</NAME></IMAGE></WIM>').encode("utf-16-le")
        header = bytearray(208)
        header[:8] = inst.WIM_MAGIC
        struct.pack_into("<QQQ", header, 0x48, len(xml), 208, len(xml))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "install.wim"
            path.write_bytes(bytes(header) + xml)
            self.assertEqual(inst.wim_editions(path), [(1, "Windows 11 Home"), (6, "Windows 11 Pro")])

    def test_not_a_wim_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "x.wim"
            path.write_bytes(b"\0" * 300)
            with self.assertRaises(inst.InstallerError):
                inst.wim_editions(path)


class WinPeScriptTests(unittest.TestCase):
    deploy = (ROOT / "tools" / "installer" / "winpe" / "deploy.cmd").read_bytes()

    def test_deploy_never_selects_or_changes_partitions(self):
        text = self.deploy.decode().lower()
        for forbidden in ("diskpart", "select disk", "clean", "create partition", "delete partition",
                          "convert gpt", "set id"):
            self.assertNotIn(forbidden, text)

    def test_deploy_formats_only_marked_volumes(self):
        text = self.deploy.decode()
        self.assertIn('find "INSTALL_ID=%INSTALL_ID%"', text)
        self.assertEqual(len(re.findall(r"^format ", text, re.M)), 2)
        self.assertIn('if not "%NW%"=="1" goto :fail', text)
        self.assertIn('if not "%NS%"=="1" goto :fail', text)

    def test_deploy_always_shuts_down(self):
        self.assertIn(b"wpeutil shutdown", self.deploy)
        self.assertNotIn(b"wpeutil reboot", self.deploy)

    def test_cmd_files_are_crlf(self):
        for path in (ROOT / "tools" / "installer").rglob("*.cmd"):
            data = path.read_bytes()
            self.assertEqual(data.count(b"\n"), data.count(b"\r\n"), path)

    def test_firstboot_does_not_arm_gpu(self):
        text = (ROOT / "tools" / "installer" / "firstboot" / "firstboot.ps1").read_text()
        code = "\n".join(line for line in text.splitlines() if not line.lstrip().startswith(("#", "<#")))
        self.assertNotIn("New-ItemProperty", code.split("#>", 1)[-1])
        self.assertNotIn("-Name G3Armed", text)


if __name__ == "__main__":
    unittest.main()


import os  # noqa: E402
import subprocess  # noqa: E402

import windows_media as wm  # noqa: E402

PAGE_FIXTURE = """<html><body><h2>Verify your download</h2>
<h3>Hash values for the ISO files for Each Language</h3><table>
<tr><td>English 64-bit</td><td>8992F2D2CFD2FA647E579E9EB31FC21F34DA8333C29B6170FDE17D2ED6623E9C</td></tr>
<tr><td>Russian 64-bit</td><td>%s</td></tr>
<tr><td>English International 64-bit</td><td>%s</td></tr>
</table></body></html>"""


class WindowsMediaTests(unittest.TestCase):
    def page(self, ru_hash="A" * 64):
        return PAGE_FIXTURE % (ru_hash, "B" * 64)

    def test_language_aliases(self):
        self.assertEqual(wm.resolve_language("ru"), "Russian")
        self.assertEqual(wm.resolve_language("English International"), "English International")
        self.assertEqual(wm.resolve_language("en-gb"), "English International")
        self.assertEqual(len(wm.LANGUAGES), 38)
        with self.assertRaises(wm.MediaError):
            wm.resolve_language("klingon")

    def test_published_hash_table(self):
        hashes = wm.published_hashes(self.page())
        self.assertEqual(hashes["Russian"], "A" * 64)
        self.assertEqual(hashes["English International"], "B" * 64)
        self.assertEqual(hashes["English"][:8], "8992F2D2")

    def test_page_without_hash_section_refuses(self):
        with self.assertRaises(wm.MediaError):
            wm.published_hashes("<html>no table</html>")
        with self.assertRaises(wm.MediaError):
            wm.hash_for(self.page(), "Thai")

    def test_windows_iso_dry_run_has_no_network_or_write(self):
        ex = FakeExecutor()
        rc, out = run(["windows-iso", "--language", "ru"], ex)
        self.assertEqual(rc, 0, out)
        self.assertNotIn(["curl"], [q[:1] for q in ex.queries])
        self.assertIn("would ask the user to read the terms", out)
        self.assertFalse(ex.performed)

    def test_execute_without_accepted_terms_refuses_when_not_interactive(self):
        ex = FakeExecutor()
        with contextlib.redirect_stdout(io.StringIO()), \
                unittest.mock.patch("sys.stdin", io.StringIO("")):
            rc = inst.main(["--execute", "windows-iso", "--language", "ru", "--iso", "/x.iso"], executor=ex)
        self.assertEqual(rc, 2)
        self.assertIn("--accept-microsoft-terms yourself", "\n".join(ex.out))

    def test_iso_hash_mismatch_refuses(self):
        page = self.page(ru_hash="C" * 64)

        class PageExecutor(FakeExecutor):
            def query(self, argv):
                if argv[0] == "curl":
                    assert argv[-1].endswith("/en-us/software-download/windows11arm64"), argv
                    return page
                return super().query(argv)

        with tempfile.TemporaryDirectory() as tmp:
            iso = Path(tmp) / "Win11_Russian_Arm64.iso"
            iso.write_bytes(b"not the real iso")
            ex = PageExecutor()
            rc, out = run(["--execute", "windows-iso", "--language", "ru", "--accept-microsoft-terms",
                           "--iso", str(iso)], ex)
        self.assertEqual(rc, 2)
        self.assertIn("refusing to use it", out)

    def test_guided_dry_run_writes_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            bundle = Path(tmp)
            (bundle / "f").write_bytes(b"x")
            (bundle / "SHA256SUMS").write_text(f"{hashlib.sha256(b'x').hexdigest()}  f\n")
            ex = FakeExecutor(usb={"disk4": {"Internal": False, "Removable": True, "Size": 32 * GIB}})
            rc, out = run(["guided", "--bundle", str(bundle), "--language", "ru", "--usb", "disk4"], ex)
        # the stub bundle has no boot image, so guided stops at stage-esp: still nothing performed
        self.assertFalse(ex.performed)
        self.assertIn("Phase D: preflight", out)


class BootstrapTests(unittest.TestCase):
    script = ROOT / "tools" / "installer" / "bootstrap.sh"

    def run_script(self, *args, env_extra=None):
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(os.environ, J313_DEST=str(Path(tmp) / "clone"), J313_REPO_REF="")
            env.update(env_extra or {})
            proc = subprocess.run(["sh", str(self.script), *args], capture_output=True, text=True, env=env)
            created = (Path(tmp) / "clone").exists()
        return proc, created

    def test_syntax(self):
        self.assertEqual(subprocess.run(["sh", "-n", str(self.script)]).returncode, 0)

    @unittest.skipUnless(sys.platform == "darwin", "bootstrap runs on macOS only")
    def test_dry_run_clones_and_downloads_nothing(self):
        proc, created = self.run_script("--language", "ru", "--usb", "disk4")
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertFalse(created)
        self.assertIn("[dry-run] git clone", proc.stdout)
        self.assertNotIn("[execute]", proc.stdout)

    @unittest.skipUnless(sys.platform == "darwin", "bootstrap runs on macOS only")
    def test_execute_requires_pinned_commit(self):
        proc, created = self.run_script("--language", "ru", "--usb", "disk4", "--execute")
        self.assertEqual(proc.returncode, 2)
        self.assertIn("J313_REPO_REF", proc.stdout)
        self.assertFalse(created)

    def test_asahi_installer_only_after_typed_answer(self):
        text = self.script.read_text()
        before, _, after = text.partition('[ "$answer" = ASAHI ] || refuse')
        self.assertTrue(after)
        self.assertNotIn("alx.sh\" | sh", before)
        self.assertIn('curl -fsSL --proto =https "$ASAHI_URL" | sh', after)

    def test_release_download_is_hash_pinned(self):
        text = self.script.read_text()
        self.assertIn("J313_RELEASE_SHA256 must pin the release archive", text)
        self.assertIn("release archive SHA-256 mismatch", text)


PAGE_API_FIXTURE = (PAGE_FIXTURE % ("0" * 64, "B" * 64)).replace(
    "<html><body>",
    '<html><body><select><option value="" selected>Select edition</option>'
    '<option value="3816">Windows 11 (multi-edition ISO for Arm64) </option></select>'
    '<input id="endpoint-svc" type="hidden" value="https://www.microsoft.com/software-download-connector/api/"/>'
    '<script src="/foxtrot/etc.clientlibs/sds/components/content/sdsbase/v1/sdsbase/clientlibs/site.X.min.js"></script>')
SCRIPT_FIXTURE = ('h=this._url+this._query.action+"?profile\\x3d606624d44113\\x26ProductEditionId\\x3d";'
                  'k="https://ov-df.microsoft.com/mdt.js?instanceId\\x3d560dc9f3-1aa5-4a2f-b63c-9e18f8d0e175\\x26pageId";')


class ApiDownloadTests(unittest.TestCase):
    def test_discovery(self):
        cfg = wm.discover(PAGE_API_FIXTURE)
        self.assertEqual(cfg["edition"], "3816")
        self.assertTrue(cfg["script"].startswith("https://www.microsoft.com/foxtrot/"))
        cfg.update(wm.discover_script(SCRIPT_FIXTURE))
        self.assertEqual(cfg["profile"], "606624d44113")
        self.assertIn("SKU=undefined", wm.sku_url(cfg, "s"))
        self.assertIn("ProductEditionId=undefined&SKU=27190", wm.links_url(cfg, "s", "27190"))

    def test_sku_and_option_parsing(self):
        skus = {"Skus": [{"Id": "27190", "Language": "Russian", "ProductDisplayName": "Windows 11 ARM 64 26H2"},
                         {"Id": "1", "Language": "Thai"}]}
        self.assertEqual(wm.sku_for(skus, "Russian")[0], "27190")
        uri, _ = wm.download_option({"ProductDownloadOptions": [
            {"Uri": "https://software.download.prss.microsoft.com/x/Win11_26H2_Russian_Arm64.iso?t=secret",
             "DownloadType": 2}]})
        self.assertEqual(wm.iso_name(uri), "Win11_26H2_Russian_Arm64.iso")
        self.assertNotIn("secret", wm.redact(uri))
        with self.assertRaisesRegex(wm.MediaError, "not an Arm64 ISO"):
            wm.download_option({"ProductDownloadOptions": [{"Uri": "https://x/Win11_x64.iso"}]})

    def test_sentinel_reject_is_reported(self):
        with self.assertRaisesRegex(wm.MediaError, "refused the scripted request"):
            wm.download_option({"Errors": [{"Key": "ErrorSettings.SentinelReject", "Value": "715-123130"}]})

    def _api_executor(self, downloads, iso_bytes, links_reply):
        page = PAGE_API_FIXTURE.replace("0" * 64, hashlib.sha256(iso_bytes).hexdigest().upper())
        test = self

        class ApiExecutor(FakeExecutor):
            def query(self, argv):
                if argv[0] != "curl":
                    return super().query(argv)
                url = argv[-1]
                self.queries.append(argv)
                if url.endswith("/en-us/software-download/windows11arm64"):
                    return page
                if url.endswith(".min.js"):
                    return SCRIPT_FIXTURE
                if "mdt.js" in url:
                    return ""
                if "getskuinformationbyproductedition" in url:
                    return json.dumps({"Skus": [{"Id": "27190", "Language": "Russian", "ProductDisplayName": "W"}]})
                if "GetProductDownloadLinksBySku" in url:
                    test.assertIn("SKU=27190", url)
                    return json.dumps(links_reply)
                raise AssertionError(url)

            def action(self, argv, why, shown=None):
                self.performed.append(argv)
                if shown:
                    self.out.append(shown)
                if argv[0] == "curl":
                    Path(argv[argv.index("-o") + 1]).write_bytes(iso_bytes)
                elif argv[0] == "open":
                    (downloads / "Win11_26H2_Russian_Arm64.iso").write_bytes(iso_bytes)
                else:
                    raise AssertionError(argv)

            def write_file(self, path, data, why):
                self.out.append(f"recorded {path}")

        return ApiExecutor()

    def run_execute(self, links_reply, iso_bytes=b"iso bytes"):
        with tempfile.TemporaryDirectory() as tmp:
            downloads = Path(tmp)
            ex = self._api_executor(downloads, iso_bytes, links_reply)
            rc, out = run(["--execute", "windows-iso", "--language", "ru", "--accept-microsoft-terms",
                           "--downloads", str(downloads), "--timeout-min", "1"], ex)
        return rc, out, ex

    def test_api_path_downloads_and_verifies(self):
        rc, out, ex = self.run_execute({"ProductDownloadOptions": [
            {"Uri": "https://software.download.prss.microsoft.com/x/Win11_26H2_Russian_Arm64.iso?t=secret"}]})
        self.assertEqual(rc, 0, out)
        self.assertIn("verified", out)
        self.assertNotIn("secret", out)
        self.assertEqual([a[0] for a in ex.performed], ["curl"])

    def test_sentinel_reject_falls_back_to_browser(self):
        rc, out, ex = self.run_execute({"Errors": [{"Key": "ErrorSettings.SentinelReject"}]})
        self.assertEqual(rc, 0, out)
        self.assertIn("falling back to the official page", out)
        self.assertEqual([a[0] for a in ex.performed], ["open"])


class LinksProbeTests(ApiDownloadTests):
    def probe(self, links_reply, extra=()):
        with tempfile.TemporaryDirectory() as tmp:
            downloads = Path(tmp)
            ex = self._api_executor(downloads, b"iso", links_reply)
            rc, out = run(["windows-iso", "--language", "ru", "--links-only", *extra,
                           "--downloads", str(downloads)], ex)
            leftovers = list(downloads.iterdir())
        return rc, out, ex, leftovers

    def test_probe_pass_downloads_nothing(self):
        rc, out, ex, leftovers = self.probe({"ProductDownloadOptions": [
            {"Uri": "https://software.download.prss.microsoft.com/x/Win11_26H2_Russian_Arm64.iso?t=secret"}],
            "DownloadExpirationDatetime": "2026-11-12T18:00:00Z"}, ["--accept-microsoft-terms"])
        self.assertEqual(rc, 0, out)
        self.assertIn("H10 PASS", out)
        self.assertIn("Win11_26H2_Russian_Arm64.iso", out)
        self.assertNotIn("secret", out)
        self.assertFalse(ex.performed)
        self.assertEqual(leftovers, [])

    def test_probe_reports_sentinel_reject(self):
        rc, out, ex, _ = self.probe({"Errors": [{"Key": "ErrorSettings.SentinelReject"}]},
                                    ["--accept-microsoft-terms"])
        self.assertEqual(rc, 1)
        self.assertIn("H10 FAIL", out)
        self.assertFalse(ex.performed)

    def test_probe_requires_terms(self):
        rc, out, ex, _ = self.probe({})
        self.assertEqual(rc, 2)
        self.assertFalse([q for q in ex.queries if q[0] == "curl"])
