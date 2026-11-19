"""Host tests of tools/wifi_bt/guest_wifi_find.py (sheet CABLE-FREE §2).  Addresses are from
the documentation range 192.0.2.0/24 and the MAC is a fixed fake locally administered one."""
import io
import os
import re
import socket
import stat
import sys
import tempfile
import threading
import unittest
from contextlib import redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/wifi_bt"))
import guest_wifi_find as g  # noqa: E402

MAC = bytes.fromhex("02005e100001")
IFCONFIG = "en0: flags=8863<UP>\n\tinet 192.0.2.33 netmask 0xffffff00 broadcast 192.0.2.255\n"
ARP_WITHOUT = "? (192.0.2.1) at 2:0:5e:10:0:9 on en0 ifscope [ethernet]\n"
ARP_WITH = ARP_WITHOUT + "? (192.0.2.57) at 2:0:5e:10:0:1 on en0 ifscope [ethernet]\n" \
                         "? (192.0.2.58) at (incomplete) on en0 ifscope [ethernet]\n"
IPV4 = re.compile(r"\d+\.\d+\.\d+\.\d+")


class Runner:
    def __init__(self, arps):
        self.arps = list(arps)

    def __call__(self, args, timeout=5):
        if args[0].endswith("ifconfig"):
            return IFCONFIG
        return self.arps.pop(0) if len(self.arps) > 1 else self.arps[0]


class GuestWifiFind(unittest.TestCase):
    def setUp(self):
        self.d = Path(tempfile.mkdtemp())
        self.target = self.d / "cfg/guest-wifi-target"

    def test_mac_forms(self):
        self.assertEqual(g.norm_mac("2:0:5e:10:0:1"), MAC)
        self.assertEqual(g.norm_mac("02:00:5E:10:00:01"), MAC)
        self.assertIsNone(g.norm_mac("(incomplete)"))
        self.assertIsNone(g.norm_mac("2:0:5e:10:0"))

    def test_network_and_bounded_sweep(self):
        own, net = g.iface_network("en0", Runner([ARP_WITHOUT]))
        hosts = g.sweep_hosts(own, net)
        self.assertEqual(len(hosts), 253)                    # /24 minus own, net, broadcast
        self.assertNotIn(str(own), hosts)
        import ipaddress
        with self.assertRaises(g.SetupError):
            g.sweep_hosts(own, ipaddress.IPv4Network("192.0.0.0/21"))
        with self.assertRaises(g.SetupError):
            g.iface_network("en0; rm", Runner([ARP_WITHOUT]))

    def test_find_after_sweep_writes_private_target(self):
        poked = []
        ok = g.find("en0", "u", self.target, MAC, runner=Runner([ARP_WITHOUT, ARP_WITH]),
                    poke=lambda h: poked.append(len(h)), settle=0)
        self.assertTrue(ok)
        self.assertEqual(poked, [253])
        self.assertEqual(self.target.read_text(), "u@192.0.2.57\n")
        self.assertEqual(stat.S_IMODE(os.stat(self.target).st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(os.stat(self.target.parent).st_mode) & 0o077, 0)

    def test_already_in_table_no_sweep_and_ambiguous_refused(self):
        poked = []
        self.assertTrue(g.find("en0", "u", self.target, MAC, runner=Runner([ARP_WITH]),
                               poke=lambda h: poked.append(1), settle=0))
        self.assertEqual(poked, [])
        twice = ARP_WITH + "? (192.0.2.60) at 2:0:5e:10:0:1 on en0 ifscope [ethernet]\n"
        self.target.unlink()
        self.assertFalse(g.find("en0", "u", self.target, MAC, runner=Runner([twice]), poke=lambda h: 0, settle=0))
        self.assertFalse(self.target.exists())
        self.assertFalse(g.find("en0", "u", self.target, MAC, runner=Runner([ARP_WITHOUT]), poke=lambda h: 0,
                                settle=0))

    def test_refused_inside_git_tree(self):
        (self.d / ".git").mkdir()
        with self.assertRaises(g.SetupError):
            g.find("en0", "u", self.d / "sub/target", MAC, runner=Runner([ARP_WITH]), poke=lambda h: 0, settle=0)
        repo_target = Path(__file__).resolve().parents[1] / "x-target"
        with self.assertRaises(g.SetupError):
            g.write_target(repo_target, "u@192.0.2.57")
        self.assertFalse(repo_target.exists())

    def test_check_mode(self):
        srv = socket.socket()
        srv.bind(("127.0.0.1", 0))
        srv.listen(4)
        port = srv.getsockname()[1]
        threading.Thread(target=lambda: [srv.accept()[0].close() for _ in range(2)], daemon=True).start()
        g.write_target(self.target, "u@127.0.0.1")
        same = "? (127.0.0.1) at 2:0:5e:10:0:1 on lo0 [ethernet]\n"
        other = "? (127.0.0.1) at 2:0:5e:10:0:2 on lo0 [ethernet]\n"
        self.assertTrue(g.check(self.target, MAC, port, 1.0, runner=Runner([""])))       # no entry: port decides
        self.assertTrue(g.check(self.target, MAC, port, 1.0, runner=Runner([same])))
        self.assertFalse(g.check(self.target, MAC, port, 1.0, runner=Runner([other])))   # address reassigned
        srv.close()
        self.assertFalse(g.check(self.target, None, port, 0.5, runner=Runner([""])))     # nothing listens
        self.target.write_text("garbage\n")
        with self.assertRaises(g.SetupError):
            g.check(self.target, MAC, port, 0.5, runner=Runner([""]))

    def test_main_prints_tokens_only(self):
        orig = (g.wlan_mac_stage.load, g.run_cmd, g.udp_poke, g.time.sleep)
        try:
            g.wlan_mac_stage.load = lambda: MAC
            runner = Runner([ARP_WITHOUT, ARP_WITH, ARP_WITH])
            g.run_cmd = runner
            g.udp_poke = lambda h, port=9, sock_factory=None: None
            g.time.sleep = lambda s: None
            g.find.__defaults__ = (runner, g.udp_poke, 0)
            g.neighbours.__defaults__ = (runner, None)
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = g.main(["find", "--iface", "en0", "--user", "u", "--target", str(self.target)])
            self.assertEqual(rc, 0)
            self.assertEqual(buf.getvalue(), "GUEST_WIFI_FOUND\n")
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = g.main(["find", "--iface", "en0", "--target", str(self.target)])   # no user
            self.assertEqual(rc, 2)
            self.assertIsNone(IPV4.search(buf.getvalue()))
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = g.main(["check", "--target", str(self.target), "--port", "1", "--timeout", "0.2"])
            self.assertIn(buf.getvalue(), ("GUEST_WIFI_GONE\n", "GUEST_WIFI_ALIVE\n"))
            self.assertIsNone(IPV4.search(buf.getvalue()))
        finally:
            g.wlan_mac_stage.load, g.run_cmd, g.udp_poke, g.time.sleep = orig
            g.find.__defaults__ = (g.run_cmd, g.udp_poke, 1.5)
            g.neighbours.__defaults__ = (g.run_cmd, None)


if __name__ == "__main__":
    unittest.main()
