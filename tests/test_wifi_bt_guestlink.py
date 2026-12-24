"""Host tests of tools/wifi_bt/guestlink: wire first, Wi-Fi when the wire is silent, back again.

No guest and no real address: the two links are listeners on loopback, airssh / airscp and the
address finder are stubs that record how they were called."""
import os
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools/wifi_bt/guestlink"

STUB = """#!/bin/bash
{ echo "TOOL $(basename "$0")"; echo "VIA ${AGX_GUEST_VIA:-unset}"; for a in "$@"; do echo "ARG $a"; done; } >> "$STUB_LOG"
[ -n "${STUB_SLEEP:-}" ] && { echo "PID $$" >> "$STUB_LOG"; exec sleep "$STUB_SLEEP"; }
cat
echo "stub-err" >&2
exit "${STUB_RC:-0}"
"""


class Listener:
    """A loopback 'sshd'. mode: banner (healthy), mute (accepts, says nothing)."""

    def __init__(self, port=0, mode="banner"):
        self.mode, self.hits, self.stop = mode, 0, False
        self.s = socket.socket()
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.s.bind(("127.0.0.1", port))
        self.s.listen(16)
        self.s.settimeout(0.05)
        self.port = self.s.getsockname()[1]
        self.held = []
        self.t = threading.Thread(target=self.run, daemon=True)
        self.t.start()

    def run(self):
        while not self.stop:
            try:
                c, _ = self.s.accept()
            except OSError:
                continue
            self.hits += 1
            if self.mode == "banner":
                try:
                    c.sendall(b"SSH-2.0-stub\r\n")
                except OSError:
                    pass
                c.close()
            else:
                self.held.append(c)

    def close(self):
        self.stop = True
        self.t.join()
        for c in self.held:
            c.close()
        self.s.close()


class GuestLink(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = Path(self.tmp.name)
        for n in ("airssh", "airscp"):
            p = self.d / n
            p.write_text(STUB)
            p.chmod(p.stat().st_mode | stat.S_IXUSR)
        self.log = self.d / "stub.log"
        self.target = self.d / "wifi-target"
        self.wire, self.wifi = Listener(), Listener()
        self.target.write_text("user@127.0.0.1\n")
        self.env = {
            "PATH": os.environ["PATH"], "HOME": str(self.d), "STUB_LOG": str(self.log),
            "AGX_GUEST_SSH": "user@127.0.0.1",
            "GUESTLINK_TOOLS": str(self.d), "GUESTLINK_STATE": str(self.d / "state"),
            "GUESTLINK_LOG": str(self.d / "link.log"), "GUESTLINK_WIFI_TARGET": str(self.target),
            "GUESTLINK_WIRE_PORT": str(self.wire.port), "GUESTLINK_WIFI_PORT": str(self.wifi.port),
            "GUESTLINK_TIMEOUT_S": "0.4", "GUESTLINK_FRESH_S": "0", "GUESTLINK_HOLD_S": "0",
            "GUESTLINK_FINDER": "none",
        }

    def tearDown(self):
        for l in (self.wire, self.wifi):
            if not l.stop:
                l.close()
        self.tmp.cleanup()

    def call(self, name, *args, stdin=b"", **env):
        e = dict(self.env, **{k: str(v) for k, v in env.items()})
        if self.log.exists():
            self.log.unlink()
        r = subprocess.run([str(TOOL / name), *args], input=stdin, capture_output=True, env=e, timeout=20)
        self.calls = self.log.read_text().splitlines() if self.log.exists() else []
        return r

    def via(self):
        return [l[4:] for l in self.calls if l.startswith("VIA ")]

    def journal(self):
        p = self.d / "link.log"
        return p.read_text() if p.exists() else ""

    def test_wire_first_and_transparent(self):
        r = self.call("airssh", "-o", "ConnectTimeout=8", 'cmd /c echo "a b"', stdin=b"in\x00put", STUB_RC=7)
        self.assertEqual((r.returncode, r.stdout, r.stderr), (7, b"in\x00put", b"stub-err\n"))
        self.assertEqual(self.via(), ["wire"])
        self.assertEqual([l for l in self.calls if l.startswith("ARG")],
                         ["ARG -o", "ARG ConnectTimeout=8", 'ARG cmd /c echo "a b"'])
        self.assertEqual(self.wifi.hits, 0)          # a healthy wire never touches the Wi-Fi

    def test_scp_goes_to_airscp(self):
        self.wire.close()
        self.call("airscp", "x", "user@host:C:/y")
        self.assertEqual(self.calls[0], "TOOL airscp")
        self.assertEqual(self.via(), ["wifi"])

    def test_fallback_and_back(self):
        self.call("airssh", "a")
        port = self.wire.port
        self.wire.close()
        self.call("airssh", "b")
        self.assertEqual(self.via(), ["wifi"])
        self.wire = Listener(port)
        self.call("airssh", "c")
        self.assertEqual(self.via(), ["wire"])
        j = self.journal().splitlines()
        self.assertEqual([l.split(" ", 1)[1] for l in j],
                         ["GUESTLINK none->wire", "GUESTLINK wire->wifi", "GUESTLINK wifi->wire"])

    def test_wire_that_accepts_but_says_nothing_is_silent(self):
        port = self.wire.port
        self.wire.close()
        self.wire = Listener(port, mode="mute")
        self.call("airssh", "a")
        self.assertEqual(self.via(), ["wifi"])

    def test_command_runs_once_even_when_it_fails(self):
        r = self.call("airssh", "start", STUB_RC=255)
        self.assertEqual(r.returncode, 255)
        self.assertEqual(len(self.via()), 1)          # never repeated on the other link

    def test_both_silent_behaves_as_today(self):
        self.wire.close()
        self.wifi.close()
        r = self.call("airssh", "a", STUB_RC=255)
        self.assertEqual((r.returncode, self.via()), (255, ["wire"]))

    def test_hold_skips_the_dead_wire(self):
        self.wire.close()
        self.call("airssh", "a", GUESTLINK_HOLD_S=60)
        self.wire = Listener(self.wire.port)
        self.call("airssh", "b", GUESTLINK_HOLD_S=60)
        self.assertEqual((self.via(), self.wire.hits), (["wifi"], 0))
        self.call("airssh", "c", GUESTLINK_HOLD_S=0)
        self.assertEqual(self.via(), ["wire"])

    def test_hold_does_not_stick_to_a_dead_wifi(self):
        port = self.wire.port
        self.wire.close()
        self.call("airssh", "a", GUESTLINK_HOLD_S=60)
        self.wifi.close()
        self.wire = Listener(port)
        self.call("airssh", "b", GUESTLINK_HOLD_S=60)
        self.assertEqual(self.via(), ["wire"])

    def test_fresh_wire_is_not_probed_again(self):
        self.call("airssh", "a", GUESTLINK_FRESH_S=60)
        n = self.wire.hits
        self.call("airssh", "b", GUESTLINK_FRESH_S=60)
        self.assertEqual((self.wire.hits, self.via()), (n, ["wire"]))

    def test_state_from_the_future_or_garbage_is_ignored(self):
        for text in ("wifi %d\n" % (time.time() + 9999), "junk", ""):
            (self.d / "state").write_text(text)
            self.call("airssh", "a", GUESTLINK_HOLD_S=60, GUESTLINK_FRESH_S=60)
            self.assertEqual(self.via(), ["wire"], text)

    def test_forced_link_is_respected_without_a_probe(self):
        for via in ("wifi", "wire"):
            self.call("airssh", "a", AGX_GUEST_VIA=via)
            self.assertEqual(self.via(), [via])
        self.assertEqual((self.wire.hits, self.wifi.hits), (0, 0))

    def test_finder_runs_when_the_target_is_missing_and_is_rate_limited(self):
        self.wire.close()
        self.target.unlink()
        f = self.d / "finder.py"
        f.write_text("import sys,pathlib\n"
                     "p=pathlib.Path(sys.argv[sys.argv.index('--target')+1])\n"
                     "c=pathlib.Path(str(p)+'.count'); c.write_text(c.read_text()+'x' if c.exists() else 'x')\n"
                     "p.write_text('user@127.0.0.1') if len(c.read_text())>1 else sys.exit(1)\n")
        count = Path(str(self.target) + ".count")
        env = dict(GUESTLINK_FINDER=f, GUESTLINK_FIND_EVERY_S=60)
        self.call("airssh", "a", **env)
        self.assertEqual((self.via(), count.read_text()), (["wire"], "x"))
        self.call("airssh", "b", **env)
        self.assertEqual(count.read_text(), "x")      # not a sweep per command
        env["GUESTLINK_FIND_EVERY_S"] = 0
        self.call("airssh", "c", **env)
        self.assertEqual((self.via(), count.read_text()), (["wifi"], "xx"))

    def test_alarm_kills_the_transfer_not_only_the_wrapper(self):
        # The kits run  perl -e 'alarm N; exec @ARGV' <tool> ...  : the pid must stay the same.
        e = dict(self.env, STUB_SLEEP="30")
        t0 = time.time()
        r = subprocess.run(["perl", "-e", "alarm 2; exec @ARGV", str(TOOL / "airssh"), "x"], env=e, timeout=20)
        self.assertEqual(r.returncode, -signal.SIGALRM)
        self.assertLess(time.time() - t0, 10)
        pid = int([l for l in self.log.read_text().splitlines() if l.startswith("PID")][0].split()[1])
        with self.assertRaises(ProcessLookupError):
            os.kill(pid, 0)

    def test_status_and_no_address_anywhere(self):
        self.wire.close()
        self.call("airssh", "a")
        r = self.call("guestlink.py", "status")
        self.assertRegex(r.stdout.decode(), r"^GUESTLINK wire=silent wifi=ok use=wifi\n$")
        self.assertEqual(r.returncode, 0)
        for text in (self.journal(), (self.d / "state").read_text(), r.stdout.decode()):
            self.assertNotIn("127.0.0.1", text)
            self.assertNotIn("user", text)

    def test_missing_setup_falls_back_to_the_plain_tool(self):
        # No wired address known: nothing to judge, so behave exactly as the plain tool.
        e = {k: v for k, v in self.env.items() if k != "AGX_GUEST_SSH"}
        r = subprocess.run([str(TOOL / "airssh"), "a"], input=b"", capture_output=True, env=e, timeout=20)
        self.assertEqual((r.returncode, self.log.read_text().splitlines()[1]), (0, "VIA wire"))

    def test_sources_carry_no_address(self):
        import re
        for p in TOOL.iterdir():
            if p.is_file():
                hits = [h for h in re.findall(r"\b\d{1,3}(?:\.\d{1,3}){3}\b", p.read_text())]
                self.assertEqual(hits, [], p.name)
                self.assertNotIn("/Users/", p.read_text(), p.name)


class Checkout(unittest.TestCase):
    def test_executable_in_git(self):
        # core.fileMode is off here: a lost x bit is invisible until a fresh checkout breaks the kits
        root = Path(__file__).resolve().parents[1]
        out = subprocess.run(["git", "-C", str(root), "ls-files", "-s", "tools/wifi_bt/guestlink"],
                             capture_output=True, text=True, check=True).stdout.split("\n")
        modes = {l.split("\t")[1].rsplit("/", 1)[1]: l.split()[0] for l in out if l}
        self.assertEqual(modes, {"airscp": "120000", "airssh": "120000", "guestlink.py": "100755"})


if __name__ == "__main__":
    unittest.main()
