"""Offline invariants of the J313 Windows installer.

Developer tool (tools/installer/j313_installer.py): manifest pins, hash refusal, bundle dry run.
End-user scripts (tools/installer/j313-install.sh, bootstrap.sh): plain sh, exercised with
fake macOS commands on PATH (sysctl, ioreg, diskutil, curl, hdiutil, open, sudo, python3,
git).  The fakes record every call; disk-writing subcommands fail loudly, so a dry run that
tried to write would fail the test.  Nothing here touches a disk or the network.
"""

import contextlib
import hashlib
import io
import json
import os
import plistlib
import re
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INSTALLER = ROOT / "tools" / "installer"
sys.path.insert(0, str(INSTALLER))

import j313_installer as inst  # noqa: E402

GIB = 1024 ** 3


def run_py(argv, ex):
    with contextlib.redirect_stdout(io.StringIO()):
        rc = inst.main(argv, executor=ex)
    return rc, "\n".join(ex.out)


class QuietExecutor(inst.Executor):
    def say(self, text=""):
        self.out.append(text)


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

    def test_only_the_standing_gpu_switches_are_shipped(self):
        standing = inst.load_manifest()["groups"]["driver_appleagx"]["standing_switches"]
        self.assertEqual(standing, {"Wom1CrossProcessPairs": 1, "Wom1SubmitRequeue": 1,
                                    "Wom1MpoTwoPlanes": 1, "Wom1StartPolicy": 1})
        for p in (ROOT / "tools" / "installer").rglob("*"):
            if not p.is_file() or p.suffix not in (".ps1", ".cmd", ".xml"):
                continue
            code = p.read_text(errors="replace").split("#>", 1)[-1]
            found = set(re.findall(r"Wom1[A-Za-z0-9]+", code))
            if p.name == "working-profile.ps1":
                self.assertEqual(found, set(standing), p.name)
                for name, value in standing.items():
                    self.assertIn(f"{name} = {value}", code)
            else:
                self.assertEqual(found, set(), p.name)

    def test_repo_payload_pins_match_tree(self):
        manifest = inst.load_manifest()
        for group in manifest["groups"].values():
            for item in group["files"]:
                if item["root"] == "repo":
                    self.assertEqual(inst.sha256_file(ROOT / item["path"]), item["sha256"], item["path"])

    def test_git_pins_match_their_objects(self):
        manifest = inst.load_manifest()
        items = [i for g in manifest["groups"].values() for i in g["files"] if i["root"] == "git"]
        self.assertTrue(items)
        for item in items:
            proc = subprocess.run(["git", "-C", str(ROOT), "show", f"{item['ref']}:{item['path']}"],
                                  capture_output=True)
            if proc.returncode:
                self.skipTest(f"{item['ref'][:12]} not in this clone")
            self.assertEqual(hashlib.sha256(proc.stdout).hexdigest(), item["sha256"], item["path"])

    def test_git_item_needs_a_full_commit(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = json.loads(inst.MANIFEST_PATH.read_text())
            data["groups"]["driver_appleans"]["files"][3]["ref"] = "pkg/next"
            path = Path(tmp) / "m.json"
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(inst.InstallerError, "40-hex"):
                inst.load_manifest(path)

    def test_manifest_matches_the_standing_set(self):
        st_path = inst.default_artifact_root() / ".local" / "experiments" / "STANDING.json"
        if not st_path.is_file():
            self.skipTest("STANDING.json not on this host")
        st = json.loads(st_path.read_text())
        groups = inst.load_manifest()["groups"]
        pins = {i["sha256"] for g in groups.values() for i in g["files"]}
        self.assertIn(st["standing_pair"]["m1n1"]["sha256"], pins)
        self.assertIn(st["standing_pair"]["mu"]["sha256"], pins)
        gpu = st["accepted_gpu_package"]
        self.assertEqual(groups["driver_appleagx"]["version"], gpu["version"])
        for name, digest in gpu["files"].items():
            self.assertIn(digest, pins, name)
        self.assertEqual(groups["driver_appleagx"]["standing_switches"], gpu["switches"])
        # AppleBcmWlan is the one pin newer than STANDING.json (2026-12-08, 0.1.71.2): 0.1.72.0 was
        # pinned on the architect's order after its own hardware verdict (EXP3164).
        wlan = groups["driver_applebcmwlan"]
        if wlan["version"] == st["drivers"]["AppleBcmWlan"]["version"]:
            self.assertIn(st["drivers"]["AppleBcmWlan"]["sys_sha256"], pins)
        else:
            self.assertEqual((wlan["version"], wlan["validation"]["experiments"]), ("0.1.72.0", ["EXP3164"]))
        bound = st["standard_2026_11_20"]["bound"]
        for comp in ("AppleAns", "AppleInput", "AppleKbdBacklight", "AppleBcmBt"):
            self.assertIn(bound[comp]["sys"], pins, comp)
        smc = st["standing_guest_packages"]["AppleSmc"]
        self.assertIn(smc["sys_sha256"], pins)
        self.assertEqual(groups["driver_applesmc"]["version"], smc["version"])
        bt = st["drivers"]["AppleBcmBt"]
        params = groups["driver_applebcmbt"]["standing_parameters"]
        self.assertEqual((params["RadioPolicy"], params["PersistentForVersion"], params["ClearAtShutdown"]),
                         (bt["RadioPolicy"], bt["PersistentForVersion"], bt["ClearAtShutdown"]))

    def test_pins_come_from_each_package_sha256sums(self):
        manifest = inst.load_manifest()
        root = inst.default_artifact_root()
        with_sums = [n for n, g in manifest["groups"].items() if g.get("sha256sums")]
        self.assertEqual(set(with_sums), {"driver_appleagx", "driver_applebcmwlan", "driver_applebcmbt",
                                          "driver_applesmc", "driver_appleinput", "driver_applekbdbacklight"})
        self.assertEqual(manifest["groups"]["driver_appleagx"]["sha256sums"]["sha256"],
                         "71c4c50d6a77336f8050ed5072cf1b040b81fbc536359c4ae9e1f4fe7182f96b")
        if not (root / manifest["groups"]["driver_appleagx"]["sha256sums"]["path"]).is_file():
            self.skipTest("packages not on this host")
        for name in with_sums:
            inst.check_sha256sums(name, manifest["groups"][name], root)
        bad = json.loads(json.dumps(manifest["groups"]["driver_applesmc"]))
        bad["files"][1]["sha256"] = "0" * 64
        with self.assertRaisesRegex(inst.InstallerError, "differs from"):
            inst.check_sha256sums("driver_applesmc", bad, root)

    def test_working_profile_group_documents_its_interface(self):
        group = inst.load_manifest()["groups"]["boot_working_profile"]
        self.assertIn("boot/working-profile", group["interface"])
        self.assertIn("boot_working_profile", inst.BUNDLE_LAYOUT)

    def test_bundle_groups_are_the_default_on_set(self):
        groups = inst.load_manifest()["groups"]
        on = {n for n, g in groups.items() if g["validation"]["default"] == "on"}
        self.assertEqual(on, set(inst.BUNDLE_GROUPS))
        self.assertEqual(groups["driver_appleisp"]["validation"]["default"], "off")

    def test_unvalidated_group_cannot_be_default_on(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = json.loads(inst.MANIFEST_PATH.read_text())
            data["groups"]["driver_appleaudio"]["validation"].update(state="not_validated", default="on")
            path = Path(tmp) / "m.json"
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(inst.InstallerError, "only a validated"):
                inst.load_manifest(path)

    def test_installer_scripts_never_touch_boot_policy_or_nvram(self):
        for name in ("j313-install.sh", "bootstrap.sh", "winpe/deploy.cmd",
                     "firstboot/firstboot.ps1", "firstboot/working-profile.ps1"):
            text = (INSTALLER / name).read_text(errors="replace")
            code = "\n".join(l for l in text.splitlines() if not l.lstrip().startswith(("#", "rem ", "say ")))
            self.assertIsNone(re.search(r"\b(bless|bputil|kmutil|nvram|csrutil|bcdedit /set \{bootmgr\})\b", code), name)

    def _refused(self, mutate):
        with tempfile.TemporaryDirectory() as tmp:
            data = json.loads(inst.MANIFEST_PATH.read_text())
            mutate(data)
            path = Path(tmp) / "m.json"
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(inst.InstallerError, "not_to_be_staged"):
                inst.load_manifest(path)

    def test_not_to_be_staged_list_covers_the_architect_list(self):
        deny = inst.load_manifest()["not_to_be_staged"]
        rules = json.dumps(deny["rules"])
        for needle in ('"AppleAudio", "max_version": "0.1.9.0"', '"0.1.0.5", "0.1.0.6", "0.1.0.7"', "b143e08e",
                       '"AppleBcmBt", "max_version": "0.0.11.0"', "37ad361a", "B3-09949850",
                       "PREF-d34245a9", "6447a295", "563b9817", "MUAUD001", "MUAUD002"):
            self.assertIn(needle, rules)
        self.assertTrue(deny["files"])

    def test_superseded_entries_are_refused(self):
        def version(group, ver):
            def mutate(d):
                d["groups"][group]["version"] = ver
                if d["groups"][group].get("registry"):
                    d["groups"][group]["registry"]["version"] = ver
            return mutate
        self._refused(version("driver_appleaudio", "0.1.9.0"))
        self._refused(version("driver_applesmc", "0.1.0.5"))
        self._refused(version("driver_applesmc", "0.1.0.6"))
        self._refused(version("driver_applesmc", "0.1.0.7"))
        self._refused(version("driver_applebcmbt", "0.0.11.0"))
        self._refused(version("driver_applebcmbt", "0.0.6.0"))

        def path_tag(tag):
            return lambda d: d["groups"]["driver_applekbdbacklight"]["files"][0].__setitem__(
                "path", f".local/handoff/{tag}/AppleKbdBacklight.inf")
        for tag in ("PREF-d34245a9", "B3-09949850", "MUAUD002", "MUAUD001"):
            self._refused(path_tag(tag))

        def isp_build(d):
            g = d["groups"]["driver_appleisp"]
            g.update(status="available", files=[{"root": "artifacts", "sha256": "1" * 64,
                     "path": ".local/experiments/webcam-pkg-37ad361a/stage2/AppleIsp.sys"}])
        self._refused(isp_build)

        def isp_b143(d):
            d["groups"]["driver_appleisp"]["provenance"] = "AppleIsp build b143e08e"
        self._refused(isp_b143)

        def denied_file(d):
            entry = d["not_to_be_staged"]["files"][0]
            d["groups"]["driver_appleaudio"]["files"][1]["sha256"] = entry["sha256"]
        self._refused(denied_file)

        def macho(d):
            d["groups"]["reference_assisted_working_profile"]["files"][0]["sha256"] = "6447a295" + "0" * 56
        self._refused(macho)

    def test_current_set(self):
        g = inst.load_manifest()["groups"]
        expect_on = {"driver_appleagx": "30.0.3067.0", "driver_applebcmwlan": "0.1.72.0", "driver_applebcmbt": "0.0.20.0",
                     "driver_appleans": "0.4.8.9", "driver_applesmc": "0.1.0.23", "driver_appleinput": "11.32.20.182",
                     "driver_applekbdbacklight": "11.32.13.372"}
        for name, version in expect_on.items():
            self.assertEqual(g[name]["version"], version, name)
            self.assertEqual((g[name]["validation"]["state"], g[name]["validation"]["default"]), ("validated", "on"), name)
        self.assertEqual(g["driver_appleisp"]["status"], "missing")
        self.assertEqual(g["driver_appleaudio"]["validation"]["default"], "off")
        m1n1 = g["firmware_m1n1_integration_off"]["validation"]
        self.assertEqual((m1n1["state"], m1n1["default"], m1n1["experiments"]), ("validated", "off", ["EXP2612"]))
        mu = g["firmware_mu_muint001"]["validation"]
        self.assertEqual((mu["state"], mu["default"]), ("not_validated", "off"))
        for name in ("firmware_m1n1_integration_off", "firmware_mu_muint001", "reference_assisted_working_profile"):
            self.assertNotIn(name, inst.BUNDLE_GROUPS)

    def test_registry_schemas_normalize(self):
        audio = inst.normalize_registry({"packages": {"0.1.12.15": {"sys_sha256": "a" * 64, "handoff": "d"}}})
        cam = inst.normalize_registry({"schema": 1, "packages": [{"version": "0.9.1.3", "sys_sha256": "b" * 64,
                                                                   "artifact": "e"}]})
        self.assertEqual(audio["0.1.12.15"]["version"], "0.1.12.15")
        self.assertEqual(cam["0.9.1.3"]["artifact"], "e")
        with self.assertRaises(inst.InstallerError):
            inst.normalize_registry({"nothing": 1})

    def test_registry_group_resolves_through_the_line_registry(self):
        manifest = inst.load_manifest()
        group = manifest["groups"]["driver_appleaudio"]
        try:
            record = inst.registry_record(group)
        except inst.InstallerError:
            self.skipTest("audio registry commit not in this clone")
        self.assertEqual(record["sys_sha256"], next(f["sha256"] for f in group["files"] if f["path"].endswith(".sys")))
        self.assertEqual(record["source_hash"], group["registry"]["source_hash"])
        checks = inst.verify_groups(manifest, inst.default_artifact_root(), ["driver_appleaudio"])
        self.assertTrue(all(str(c.path).find(record["directory"]) > 0 for c in checks))

    def test_registry_mismatch_is_refused(self):
        manifest = inst.load_manifest()
        group = json.loads(json.dumps(manifest["groups"]["driver_appleaudio"]))
        try:
            inst.registry_record(group)
        except inst.InstallerError:
            self.skipTest("audio registry commit not in this clone")
        group["files"][1]["sha256"] = "0" * 64
        with self.assertRaisesRegex(inst.InstallerError, "registry sys_sha256"):
            inst.check_registry_group("driver_appleaudio", group)
        group = json.loads(json.dumps(manifest["groups"]["driver_appleaudio"]))
        group["registry"]["version"] = "9.9.9.9"
        with self.assertRaisesRegex(inst.InstallerError, "no version 9.9.9.9"):
            inst.registry_record(group)

    def test_registry_block_is_validated_at_load(self):
        with tempfile.TemporaryDirectory() as tmp:
            data = json.loads(inst.MANIFEST_PATH.read_text())
            data["groups"]["driver_appleaudio"]["registry"]["ref"] = "audio/fix-candidates"
            path = Path(tmp) / "m.json"
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(inst.InstallerError, "40-hex ref"):
                inst.load_manifest(path)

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


class WinPeScriptTests(unittest.TestCase):
    deploy = (ROOT / "tools" / "installer" / "winpe" / "deploy.cmd").read_bytes()

    def test_deploy_never_selects_or_changes_partitions(self):
        text = self.deploy.decode().lower()
        for forbidden in ("diskpart", "select disk", "clean", "create partition", "delete partition",
                          "convert gpt", "set id"):
            self.assertNotIn(forbidden, text)

    def test_deploy_accepts_the_asahi_fat32_placeholder(self):
        text = self.deploy.decode()
        self.assertIn('find /i "FAT32" >nul && set "WFS=1"', text)

    def test_deploy_carries_wireless_data_before_the_format(self):
        text = self.deploy.decode()
        carry = text.index('xcopy "%S%\\j313-wireless" "X:\\j313-wireless')
        fmt = text.index("format %S% /FS:FAT32")
        back = text.index('xcopy "X:\\j313-wireless" "%W%\\ProgramData\\J313\\wireless')
        self.assertLess(carry, fmt)
        self.assertLess(fmt, back)
        self.assertIn('icacls "%W%\\ProgramData\\J313\\wireless\\secret" /inheritance:r', text)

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

    def test_firstboot_sets_the_bench_parameters(self):
        text = (ROOT / "tools" / "installer" / "firstboot" / "firstboot.ps1").read_text()
        self.assertIn("TransportOnly = 0; PublishKeyboard = 1; PublishTrackpad = 1", text)
        self.assertIn("Services\\AppleAns\\Parameters\\Device' ([ordered]@{ BounceEnable = 1 })", text)
        self.assertIn("readback", text)

    def test_firstboot_never_stages_gpu_or_backlight(self):
        text = (ROOT / "tools" / "installer" / "firstboot" / "firstboot.ps1").read_text()
        for line in text.splitlines():
            if "pnputil" in line and "add-driver" in line:
                self.assertNotRegex(line, r"AppleAgx|AppleKbdBacklight")
        self.assertIn("refusing to leave it under the install-vehicle profile", text)

    def test_working_profile_uses_the_start_policy_not_the_one_shot_arm(self):
        text = (ROOT / "tools" / "installer" / "firstboot" / "working-profile.ps1").read_text()
        head, body = text.split("#>", 1)
        self.assertNotIn("G3Armed", body)
        self.assertNotIn("DisableDDisplay", body)
        self.assertIn("lifecycle.c:364 at c7cac03a6", head)
        self.assertIn("Wom1StartPolicy = 1", body)
        order = [body.index(k) for k in ("APPL0002", "payload hash mismatch", "AppleSmc.inf", "AppleKbdBacklight.inf",
                                         "AppleBcmWlan.inf", "CountryCode", "AppleBcmBt.inf", "\nWipe-Secrets\n",
                                         "E9BE15BD2A184BFABA0C8035B3C620C58037A241", "AppleAgxRenderAdmission.inf",
                                         "Wom1StartPolicy = 1")]
        self.assertEqual(order, sorted(order))

    def test_working_profile_sets_country_and_per_machine_data(self):
        body = (ROOT / "tools" / "installer" / "firstboot" / "working-profile.ps1").read_text().split("#>", 1)[1]
        for needle in ("MacAddress = (Read-Secret 'wlan-mac.bin' 6 6)", "CalBlob = (Read-Secret 'wlan-cal.bin'",
                       "BdAddr = (Read-Secret 'bt-addr.bin' 6 6)", "CalBfBlob", "DEVPKEY_Device_Driver",
                       "-Name CountryCode -PropertyType String", "CountryCode readback failed",
                       "StartMode = 1; PersistentForVersion = '0.0.20.0'; RadioPolicy = 4; ClearAtShutdown = 1"):
            self.assertIn(needle, body)
        self.assertNotRegex(body, r"Write-(Host|Output)[^\n]*(Mac|Cal|BdAddr)")

    def test_firstboot_does_not_arm_gpu(self):
        text = (ROOT / "tools" / "installer" / "firstboot" / "firstboot.ps1").read_text()
        self.assertNotIn("G3Armed", text)
        self.assertNotIn("DisableDDisplay", text)


class BundleToolTests(unittest.TestCase):
    def test_bundle_dry_run_creates_no_directory(self):
        manifest = inst.load_manifest()
        root = inst.default_artifact_root()
        if not all(c.ok for c in inst.verify_groups(manifest, root, inst.BUNDLE_GROUPS)):
            self.skipTest("bundle artifacts not present on this host")
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "bundle"
            ex = QuietExecutor()
            rc, out = run_py(["bundle", "--out", str(out_dir)], ex)
            self.assertEqual(rc, 0, out)
            self.assertFalse(out_dir.exists())
            self.assertFalse(ex.performed)

    def test_bundle_carries_the_shell_installer(self):
        rels = [rel for _, rel in inst.PAYLOAD_SCRIPTS]
        for needed in ("j313-install.sh", "bootstrap.sh", "autounattend.xml", "deploy.cmd",
                       "firstboot/SetupComplete.cmd", "firstboot/firstboot.ps1", "firstboot/working-profile.ps1"):
            self.assertIn(needed, rels)


# --------------------------------------------------------------------------- shell harness

FAKES = {
    "sysctl": 'echo "$FAKE_MODEL"',
    "ioreg": r'''
case "$*" in
  *IODeviceTree*) node=; prev=; for a in "$@"; do [ "$prev" = -n ] && node=$a; prev=$a; done
                  cat "$FAKE/adt-$node.plist" 2>/dev/null || exit 1 ;;
  *) printf '    "target-type" = <"%s">\n' "$FAKE_TARGET" ;;
esac''',
    "diskutil": r'''
echo "diskutil $*" >>"$FAKE/calls"
if [ "$1" = info ] && [ "$2" = -plist ]; then cat "$FAKE/info-$3.plist" 2>/dev/null || exit 1; exit 0; fi
if [ "$1" = list ] && [ "$2" = -plist ]; then cat "$FAKE/list.plist"; exit 0; fi
echo "WRITE diskutil $*" >>"$FAKE/writes"; exit 1''',
    "curl": r'''
echo "curl $*" >>"$FAKE/calls"
out=; url=
while [ "$#" -gt 0 ]; do case "$1" in -o) out=$2; shift 2;; -A|-e|--max-time|--proto|--retry|-C) shift 2;; -*) shift;; *) url=$1; shift;; esac; done
case "$url" in
  *software-download/windows11arm64) cat "$FAKE/net/page.html" ;;
  *sdsbase*.js) cat "$FAKE/net/sds.js" ;;
  *mdt.js*) echo "// ok" ;;
  *getskuinformationbyproductedition*) cat "$FAKE/net/skus.json" ;;
  *GetProductDownloadLinksBySku*) cat "$FAKE/net/links.json" ;;
  https://software.download.prss.microsoft.com/*) cat "$FAKE/net/iso.bin" >"$out" ;;
  *) echo "unexpected url $url" >&2; exit 22 ;;
esac''',
    "open": r'''echo "open $*" >>"$FAKE/calls"; sleep 1; cat "$FAKE/net/iso.bin" >"$FAKE_DOWNLOADS/Win11_26H2_Russian_Arm64.iso"''',
    "hdiutil": r'''echo "WRITE hdiutil $*" >>"$FAKE/writes"; exit 1''',
    "sudo": r'''echo "WRITE sudo $*" >>"$FAKE/writes"; exit 1''',
    "python3": r'''echo "FORBIDDEN python3 $*" >>"$FAKE/writes"; exit 1''',
    # boot-policy, NVRAM and raw-disk tools must never run from the installer at all
    "bless": r'''echo "FORBIDDEN bless $*" >>"$FAKE/writes"; exit 1''',
    "bputil": r'''echo "FORBIDDEN bputil $*" >>"$FAKE/writes"; exit 1''',
    "kmutil": r'''echo "FORBIDDEN kmutil $*" >>"$FAKE/writes"; exit 1''',
    "nvram": r'''echo "FORBIDDEN nvram $*" >>"$FAKE/writes"; exit 1''',
    "csrutil": r'''echo "FORBIDDEN csrutil $*" >>"$FAKE/writes"; exit 1''',
    "newfs_msdos": r'''echo "WRITE newfs_msdos $*" >>"$FAKE/writes"; exit 1''',
    "dd": r'''echo "WRITE dd $*" >>"$FAKE/writes"; exit 1''',
    "asr": r'''echo "WRITE asr $*" >>"$FAKE/writes"; exit 1''',
    "caffeinate": r'''echo "WRITE caffeinate $*" >>"$FAKE/writes"; exit 1''',
    "git": r'''echo "FORBIDDEN git $*" >>"$FAKE/writes"; exit 1''',
}

SDS_JS = ('h=this._url+this._query.action+"?profile\\x3d606624d44113\\x26ProductEditionId\\x3d";'
          'k="https://ov-df.microsoft.com/mdt.js?instanceId\\x3d560dc9f3-1aa5-4a2f-b63c-9e18f8d0e175\\x26pageId";')


def page_html(hashes):
    rows = "".join(f"<tr><td>{lang}  64-bit</td><td>{h}</td></tr>" for lang, h in hashes.items())
    return ('<html><body><select><option value="" selected>Select</option>'
            '<option value="3816">Windows 11 (multi-edition ISO for Arm64) </option></select>'
            '<input id="endpoint-svc" type="hidden" value="https://www.microsoft.com/software-download-connector/api/"/>'
            '<script src="/foxtrot/etc.clientlibs/sds/components/content/sdsbase/v1/sdsbase/clientlibs/site.X.min.js"></script>'
            '<h3>Verify your download</h3><table><caption>Hash values for the ISO files for Each Language</caption>'
            f'<tbody>{rows}</tbody></table></body></html>')


def j313_layout(free_gib=120, with_windows=False, esp=True):
    parts = [("disk0s1", "Apple_APFS_ISC", "", 0x6000, GIB // 2),
             ("disk0s2", "Apple_APFS", "", GIB // 2 + 0x6000, 100 * GIB),
             ("disk0s4", "Apple_APFS", "", 100 * GIB + GIB // 2 + 0x6000, 5 * GIB // 2)]
    if esp:
        parts.append(("disk0s5", "EFI", "EFI - WINDO", 103 * GIB + 0x6000, 500 * 1024 * 1024))
    end = parts[-1][3] + parts[-1][4]
    if with_windows:
        parts.append(("disk0s6", "Microsoft Basic Data", "WINDOWS", end, 10 * GIB))
    rec = end + free_gib * GIB
    parts.append(("disk0s3", "Apple_APFS_Recovery", "", rec, 5 * GIB))
    return rec + 5 * GIB + 2 * 1024 * 1024, parts


SECRET_WMAC = bytes.fromhex("02aabbccddee")
SECRET_BMAC = bytes.fromhex("02aabbccddef")
SECRET_WCAL = b"WCAL" * 300
SECRET_BCAL = b"BCAL" * 40
SECRET_BCALBF = b"BCBF" * 40


def make_firmware_tree(root):
    """macOS /usr/share/firmware layout for J313 (shikoku/4378) plus a foreign board."""
    wifi = root / "wifi" / "C-4378__s-C1"
    wifi.mkdir(parents=True)
    (wifi / "honshu.trx").write_bytes(b"TRX")
    os.symlink("honshu.trx", wifi / "shikoku.trx")
    for n in ("shikoku-X3.clmb", "shikoku-X3.txcb", "shikoku.clmb", "shikoku.txcb", "kyushu-X3.clmb",
              "P-shikoku-X3_M-HRPN_V-u__m-7.5.txt", "P-shikoku-X3_M-HRPN_V-u__m-7.11.txt",
              "P-shikoku-X3_M-HRPN_V-m__m-7.11.txt", "P-shikoku-X2_M-HRPN_V-u__m-7.11.txt",
              "P-kyushu-X3_M-HRPN_V-u__m-7.11.txt"):
        (wifi / n).write_bytes(n.encode())
    bt = root / "bluetooth"
    bt.mkdir()
    for n in ("BCM4378C1_19.1.0.0_PCIE_macOS_Shikoku_OS_USI_20230101.bin",
              "BCM4378C1_19.1.0.0_PCIE_macOS_Shikoku_OS_USI_20230101.ptb",
              "BCM4378C1_19.1.0.0_PCIE_macOS_Shikoku_OS_MUR_20230101.bin",
              "BCM4378C1_19.1.0.0_PCIE_macOS_Kyushu_OS_USI_20230101.bin"):
        (bt / n).write_bytes(n.encode())


class Shell:
    """A fake macOS for one shell run: PATH shims, fake disks, fake Microsoft site, a bundle."""

    def __init__(self, tmp, model="MacBookAir10,1", target="J313", layout=None, usb=None,
                 iso=b"iso bytes", page_hash=None, links=None):
        self.tmp = Path(tmp)
        self.fake = self.tmp / "fake"
        (self.fake / "net").mkdir(parents=True)
        self.bin = self.tmp / "bin"
        self.bin.mkdir()
        for name, body in FAKES.items():
            path = self.bin / name
            path.write_text("#!/bin/sh\n" + body + "\n")
            path.chmod(path.stat().st_mode | stat.S_IEXEC)
        size, parts = layout or j313_layout()
        (self.fake / "info-disk0.plist").write_bytes(plistlib.dumps({"Size": size, "DeviceBlockSize": 4096}))
        (self.fake / "list.plist").write_bytes(plistlib.dumps({"AllDisksAndPartitions": [
            {"DeviceIdentifier": "disk0", "Partitions": [{"DeviceIdentifier": p[0]} for p in parts]}]}))
        for ident, content, name, off, psize in parts:
            (self.fake / f"info-{ident}.plist").write_bytes(plistlib.dumps(
                {"Content": content, "VolumeName": name, "PartitionMapPartitionOffset": off, "Size": psize}))
        for ident, info in (usb or {}).items():
            (self.fake / f"info-{ident}.plist").write_bytes(plistlib.dumps(info))
        net = self.fake / "net"
        (net / "iso.bin").write_bytes(iso)
        digest = page_hash or hashlib.sha256(iso).hexdigest().upper()
        (net / "page.html").write_text(page_html({"English": "8" * 64, "Russian": digest,
                                                  "English International": "B" * 64}))
        (net / "sds.js").write_text(SDS_JS)
        (net / "skus.json").write_text(json.dumps({"Skus": [
            {"Id": "27163", "Language": "Arabic", "ProductDisplayName": "W"},
            {"Id": "27190", "Language": "Russian", "ProductDisplayName": "Windows 11 ARM 64 26H2 26300.9457"}]}))
        (net / "links.json").write_text(json.dumps(links if links is not None else {
            "ProductDownloadOptions": [{"Uri": "https://software.download.prss.microsoft.com/dbazure/"
                                               "Win11_26H2_Russian_Arm64.iso?t=SECRET", "DownloadType": 2}],
            "DownloadExpirationDatetime": "2026-11-12T18:00:00Z"}))
        self.downloads = self.tmp / "Downloads"
        self.downloads.mkdir()
        self.home = self.tmp / "home"
        self.home.mkdir()
        self.bundle = self.tmp / "bundle"
        (self.bundle / "boot" / "install-vehicle").mkdir(parents=True)
        shutil.copy(INSTALLER / "j313-install.sh", self.bundle / "j313-install.sh")
        shutil.copy(INSTALLER / "winpe" / "autounattend.xml", self.bundle / "autounattend.xml")
        (self.bundle / "boot" / "install-vehicle" / "boot.bin").write_bytes(b"boot image")
        self.write_sums()
        self.adt = {"chosen": {"mac-address-wifi0": SECRET_WMAC, "mac-address-bluetooth0": SECRET_BMAC},
                    "wlan": {"module-instance": b"shikoku\x00", "wifi-antenna-sku-info": b"\x00" * 8 + b"X3\x00\x00\x00\x00\x00\x00",
                             "wifi-calibration-msf": SECRET_WCAL},
                    "bluetooth": {"bluetooth-taurus-calibration": SECRET_BCAL,
                                  "bluetooth-taurus-calibration-bf": SECRET_BCALBF}}
        for node, props in self.adt.items():
            (self.fake / f"adt-{node}.plist").write_bytes(plistlib.dumps([props]))
        self.fw = self.fake / "fw"
        make_firmware_tree(self.fw)
        self.env = dict(os.environ, PATH=f"{self.bin}:/usr/bin:/bin:/usr/sbin:/sbin", FAKE=str(self.fake),
                        FAKE_MODEL=model, FAKE_TARGET=target, FAKE_DOWNLOADS=str(self.downloads),
                        HOME=str(self.home), TMPDIR=str(self.tmp), J313_FW_ROOT=str(self.fw))

    def write_sums(self):
        lines = []
        for path in sorted(p for p in self.bundle.rglob("*") if p.is_file() and p.name != "SHA256SUMS"):
            lines.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(self.bundle)}\n")
        (self.bundle / "SHA256SUMS").write_text("".join(lines))

    def run(self, *args, script=None):
        if "--language" in args and "--country" not in args and "--no-country" not in args:
            args = (*args, "--country", "FR")
        args = tuple(a for a in args if a != "--no-country")
        proc = subprocess.run(["sh", str(script or self.bundle / "j313-install.sh"), *args],
                              capture_output=True, text=True, env=self.env, start_new_session=True, timeout=120)
        return proc.returncode, proc.stdout + proc.stderr

    def writes(self):
        path = self.fake / "writes"
        return path.read_text() if path.exists() else ""

    def calls(self):
        path = self.fake / "calls"
        return path.read_text() if path.exists() else ""


class ShellScriptTests(unittest.TestCase):
    def test_syntax(self):
        for name in ("j313-install.sh", "bootstrap.sh"):
            self.assertEqual(subprocess.run(["sh", "-n", str(INSTALLER / name)]).returncode, 0, name)

    def test_end_user_scripts_never_invoke_python_or_git(self):
        for name in ("j313-install.sh", "bootstrap.sh"):
            for number, line in enumerate((INSTALLER / name).read_text().splitlines(), 1):
                code = line.split("#", 1)[0].strip()
                if code.startswith(("say ", "echo ")):
                    continue
                self.assertIsNone(re.search(r"\b(python3?|git|brew|xcode-select|pip3?)\b", code),
                                  f"{name}:{number}: {line}")


@unittest.skipUnless(sys.platform == "darwin", "the shell installer targets macOS tools (plutil, diskutil)")
class ShellInstallerTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)

    def sh(self, **kw):
        return Shell(self._tmp.name, **kw)

    def test_plan_verifies_bundle(self):
        s = self.sh()
        rc, out = s.run("plan")
        self.assertEqual(rc, 0, out)
        self.assertIn("bundle verified", out)
        self.assertEqual(s.writes(), "")

    def test_changed_bundle_refuses(self):
        s = self.sh()
        (s.bundle / "boot" / "install-vehicle" / "boot.bin").write_bytes(b"tampered")
        rc, out = s.run("plan")
        self.assertEqual(rc, 2)
        self.assertIn("bundle file changed: boot/install-vehicle/boot.bin", out)

    def test_preflight_understands_asahi_layout(self):
        s = self.sh()
        rc, out = s.run("preflight")
        self.assertEqual(rc, 0, out)
        self.assertIn("Asahi stub disk0s4, Asahi ESP disk0s5", out)
        self.assertIn("free extent after the ESP: 120.00 GiB", out)
        self.assertEqual(s.writes(), "")

    def test_non_j313_refuses_disk_phases(self):
        for args in (("preflight",), ("partition",), ("stage-esp", "--esp", "disk0s5")):
            s = Shell(tempfile.mkdtemp(dir=self._tmp.name), model="Mac16,7", target="J616s")
            rc, out = s.run(*args)
            self.assertEqual(rc, 2, args)
            self.assertIn("runs only on a MacBookAir10,1 / J313", out)
            self.assertEqual(s.writes(), "")

    def test_layout_refusals(self):
        cases = [(j313_layout(with_windows=True), "already exists"),
                 (j313_layout(esp=False), "exactly one Asahi ESP"),
                 (j313_layout(free_gib=20), "no free extent of at least")]
        for layout, message in cases:
            s = Shell(tempfile.mkdtemp(dir=self._tmp.name), layout=layout)
            rc, out = s.run("preflight")
            self.assertEqual(rc, 2, message)
            self.assertIn(message, out)

    def test_partition_dry_run_writes_nothing(self):
        s = self.sh()
        rc, out = s.run("partition", "--install-id", "ABCDEF123456")
        self.assertEqual(rc, 0, out)
        self.assertIn("[dry-run] sudo diskutil addPartition disk0s5 MS-DOS FAT32 WINESP 512M", out)
        self.assertIn("--execute --confirm PARTITION-disk0", out)
        self.assertEqual(s.writes(), "")

    def test_execute_needs_the_exact_token(self):
        s = self.sh()
        for args in (("--execute", "partition"), ("--execute", "--confirm", "PARTITION-disk1", "partition")):
            rc, out = s.run(*args)
            self.assertEqual(rc, 2, args)
            self.assertIn("needs --confirm PARTITION-disk0", out)
        self.assertEqual(s.writes(), "")

    def test_stage_esp_dry_run_writes_nothing(self):
        s = self.sh()
        rc, out = s.run("stage-esp", "--esp", "disk0s5")
        self.assertEqual(rc, 0, out)
        self.assertIn("atomic replace", out)
        self.assertIn("WRITE-ESP-disk0s5", out)
        self.assertEqual(s.writes(), "")

    def test_working_profile_image_is_an_interface(self):
        s = self.sh()
        rc, out = s.run("stage-esp", "--esp", "disk0s5", "--profile", "working-profile")
        self.assertEqual(rc, 2)
        self.assertIn("no working-profile image", out)
        (s.bundle / "boot" / "working-profile").mkdir()
        (s.bundle / "boot" / "working-profile" / "boot.bin").write_bytes(b"working image")
        s.write_sums()
        rc, out = s.run("stage-esp", "--esp", "disk0s5", "--profile", "working-profile")
        self.assertEqual(rc, 0, out)
        self.assertIn("boot/working-profile/boot.bin", out)
        self.assertIn(hashlib.sha256(b"working image").hexdigest(), out)
        self.assertEqual(s.writes(), "")
        rc, out = s.run("stage-esp", "--esp", "disk0s5", "--profile", "bogus")
        self.assertEqual(rc, 2)

    def snapshot(self, s):
        state = {}
        for path in sorted(s.tmp.rglob("*")):
            rel = path.relative_to(s.tmp)
            if rel.parts[:1] == ("fake",) and rel.name == "calls":
                continue        # the fakes' own read log
            if path.is_dir():
                state[str(rel)] = "dir"      # directory mtimes move when the script's own temp dir comes and goes
            else:
                st = path.lstat()
                state[str(rel)] = (st.st_size, st.st_mtime_ns, hashlib.sha256(path.read_bytes()).hexdigest())
        return state

    def test_every_dry_run_writes_nothing_anywhere(self):
        usb = {"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}}
        boot = INSTALLER / "bootstrap.sh"
        cases = [
            (dict(layout=j313_layout(esp=False)), ("install", "--language", "ru", "--usb", "disk4"), None),
            (dict(), ("guided", "--language", "ru", "--usb", "disk4"), None),
            (dict(), ("stage-esp", "--esp", "disk0s5"), None),
            (dict(), ("restore-esp", "--esp", "disk0s5"), None),
            (dict(), ("partition",), None),
            (dict(), ("windows-iso", "--language", "ru"), None),
            (dict(), ("media", "--usb", "disk4", "--install-id", "ABCDEF123456", "--iso", "/x.iso"), None),
            (dict(), ("asahi-package", "--install-id", "ABCDEF123456"), None),
            (dict(), ("plan",), None),
            (dict(), ("uninstall",), None),
            (dict(layout=j313_layout(esp=False)), ("--language", "ru", "--usb", "disk4", "--bundle", "{bundle}"), boot),
            (dict(), ("--language", "ru", "--usb", "disk4", "--bundle", "{bundle}"), boot),
        ]
        for kw, args, script in cases:
            with self.subTest(args=args):
                s = Shell(tempfile.mkdtemp(dir=self._tmp.name), usb=usb, **kw)
                args = tuple(a.replace("{bundle}", str(s.bundle)) for a in args)
                before = self.snapshot(s)
                rc, out = s.run(*args, script=script)
                self.assertEqual(rc, 0, out)
                self.assertEqual(s.writes(), "")
                self.assertNotIn("[execute]", out)
                self.assertEqual(self.snapshot(s), before, "a dry run changed files")
                self.assertNotRegex(s.calls(), r"(?m)^(curl|open) ")

    def _no_secret_in(self, text):
        for secret in (SECRET_WMAC, SECRET_BMAC):
            for form in (secret.hex(), secret.hex().upper(), ":".join(f"{b:02x}" for b in secret),
                         "-".join(f"{b:02X}" for b in secret), secret.decode("latin-1")):
                self.assertNotIn(form, text)
        for blob in (SECRET_WCAL, SECRET_BCAL, SECRET_BCALBF):
            self.assertNotIn(blob[:16].decode(), text)

    def test_wireless_selects_this_machines_files_and_never_prints_secrets(self):
        s = self.sh()
        rc, out = s.run("wireless", "--country", "fr")
        self.assertEqual(rc, 0, out)
        for needle in ("board shikoku, antenna SKU X3", "C-4378__s-C1\\shikoku.trx",
                       "C-4378__s-C1\\P-shikoku-X3_M-HRPN_V-u__m-7.11.txt",
                       "C-4378__s-C1\\shikoku-X3.clmb", "C-4378__s-C1\\shikoku-X3.txcb",
                       "BCM4378C1_19.1.0.0_PCIE_macOS_Shikoku_OS_USI_20230101.bin",
                       "BCM4378C1_19.1.0.0_PCIE_macOS_Shikoku_OS_USI_20230101.ptb", "country FR",
                       "wlan-mac.bin: 6 bytes (content not shown)", "bt-cal-bf.bin: 160 bytes (content not shown)"):
            self.assertIn(needle, out)
        self.assertNotIn("kyushu", out)
        self.assertNotIn("_MUR_", out)
        self._no_secret_in(out)
        self.assertEqual(s.writes(), "")

    def test_wlan_pin_is_the_automatic_country_package(self):
        g = inst.load_manifest()["groups"]["driver_applebcmwlan"]
        self.assertEqual(g["sha256sums"]["sha256"],
                         "3a4412d466eca5880964f94b039a116688fa6b144fa9b0ce09e33a4d36e8c90e")
        sys_pin = [f["sha256"] for f in g["files"] if f["path"].endswith(".sys")]
        self.assertEqual(sys_pin, ["d40295ac11be593a467506e7cea615057ba6803e6e69aff471c984556e0adaae"])

    def test_country_defaults_to_auto_and_explicit_code_is_kept(self):
        s = self.sh()
        rc, out = s.run("wireless", "--no-country")
        self.assertEqual(rc, 0, out)
        self.assertIn("country AUTO", out)
        rc, out = s.run("wireless", "--country", "auto")
        self.assertEqual(rc, 0, out)
        self.assertIn("country AUTO", out)
        for bad in ("FRA", "F1", "OFF"):
            rc, out = s.run("wireless", "--country", bad)
            self.assertEqual(rc, 2, bad)
            self.assertIn("ISO 3166 two-letter code", out)
        s = Shell(tempfile.mkdtemp(dir=self._tmp.name))
        rc, out = s.run("--execute", "asahi-package", "--install-id", "ABCDEF123456", "--country", "AUTO")
        self.assertEqual(rc, 0, out)
        import zipfile
        with zipfile.ZipFile(s.home / "j313-windows" / "asahi" / "os" / "j313-windows-ABCDEF123456.zip") as z:
            self.assertIn(b"COUNTRY=AUTO\r\n", z.read("winesp/j313-wireless/wireless.cfg"))
        body = (ROOT / "tools" / "installer" / "firstboot" / "working-profile.ps1").read_text()
        self.assertIn("-cnotmatch '^([A-Z]{2}|AUTO)$'", body)

    def test_wireless_refuses_escaping_links(self):
        s = Shell(tempfile.mkdtemp(dir=self._tmp.name))
        chip = s.fw / "wifi" / "C-4378__s-C1"
        (chip / "shikoku-X3.clmb").unlink()
        os.symlink("../../outside.clmb", chip / "shikoku-X3.clmb")
        rc, out = s.run("wireless", "--country", "FR")
        self.assertEqual(rc, 2)
        self.assertIn("leaves its directory", out)

    def test_wireless_data_rides_in_the_asahi_package_on_this_disk_only(self):
        import zipfile
        s = self.sh()
        rc, out = s.run("--execute", "asahi-package", "--install-id", "ABCDEF123456", "--country", "FR")
        self.assertEqual(rc, 0, out)
        self._no_secret_in(out)
        base = s.home / "j313-windows" / "asahi"
        pkg = base / "os" / "j313-windows-ABCDEF123456.zip"
        self.assertEqual(stat.S_IMODE(pkg.stat().st_mode), 0o600)
        with zipfile.ZipFile(pkg) as z:
            names = set(z.namelist())
            self.assertIn("winesp/j313-wireless/wireless.cfg", names)
            self.assertEqual(z.read("winesp/j313-wireless/secret/wlan-mac.bin"), SECRET_WMAC)
            self.assertIn(b"COUNTRY=FR", z.read("winesp/j313-wireless/wireless.cfg"))
            self.assertFalse([n for n in names if n.startswith("esp/") and "j313-wireless" in n])

    def test_iso_is_a_manual_step_by_default(self):
        s = self.sh()
        rc, out = s.run("windows-iso", "--language", "ru")
        self.assertEqual(rc, 0, out)
        self.assertIn("MANUAL STEP: download 'Windows 11 (multi-edition ISO for Arm64)' in Russian", out)
        self.assertNotIn("GetProductDownloadLinksBySku", out)
        self.assertEqual(s.calls().count("curl"), 0)

    def test_iso_hash_from_the_user_needs_no_network(self):
        s = self.sh()
        iso = s.tmp / "Win11_26H2_Russian_Arm64.iso"
        iso.write_bytes(b"manual iso")
        good = hashlib.sha256(b"manual iso").hexdigest()
        rc, out = s.run("--execute", "windows-iso", "--language", "ru", "--accept-microsoft-terms",
                        "--iso", str(iso), "--iso-sha256", good)
        self.assertEqual(rc, 0, out)
        self.assertIn(f"verified {iso}", out)
        self.assertEqual(s.calls().count("curl"), 0)
        rc, out = s.run("--execute", "windows-iso", "--language", "ru", "--accept-microsoft-terms",
                        "--iso", str(iso), "--iso-sha256", "0" * 64)
        self.assertEqual(rc, 2)
        self.assertIn("refusing to use it", out)
        rc, out = s.run("--execute", "windows-iso", "--language", "ru", "--accept-microsoft-terms",
                        "--iso", str(iso), "--iso-sha256", "xyz")
        self.assertEqual(rc, 2)

    def test_media_refuses_internal_disk(self):
        s = self.sh(usb={"disk0": {"Internal": True, "Removable": False, "Ejectable": False, "Size": 500 * GIB}})
        rc, out = s.run("media", "--usb", "disk0", "--install-id", "ABCDEF123456", "--iso", "/x.iso")
        self.assertEqual(rc, 2)
        self.assertIn("internal or not removable", out)
        self.assertEqual(s.writes(), "")

    def test_media_dry_run_writes_nothing(self):
        s = self.sh(usb={"disk4": {"Internal": False, "Removable": True, "Ejectable": True,
                                   "Size": 32 * GIB, "MediaName": "USB stick"}})
        rc, out = s.run("media", "--usb", "disk4", "--install-id", "ABCDEF123456", "--iso", "/x.iso")
        self.assertEqual(rc, 0, out)
        self.assertIn("[dry-run] diskutil eraseDisk ExFAT J313WININST GPT disk4", out)
        self.assertEqual(s.writes(), "")

    def test_windows_iso_dry_run_has_no_network(self):
        s = self.sh()
        rc, out = s.run("windows-iso", "--language", "ru")
        self.assertEqual(rc, 0, out)
        self.assertNotIn("curl", s.calls())
        self.assertIn("would ask you to read the terms", out)

    def test_unknown_language_refuses(self):
        rc, out = self.sh().run("windows-iso", "--language", "klingon")
        self.assertEqual(rc, 2)
        self.assertIn("unknown language", out)

    def test_execute_without_terms_and_without_terminal_refuses(self):
        s = self.sh()
        rc, out = s.run("--execute", "windows-iso", "--language", "ru")
        self.assertEqual(rc, 2)
        self.assertIn("--accept-microsoft-terms yourself", out)
        self.assertNotIn("curl", s.calls())

    def test_api_download_is_verified_against_microsofts_hash(self):
        s = self.sh()
        rc, out = s.run("--execute", "windows-iso", "--language", "ru", "--method", "api", "--accept-microsoft-terms",
                        "--downloads", str(s.downloads))
        self.assertEqual(rc, 0, out)
        self.assertIn("Microsoft SKU 27190", out)
        self.assertIn("verified", out)
        self.assertNotIn("SECRET", out)
        self.assertTrue((s.downloads / "Win11_26H2_Russian_Arm64.iso").exists())
        self.assertIn("ProductEditionId=3816", s.calls())
        self.assertIn("SKU=27190", s.calls())

    def test_hash_mismatch_refuses(self):
        s = self.sh(page_hash="C" * 64)
        rc, out = s.run("--execute", "windows-iso", "--language", "ru", "--method", "api", "--accept-microsoft-terms",
                        "--downloads", str(s.downloads))
        self.assertEqual(rc, 2)
        self.assertIn("refusing to use it", out)

    def test_sentinel_reject_falls_back_to_browser(self):
        s = self.sh(links={"Errors": [{"Key": "ErrorSettings.SentinelReject", "Value": "715-123130"}]})
        rc, out = s.run("--execute", "windows-iso", "--language", "ru", "--method", "api", "--accept-microsoft-terms",
                        "--downloads", str(s.downloads), "--timeout-min", "1")
        self.assertEqual(rc, 0, out)
        self.assertIn("falling back to the official page", out)
        self.assertIn("open https://www.microsoft.com/ru-ru/software-download/windows11arm64", s.calls())

    def test_links_probe(self):
        s = self.sh()
        rc, out = s.run("windows-iso", "--language", "ru", "--links-only", "--accept-microsoft-terms")
        self.assertEqual(rc, 0, out)
        self.assertIn("H10 PASS", out)
        self.assertNotIn("SECRET", out)
        self.assertEqual(list(s.downloads.iterdir()), [])
        s2 = Shell(tempfile.mkdtemp(dir=self._tmp.name), links={"Errors": [{"Key": "ErrorSettings.SentinelReject"}]})
        rc, out = s2.run("windows-iso", "--language", "ru", "--links-only", "--accept-microsoft-terms")
        self.assertEqual(rc, 1)
        self.assertIn("H10 FAIL", out)

    def test_wim_editions(self):
        xml = ('﻿<WIM><IMAGE INDEX="1"><NAME>Windows 11 Home</NAME></IMAGE>'
               '<IMAGE INDEX="6"><NAME>Windows 11 Pro</NAME></IMAGE></WIM>').encode("utf-16-le")
        header = bytearray(208)
        header[:8] = b"MSWIM\x00\x00\x00"
        struct.pack_into("<QQQ", header, 0x48, len(xml), 208, len(xml))
        s = self.sh()
        wim = s.tmp / "install.wim"
        wim.write_bytes(bytes(header) + xml)
        rc, out = s.run("editions", "--wim", str(wim))
        self.assertEqual(rc, 0, out)
        self.assertEqual(out.strip().splitlines(), ["1\tWindows 11 Home", "6\tWindows 11 Pro"])
        wim.write_bytes(b"\0" * 300)
        rc, out = s.run("editions", "--wim", str(wim))
        self.assertEqual(rc, 2)

    def test_guided_dry_run_writes_nothing(self):
        s = self.sh(usb={"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}})
        rc, out = s.run("guided", "--language", "ru", "--usb", "disk4")
        self.assertEqual(rc, 0, out)
        for phase in ("Phase D", "Phase E", "Phase F", "Phase W", "Phase G"):
            self.assertIn(phase, out)
        self.assertEqual(s.writes(), "")

    def test_guided_execute_without_terminal_refuses_before_writing(self):
        s = self.sh(usb={"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}})
        rc, out = s.run("--execute", "guided", "--language", "ru", "--usb", "disk4")
        self.assertEqual(rc, 2)
        self.assertIn("needs a terminal", out)
        self.assertEqual(s.writes(), "")

    def test_bootstrap_dry_run_and_refusals(self):
        usb = {"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}}
        s = self.sh(layout=j313_layout(esp=False), usb=usb)
        rc, out = s.run("--language", "ru", "--usb", "disk4", "--bundle", str(s.bundle),
                        script=INSTALLER / "bootstrap.sh")
        self.assertEqual(rc, 0, out)
        self.assertIn("2. path: install", out)
        self.assertIn("Phase A2: official Asahi installer", out)
        self.assertNotIn("[execute]", out)
        rc, out = s.run("--language", "ru", "--usb", "disk4", "--execute", script=INSTALLER / "bootstrap.sh")
        self.assertEqual(rc, 2)
        self.assertIn("no release bundle source", out)
        self.assertEqual(s.writes(), "")
        self.assertNotIn("curl", s.calls())

    def test_bootstrap_uses_guided_when_asahi_entry_exists(self):
        s = self.sh(usb={"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}})
        rc, out = s.run("--language", "ru", "--usb", "disk4", "--bundle", str(s.bundle),
                        script=INSTALLER / "bootstrap.sh")
        self.assertEqual(rc, 0, out)
        self.assertIn("2. path: guided", out)
        self.assertEqual(s.writes(), "")

    def test_bootstrap_release_download_is_hash_pinned(self):
        text = (INSTALLER / "bootstrap.sh").read_text()
        self.assertIn("J313_RELEASE_SHA256 must pin the release archive", text)
        self.assertIn("release archive SHA-256 mismatch", text)
        self.assertNotIn("alx.sh", text)

    def test_asahi_package_matches_the_asahi_installer_format(self):
        import zipfile
        s = self.sh()
        rc, out = s.run("--execute", "asahi-package", "--install-id", "ABCDEF123456")
        self.assertEqual(rc, 0, out)
        base = s.home / "j313-windows" / "asahi"
        data = json.loads((base / "installer_data.json").read_text())
        (entry,) = data["os_list"]
        self.assertEqual(entry["boot_object"], "m1n1.bin")
        self.assertEqual(entry["next_object"], "m1n1/boot.bin")
        self.assertEqual(entry["supported_fw"], ["13.5"])
        names = [p["name"] for p in entry["partitions"]]
        self.assertEqual(names, ["EFI", "WINESP", "WINDOWS"])
        self.assertEqual([p["type"] for p in entry["partitions"]].count("EFI"), 1)
        self.assertTrue(entry["partitions"][2]["expand"])
        self.assertTrue(all(p["format"] == "fat" for p in entry["partitions"]))
        with zipfile.ZipFile(base / "os" / entry["package"]) as pkg:
            files = set(pkg.namelist())
            self.assertIn("esp/m1n1/boot.bin", files)
            self.assertEqual(pkg.read("esp/m1n1/boot.bin"), b"boot image")
            for d in ("winesp", "windows"):
                self.assertIn(b"INSTALL_ID=ABCDEF123456", pkg.read(f"{d}/J313-TARGET.txt"))
            self.assertFalse([n for n in files if n.startswith("__MACOSX") or "/._" in n])

    def test_install_dry_run_writes_nothing(self):
        s = self.sh(usb={"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}})
        rc, out = s.run("install", "--language", "ru", "--usb", "disk4")
        self.assertEqual(rc, 0, out)
        for phase in ("Phase W", "Phase G", "Phase A1", "Phase A2", "RUN-ASAHI"):
            self.assertIn(phase, out)
        self.assertEqual(s.writes(), "")
        self.assertNotIn("curl", s.calls())
        self.assertFalse((s.home / "j313-windows").exists())

    def test_install_refuses_on_other_macs_and_without_terminal(self):
        s = Shell(tempfile.mkdtemp(dir=self._tmp.name), model="Mac16,7", target="J616s")
        rc, out = s.run("install", "--language", "ru", "--usb", "disk4")
        self.assertEqual(rc, 2)
        s2 = self.sh(usb={"disk4": {"Internal": False, "Removable": True, "Ejectable": True, "Size": 32 * GIB}})
        rc, out = s2.run("--execute", "install", "--language", "ru", "--usb", "disk4")
        self.assertEqual(rc, 2)
        self.assertEqual(s2.writes(), "")

    def test_install_refuses_when_windows_volumes_exist(self):
        s = self.sh(layout=j313_layout(with_windows=True))
        rc, out = s.run("install", "--language", "ru", "--usb", "disk4")
        self.assertEqual(rc, 2)
        self.assertIn("already exists", out)

    def test_asahi_runs_only_after_its_token(self):
        text = (INSTALLER / "j313-install.sh").read_text()
        body = text[text.index("asahi_run() {"):text.index("install_all() {")]
        self.assertLess(body.index('need_token "RUN-ASAHI"'), body.index("sudo -E ./install.sh"))


if __name__ == "__main__":
    unittest.main()
