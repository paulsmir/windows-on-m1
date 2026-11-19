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


def exits(guest, irq=26703, fiq=180827):
    return ("TTY> HV: EXITS dt_ms=10000 wfi=%d dabt=%d brk=0 icc=0 msr=0 smc=0 hvc=0 impdef=0 other=0 irq=%d fiq=%d"
            % (guest, 0, irq, fiq))


def irqstat(v857=None, n_other=3):
    vs = " ".join("v%d=%d" % (960 + i, 100 + i) for i in range(n_other))
    if v857 is not None:
        vs += " v857=%d" % v857
    return "TTY> HV: IRQSTAT dt_ms=10000 other=0 " + vs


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

    def test_quiet_event_ring_alone_is_not_a_hang(self):
        # review C1: cable out, adapter enumerated, no events, guest fine -> never "hung"
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), exits(5000), irqstat(22),
                   beat(0, 1), exits(4800), irqstat(0), beat(0, 2)])
        self.assertIn("VERDICT guest-xhci-quiet", out)
        self.assertIn("not a hang", out)
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), beat(0, 1), beat(0, 2)])
        self.assertIn("VERDICT guest-xhci-quiet", out)  # no HV lines at all: still not a hang
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), beat(0, 1)])
        self.assertIn("VERDICT guest-alive", out)  # one quiet window is not enough
        self.assertIn("re-read", out)

    def test_hang_needs_the_hypervisor_to_agree(self):
        # no guest-initiated exit in a window of the quiet span (irq/fiq are host-caused)
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), beat(0, 1), exits(0), beat(0, 2)])
        self.assertIn("VERDICT guest-hung", out)
        # two IRQSTAT windows without v857 (short list = absent means 0)
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), irqstat(None), beat(0, 1), irqstat(None), beat(0, 2)])
        self.assertIn("VERDICT guest-hung", out)
        # absent from a FULL top-8 list is unknown, not zero
        out = run([ON, port(1, 1, "U0", "HS"), beat(70, 0), irqstat(None, 8), beat(0, 1), irqstat(None, 8), beat(0, 2)])
        self.assertIn("VERDICT guest-xhci-quiet", out)
        # HV evidence from before the quiet span does not count
        out = run([ON, port(1, 1, "U0", "HS"), exits(0), beat(70, 0), exits(5000), beat(0, 1), beat(0, 2)])
        self.assertIn("VERDICT guest-xhci-quiet", out)

    def test_baseline_with_device_connected(self):
        out = run([ON, port(1, 1, "U0", "HS"), beat(68, 0), beat(70, 0), beat(72, 0)])
        self.assertIn("baseline erdp/window (device connected, controller running): min=68 median=70 max=72 over 3 windows", out)
        j = json.loads(run([ON, port(1, 0, "RxDetect", "none"), beat(3, 0)], "--json"))
        self.assertIsNone(j["erdp_baseline"])  # nothing connected: no baseline

    def test_controller_halted(self):
        self.assertIn("VERDICT controller-halted", run([ON, port(1, 1, "U0", "HS"), beat(0, 1, run=0)]))

    def test_no_data_and_json(self):
        self.assertIn("VERDICT no-data", run(["HV: nothing about usb"]))
        j = json.loads(run([ON, port(1, 1, "U3", "HS"), beat(3, 0)], "--json"))
        self.assertEqual(j["verdict"], "guest-alive")
        self.assertEqual(j["ports"]["1"]["pls"], "U3")

    def test_since_line_skips_an_earlier_boot(self):
        lines = [ON, port(1, 1, "U0", "HS"), beat(0, 1), beat(0, 2), ON, port(1, 1, "U0", "HS"), beat(40, 0)]
        self.assertIn("VERDICT guest-xhci-quiet", run(lines[:4]))
        self.assertIn("VERDICT guest-alive", run(lines, "--since-line", "5"))

    def test_regexes_match_the_firmware_format_strings(self):
        # m1n1 hv_usb_xhci_obs.c (030b70fa) format strings, rendered; the m1n1 tree is a submodule
        self.assertTrue(r.PORT_RE.search(port(1, 1, "U0", "HS")))
        self.assertTrue(r.HB_RE.search(beat(1, 0)))
        self.assertTrue(r.ON_RE.search(ON))
        # m1n1 hv_exc.c / hv_irq_stat_hv.c formats (real lines from an EXP27xx full.log)
        self.assertTrue(r.EXITS_RE.search("TTY> HV: EXITS dt_ms=10000 wfi=73336 dabt=181018 brk=0 icc=387414 msr=483 smc=0 hvc=0 impdef=1669564 other=0 irq=26703 fiq=180827"))
        self.assertTrue(r.IRQ_RE.search("TTY> HV: IRQSTAT dt_ms=10000 other=0 v960=30292 v695=146 v857=22 v865=2"))


if __name__ == "__main__":
    unittest.main()
