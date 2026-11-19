import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "usb"))
import xhci_obs_read as r  # noqa: E402

ON = "usb-xhci: observer on, 2 root ports, sample 500 ms, heartbeat 10000 ms (read-only)"


def port(n, ccs, pls, speed):
    return "usb-xhci: port%d ccs=%d ped=%d pls=%s speed=%s portsc=0x%08x" % (n, ccs, ccs, pls, speed, 0x200 | ccs)


def beat(erdp, quiet, run=1):
    return "usb-xhci: heartbeat erdp=+%d iman=+%d quiet=%d run=%d usbsts=0x%x" % (erdp, erdp, quiet, run, 0 if run else 1)


def run(lines, *extra):
    with tempfile.TemporaryDirectory() as t:
        p = Path(t) / "full.log"
        p.write_text("\n".join(["noise HV: something"] + lines) + "\n")
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            r.main([str(p), *extra])
        return out.getvalue()


class Verdicts(unittest.TestCase):
    def test_guest_alive_while_network_is_quiet(self):
        out = run([ON, port(1, 1, "U0", "HS"), port(2, 0, "RxDetect", "none"), beat(70, 0), beat(68, 0)])
        self.assertIn("VERDICT guest-alive", out)

    def test_adapter_unplugged_from_usb(self):
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), port(1, 0, "RxDetect", "none"), beat(5, 0)])
        self.assertIn("VERDICT adapter-gone", out)

    def test_guest_driver_stopped(self):
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), beat(0, 1), beat(0, 2)])
        self.assertIn("VERDICT guest-xhci-stopped", out)
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), beat(0, 1)])
        self.assertIn("VERDICT guest-alive", out)  # one quiet window is not enough
        self.assertIn("re-read", out)

    def test_controller_halted(self):
        self.assertIn("VERDICT controller-halted", run([ON, port(1, 1, "U0", "HS"), beat(0, 1, run=0)]))

    def test_no_data_and_json(self):
        self.assertIn("VERDICT no-data", run(["HV: nothing about usb"]))
        j = json.loads(run([ON, port(1, 1, "U3", "HS"), beat(3, 0)], "--json"))
        self.assertEqual(j["verdict"], "guest-alive")
        self.assertEqual(j["ports"]["1"]["pls"], "U3")

    def test_since_line_skips_an_earlier_boot(self):
        lines = [ON, port(1, 1, "U0", "HS"), beat(0, 1), beat(0, 2), ON, port(1, 1, "U0", "HS"), beat(40, 0)]
        self.assertIn("VERDICT guest-xhci-stopped", run(lines[:4]))
        self.assertIn("VERDICT guest-alive", run(lines, "--since-line", "5"))

    def test_regexes_match_the_firmware_format_strings(self):
        # m1n1 hv_usb_xhci_obs.c (030b70fa) format strings, rendered; the m1n1 tree is a submodule
        self.assertTrue(r.PORT_RE.search(port(1, 1, "U0", "HS")))
        self.assertTrue(r.HB_RE.search(beat(1, 0)))
        self.assertTrue(r.ON_RE.search(ON))


if __name__ == "__main__":
    unittest.main()
