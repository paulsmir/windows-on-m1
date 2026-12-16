"""T6 (gpu-line-etw-provider-plan.md): guest trace collection.

Real bugs these invariants catch:
- a session started while wpr records or with too little disk, or with a
  provider GUID/keyword/level other than the decoder's;
- an ETL deleted on the guest before the host holds a verified copy (the
  only evidence of the run), or a fetched copy that differs from the guest
  file accepted silently;
- a failed guest step reported as success (the kit reads the verdict line).
The wrapper runs against fake ssh/scp executables that play the guest.
"""
import hashlib
import os
import pathlib
import re
import stat
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "agx_etw_collect.sh"
PS = ROOT / "scripts" / "agx-etw"
sys.path.insert(0, str(ROOT / "tools"))
import agx_etw_schema as schema  # noqa: E402

FAKE_SSH = r"""#!/usr/bin/env bash
cmd="${@: -1}"
echo "$cmd" >> "$FAKE/ssh.log"
for s in start stop clean; do
  case "$cmd" in
    *agx-etw-$s.ps1*)
      cat "$FAKE/$s.out"
      exit "$(cat "$FAKE/$s.rc" 2>/dev/null || echo 0)";;
  esac
done
exit 0
"""
FAKE_SCP = r"""#!/usr/bin/env bash
src="${@: -2:1}"; dst="${@: -1}"
echo "$src $dst" >> "$FAKE/scp.log"
case "$src" in
  *:*) cp "$FAKE/guest/$(basename "${src#*:}")" "$dst";;
esac
"""


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class CollectTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = pathlib.Path(self.tmp.name)
        self.fake = base / "fake"
        (self.fake / "guest").mkdir(parents=True)
        bindir = base / "bin"
        bindir.mkdir()
        for name, text in (("ssh", FAKE_SSH), ("scp", FAKE_SCP)):
            path = bindir / name
            path.write_text(text)
            path.chmod(path.stat().st_mode | stat.S_IEXEC)
        self.env = dict(os.environ, FAKE=str(self.fake), AGX_GUEST_SSH="guest",
                        PATH=str(bindir) + os.pathsep + os.environ["PATH"])
        self.dest = base / "out"
        for name, data in (("agxkmd.etl", b"kmd" * 1000), ("agxumd.etl", b"umd" * 100)):
            (self.fake / "guest" / name).write_bytes(data)

    def tearDown(self):
        self.tmp.cleanup()

    def guest(self, step, text, rc=0):
        (self.fake / f"{step}.out").write_text(text)
        (self.fake / f"{step}.rc").write_text(str(rc))

    def stop_text(self, files=("agxkmd.etl", "agxumd.etl")):
        lines = ["AGX_ETW_FILE %s bytes=%d sha256=%s" % (
            f, (self.fake / "guest" / f).stat().st_size, sha(self.fake / "guest" / f)) for f in files]
        return "\r\n".join(lines + ["AGX_ETW_STOPPED dir=C:\\agx-etw"]) + "\r\n"

    def run_tool(self, *args, **env):
        return subprocess.run(["bash", str(TOOL), *map(str, args)], capture_output=True,
                              text=True, env=dict(self.env, **env))

    def test_full_cycle(self):
        self.guest("start", "AGX_ETW_STARTED sessions=agxkmd,agxumd dir=C:\\agx-etw\n")
        self.assertEqual(self.run_tool("start").returncode, 0)
        self.guest("stop", self.stop_text())
        self.assertEqual(self.run_tool("stop", self.dest).returncode, 0)
        fetched = self.run_tool("fetch", self.dest)
        self.assertEqual(fetched.returncode, 0, fetched.stdout)
        self.assertEqual(fetched.stdout.count("AGX_ETW_FETCHED"), 2)
        self.assertEqual(sha(self.dest / "agxkmd.etl"), sha(self.fake / "guest" / "agxkmd.etl"))
        self.guest("clean", "AGX_ETW_CLEANED dir=C:\\agx-etw\n")
        cleaned = self.run_tool("clean", self.dest)
        self.assertEqual(cleaned.returncode, 0, cleaned.stdout)
        log = (self.fake / "ssh.log").read_text()
        self.assertIn("-KmdSha256 " + sha(self.fake / "guest" / "agxkmd.etl"), log)
        self.assertIn("-UmdSha256 " + sha(self.fake / "guest" / "agxumd.etl"), log)

    def test_bench_wrappers_replace_ssh_and_scp(self):
        # the bench's airssh takes only the remote command (it adds the host); airscp takes scp arguments
        base = pathlib.Path(self.tmp.name) / "wrap"
        base.mkdir()
        air_ssh, air_scp = base / "airssh", base / "airscp"
        air_ssh.write_text('#!/usr/bin/env bash\n[ $# -eq 1 ] || exit 9\necho "$1" >> "$FAKE/air.log"\n'
                           + FAKE_SSH.split("\n", 1)[1].replace('cmd="${@: -1}"\necho "$cmd" >> "$FAKE/ssh.log"\n',
                                                                'cmd="$1"\n'))
        air_scp.write_text(FAKE_SCP.replace('scp.log', 'airscp.log'))
        for path in (air_ssh, air_scp):
            path.chmod(path.stat().st_mode | stat.S_IEXEC)
        env = dict(AGX_GUEST_SSH_CMD=str(air_ssh), AGX_GUEST_SCP_CMD=str(air_scp))
        self.assertEqual(self.run_tool("install", **env).returncode, 0)
        self.guest("start", "AGX_ETW_STARTED sessions=agxkmd,agxumd dir=C:\\agx-etw\n")
        self.assertEqual(self.run_tool("start", AGX_ETW_KEYWORDS="0x3", **env).returncode, 0)
        self.guest("stop", self.stop_text())
        self.assertEqual(self.run_tool("stop", self.dest, **env).returncode, 0)
        fetched = self.run_tool("fetch", self.dest, **env)
        self.assertEqual(fetched.returncode, 0, fetched.stdout)
        self.guest("clean", "AGX_ETW_CLEANED dir=C:\\agx-etw\n")
        self.assertEqual(self.run_tool("clean", self.dest, **env).returncode, 0)
        air = (self.fake / "air.log").read_text()
        self.assertIn("agx-etw-start.ps1 -Dir C:/agx-etw -Keywords 0x3", air)
        self.assertIn("-KmdSha256 " + sha(self.fake / "guest" / "agxkmd.etl"), air)
        scp_log = (self.fake / "airscp.log").read_text()
        self.assertEqual(scp_log.count("guest:C:/agx-etw/bin/"), 1)  # install
        self.assertEqual(scp_log.count("guest:C:/agx-etw/agx"), 2)  # the two fetches
        self.assertFalse((self.fake / "ssh.log").exists())
        self.assertFalse((self.fake / "scp.log").exists())

    def test_remote_commands_have_no_cmd_metacharacters_outside_quotes(self):
        # EXP3176: the guest's OpenSSH shell is cmd.exe; an unquoted | in the install line made cmd run
        # "Out-Null" as a program. Every remote command of every step: no | & < > ^ outside double quotes.
        self.assertEqual(self.run_tool("install").returncode, 0)
        self.guest("start", "AGX_ETW_STARTED sessions=agxkmd,agxumd dir=C:\\agx-etw\n")
        self.assertEqual(self.run_tool("start", AGX_ETW_KEYWORDS="0x3").returncode, 0)
        self.guest("stop", self.stop_text())
        self.assertEqual(self.run_tool("stop", self.dest).returncode, 0)
        self.assertEqual(self.run_tool("fetch", self.dest).returncode, 0)
        self.guest("clean", "AGX_ETW_CLEANED dir=C:\\agx-etw\n")
        self.assertEqual(self.run_tool("clean", self.dest).returncode, 0)
        commands = [c for c in (self.fake / "ssh.log").read_text().splitlines() if c]
        self.assertEqual(len(commands), 4)  # install, start, stop, clean
        self.assertIn("New-Item -ItemType Directory -Force -Path 'C:/agx-etw/bin'", commands[0])
        for c in commands:
            outside = re.sub(r'"[^"]*"', "", c)
            self.assertEqual(c.count('"') % 2, 0, c)
            self.assertFalse(set(outside) & set("|&<>^"), c)

    def test_refused_start_fails(self):
        self.guest("start", "AGX_ETW_REFUSED wpr_recording\n", rc=1)
        out = self.run_tool("start")
        self.assertNotEqual(out.returncode, 0)
        self.assertIn("AGX_ETW_FAIL", out.stdout)
        self.guest("start", "something else\n", rc=0)
        self.assertNotEqual(self.run_tool("start").returncode, 0)

    def test_stop_needs_both_files(self):
        self.guest("stop", self.stop_text(files=("agxkmd.etl",)))
        self.assertNotEqual(self.run_tool("stop", self.dest).returncode, 0)
        self.assertFalse((self.dest / "STOP.txt").exists())

    def test_changed_guest_file_is_not_fetched_and_never_cleaned(self):
        self.guest("stop", self.stop_text())
        self.assertEqual(self.run_tool("stop", self.dest).returncode, 0)
        (self.fake / "guest" / "agxumd.etl").write_bytes(b"other")
        out = self.run_tool("fetch", self.dest)
        self.assertNotEqual(out.returncode, 0)
        self.assertIn("sha256", out.stdout)
        self.assertFalse((self.dest / "FETCHED").exists())
        self.guest("clean", "AGX_ETW_CLEANED\n")
        self.assertNotEqual(self.run_tool("clean", self.dest).returncode, 0)
        self.assertNotIn("agx-etw-clean.ps1", (self.fake / "ssh.log").read_text())

    def test_dry_run_and_missing_target(self):
        out = self.run_tool("start", AGX_ETW_DRY_RUN="1")
        self.assertEqual(out.returncode, 0)
        self.assertIn("DRY ssh guest powershell -NoProfile -ExecutionPolicy Bypass -File "
                      "C:/agx-etw/bin/agx-etw-start.ps1 -Dir C:/agx-etw -Keywords 0x1", out.stdout)
        out = self.run_tool("start", AGX_ETW_DRY_RUN="1", AGX_ETW_KEYWORDS="0x3")
        self.assertIn("-Keywords 0x3", out.stdout)
        out = self.run_tool("start", AGX_ETW_DRY_RUN="1", AGX_ETW_KEYWORDS="0xff")
        self.assertNotEqual(out.returncode, 0)
        self.assertFalse((self.fake / "ssh.log").exists())
        env = dict(self.env)
        del env["AGX_GUEST_SSH"]
        out = subprocess.run(["bash", str(TOOL), "start"], capture_output=True, text=True, env=env)
        self.assertNotEqual(out.returncode, 0)


class GuestScriptTests(unittest.TestCase):
    def test_sessions_use_the_schema_providers(self):
        start = (PS / "agx-etw-start.ps1").read_text()
        self.assertIn("Name = 'agxkmd'; Guid = '{%s}'" % schema.KMD_PROVIDER_GUID, start)
        self.assertIn("Name = 'agxumd'; Guid = '{%s}'" % schema.UMD_PROVIDER_GUID, start)
        self.assertIn("MaxMb = $KmdMaxMb; Keyword = '0x%x'" % schema.KEYWORD_JOB_TIMING, start)
        # run C (split arm, 0x3): ~200 JobDone per frame must not wrap the circular KMD file in 130 s
        self.assertIn("$KmdMaxMb = if ($Keywords -eq '0x3') { 512 } else { 64 }", start)
        self.assertIn("MaxMb = $UmdMaxMb; Keyword = $Keywords", start)
        self.assertIn("[ValidateSet('0x1', '0x3')][string]$Keywords = '0x1'", start)
        self.assertEqual(int("0x3", 16), schema.KEYWORD_JOB_TIMING | schema.KEYWORD_DISPATCH)
        # run C with E4 Submit events (schema 2): EXP3179's 151 MB UMD file for Dispatch + FrameMark
        # roughly doubles with one Submit per job, so 256 MB would wrap and lose the run's start
        self.assertIn("$UmdMaxMb = if ($Keywords -eq '0x3') { 512 } else { 16 }", start)
        self.assertEqual(schema.SCHEMA_VERSION, 2)
        self.assertIn("$Level = '%d'" % schema.LEVEL, start)
        self.assertIn("create trace $s.Name -ets -p $s.Guid $s.Keyword $Level -o $etl "
                      "-mode Circular -max $s.MaxMb -bs 256", start)

    def test_start_gates_come_before_any_session(self):
        start = (PS / "agx-etw-start.ps1").read_text()
        first = start.index("& logman.exe create trace")
        for gate in ("'recording is in progress'", "logman.exe query $s.Name -ets",
                     "$free -lt $MinFreeBytes", "stale_etl_"):
            self.assertLess(start.index(gate), first, gate)
        self.assertIn("$MinFreeBytes = 4GB + ($KmdMaxMb + $UmdMaxMb) * 1MB", start)
        self.assertLess(start.index("$KmdMaxMb = "), start.index("$MinFreeBytes = "))
        # a failed second session stops the first
        self.assertRegex(start, r"foreach \(\$name in \$started\) \{ & logman\.exe stop \$name -ets")

    def test_clean_deletes_only_after_every_hash_matched(self):
        clean = (PS / "agx-etw-clean.ps1").read_text()
        self.assertLess(clean.rindex("Get-FileHash"), clean.index("Remove-Item"))
        self.assertIn("if ($hash -ne $want[$name].ToLowerInvariant())", clean)
        stop = (PS / "agx-etw-stop.ps1").read_text()
        self.assertIn('Write-Output "AGX_ETW_FILE $($name).etl bytes=$($item.Length) sha256=$hash"', stop)

    def test_scripts_are_ascii(self):
        for path in PS.glob("*.ps1"):
            path.read_bytes().decode("ascii")
        self.assertTrue(re.match(rb"#!/usr/bin/env bash\n", TOOL.read_bytes()))


if __name__ == "__main__":
    unittest.main()
