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

    def action(self, argv, why):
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
