"""Host tests of tools/wifi_bt/tput_server.py (WIFI-DONE-PLAN D3/D4): one-run lifetime, no
wildcard bind, counts-only output, and the three stream modes on loopback, including plain
`nc` as the client (the macOS reference procedure)."""
import importlib.util
import io
import json
import shutil
import socket
import subprocess
import sys
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("tput_server", ROOT / "tools/wifi_bt/tput_server.py")
tput = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tput)


class _Run:
    """Server on 127.0.0.1, port chosen by the kernel, output captured."""

    def __init__(self, run_seconds=6, max_conn=2):
        self.out = io.StringIO()
        self.port = None
        ev = threading.Event()

        def ready(p):
            self.port = p
            ev.set()

        self.t = threading.Thread(target=tput.run, args=("127.0.0.1", 0, run_seconds, max_conn, self.out, ready),
                                  daemon=True)
        self.started = time.monotonic()
        self.t.start()
        assert ev.wait(5)

    def records(self):
        return [json.loads(l) for l in self.out.getvalue().splitlines()]

    def stream(self):
        return [r for r in self.records() if "mode" in r]


class TputServer(unittest.TestCase):
    def test_header(self):
        self.assertEqual(tput.parse_header(b"TPUT1 up 30"), ("up", 30))
        self.assertEqual(tput.parse_header(b"TPUT1 down 500"), ("down", 120))
        self.assertEqual(tput.parse_header(b"TPUT1 echo 0"), ("echo", 1))
        for bad in (b"", b"TPUT1 up", b"TPUT2 up 3", b"TPUT1 sideways 3", b"TPUT1 up x", b"\xff\xfe"):
            self.assertIsNone(tput.parse_header(bad))

    def test_bind_refuses_wildcard_and_names(self):
        for bad in ("0.0.0.0", "::", "localhost", "example.invalid"):
            with self.assertRaises(ValueError):
                tput.check_bind_address(bad)
        self.assertEqual(tput.check_bind_address("192.168.1.10"), "192.168.1.10")

    def test_up_down_echo_and_counts_only(self):
        r = _Run(run_seconds=8, max_conn=3)
        with socket.create_connection(("127.0.0.1", r.port)) as s:
            s.sendall(b"TPUT1 up 2\n")
            blk = bytes(65536)
            try:
                while True:
                    s.sendall(blk)
            except OSError:
                pass                                 # the server closes after 2 s
        got = 0
        with socket.create_connection(("127.0.0.1", r.port)) as s:
            s.sendall(b"TPUT1 down 2\n")
            while True:
                d = s.recv(1 << 20)
                if not d:
                    break
                got += len(d)
        with socket.create_connection(("127.0.0.1", r.port)) as s:
            s.sendall(b"TPUT1 echo 2\n")
            s.sendall(b"ping-1\n")
            self.assertEqual(s.recv(64), b"ping-1\n")
        r.t.join(12)
        self.assertFalse(r.t.is_alive())
        recs = {x["mode"]: x for x in r.stream()}
        self.assertGreater(recs["up"]["bytes"], 1 << 20)
        self.assertGreater(recs["down"]["bytes"], 1 << 20)
        self.assertLessEqual(got, recs["down"]["bytes"])             # received <= handed to TCP
        self.assertEqual(recs["echo"]["bytes"], 7)
        for x in recs.values():
            self.assertLessEqual(x["seconds"], 2.5)
            self.assertLessEqual(len(x["per_sec_mbit"]), 2)
        self.assertNotIn("127.0.0.1", r.out.getvalue())                # counts and rates only

    def test_exits_at_deadline_and_stops_listening(self):
        r = _Run(run_seconds=2, max_conn=2)
        r.t.join(6)
        self.assertFalse(r.t.is_alive())
        self.assertLess(time.monotonic() - r.started, 5)
        with self.assertRaises(OSError):
            socket.create_connection(("127.0.0.1", r.port), timeout=1).close()
        self.assertEqual(r.records()[-1], {"event": "done", "streams": 0})

    def test_max_conn(self):
        r = _Run(run_seconds=4, max_conn=1)
        with socket.create_connection(("127.0.0.1", r.port)) as s:
            s.sendall(b"TPUT1 echo 1\n")
            time.sleep(0.3)
            with self.assertRaises(OSError):
                c = socket.create_connection(("127.0.0.1", r.port), timeout=1)
                c.sendall(b"TPUT1 echo 1\n")
                if not c.recv(1):
                    raise OSError("closed")
        r.t.join(8)

    @unittest.skipUnless(shutil.which("nc"), "nc not present")
    def test_plain_nc_is_a_client(self):
        r = _Run(run_seconds=8, max_conn=2)
        up = subprocess.run(["/bin/sh", "-c", '{ echo "TPUT1 up 2"; cat /dev/zero; } | nc 127.0.0.1 %d' % r.port],
                            capture_output=True, timeout=10)
        down = subprocess.run(["/bin/sh", "-c", 'echo "TPUT1 down 2" | nc 127.0.0.1 %d | wc -c' % r.port],
                              capture_output=True, timeout=10)
        r.t.join(12)
        recs = {x["mode"]: x for x in r.stream()}
        self.assertGreater(recs["up"]["bytes"], 1 << 20)
        self.assertGreater(int(down.stdout.strip() or 0), 1 << 20)
        self.assertGreater(recs["down"]["bytes"], 1 << 20)
        del up



class BindInterface(unittest.TestCase):
    """EXP2728: the server resolves its listen address from an interface name, the client
    (C#, built on the builder) binds to the Wi-Fi interface; neither prints an address."""

    def test_address_of_interface_parses_ifconfig(self):
        fake = "en0: flags=8863<UP>\n\tinet6 fe80::1%en0 prefixlen 64\n\tinet 192.168.7.20 netmask 0xffffff00\n"
        self.assertEqual(tput.address_of_interface("en0", runner=lambda a: fake), "192.168.7.20")
        with self.assertRaises(ValueError):
            tput.address_of_interface("en0", runner=lambda a: "en0: flags=0\n\tinet6 fe80::1\n")
        with self.assertRaises(ValueError):
            tput.address_of_interface("en0; rm -rf /", runner=lambda a: fake)   # name checked first

    @unittest.skipUnless(Path("/sbin/ifconfig").exists(), "no ifconfig")
    def test_real_loopback_interface(self):
        self.assertEqual(tput.address_of_interface("lo0"), "127.0.0.1")

    def test_cli_bind_if_prints_no_address(self):
        r = subprocess.run([sys.executable, str(ROOT / "tools/wifi_bt/tput_server.py"), "--bind-if", "lo0",
                            "--port", "0", "--run-seconds", "1"], capture_output=True, text=True, timeout=10)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn("127.0.0.1", r.stdout)
        self.assertIn('"event": "listening"', r.stdout)


class TputFaults(unittest.TestCase):
    """tools/wifi_bt/tput_faults.py (client testing only): the silence window stops all data,
    the reset window resets the stream; both exit by themselves."""

    def _run(self, fault, port):
        return subprocess.Popen([sys.executable, str(ROOT / "tools/wifi_bt/tput_faults.py"), "--bind", "127.0.0.1",
                                 "--port", str(port), "--run-seconds", "8", "--fault", fault, "--drop-at", "1.5",
                                 "--gap", "2"], stdout=subprocess.PIPE, text=True)

    def _free_port(self):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            return s.getsockname()[1]

    def _connect(self, port):
        for _ in range(50):
            try:
                return socket.create_connection(("127.0.0.1", port), timeout=1)
            except OSError:
                time.sleep(0.1)
        raise AssertionError("fault server did not listen")

    def test_silence_pauses_then_resumes(self):
        port = self._free_port()
        p = self._run("silence", port)
        s = self._connect(port)
        s.sendall(b"TPUT1 down 6\n")
        s.settimeout(0.5)
        t0, per = time.monotonic(), {}
        while time.monotonic() - t0 < 5.5:
            try:
                d = s.recv(1 << 16)
            except socket.timeout:
                continue
            if not d:
                break
            k = int(time.monotonic() - t0)
            per[k] = per.get(k, 0) + len(d)
        s.close()
        p.wait(15)
        self.assertGreater(per.get(0, 0), 0)
        self.assertEqual(per.get(2, 0), 0)                   # inside the gap (1.5 .. 3.5 s)
        self.assertGreater(per.get(4, 0), 0)                 # resumed

    def test_reset_resets(self):
        port = self._free_port()
        p = self._run("reset", port)
        s = self._connect(port)
        s.sendall(b"TPUT1 echo 6\n")
        s.settimeout(1)
        with self.assertRaises(OSError):
            for _ in range(60):
                s.sendall(b"x\n")
                if not s.recv(16):
                    raise OSError("closed")
                time.sleep(0.1)
        s.close()
        p.wait(15)
        self.assertIn('"reset": true', p.stdout.read())


if __name__ == "__main__":
    unittest.main()
