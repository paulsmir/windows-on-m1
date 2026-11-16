"""W1a contract: the bus/firmware layer exists once (drivers/wireless/windows/bcmbus) and every
Windows wireless driver links it; no driver carries its own copy of the bus logic."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WIN = ROOT / "drivers/wireless/windows"
BUS_FUNCS = ["BcmDownload", "BcmMsgbufUp", "BcmIoctl", "BcmPreinit", "BcmScan", "BcmEvtIsr", "BcmEvtDpc"]


class SharedBus(unittest.TestCase):
    def drivers(self):
        return [p for p in WIN.iterdir() if p.is_dir() and p.name != "bcmbus" and list(p.glob("*.vcxproj"))]

    def test_every_driver_links_bcmbus(self):
        ds = self.drivers()
        self.assertTrue(ds)
        for d in ds:
            proj = next(d.glob("*.vcxproj")).read_text()
            self.assertIn(r'<ClCompile Include="..\bcmbus\BcmBus.c" />', proj, d.name)
            self.assertIn(r"..\bcmbus;", proj, d.name)

    def test_no_driver_defines_bus_functions(self):
        for d in self.drivers():
            for src in list(d.glob("*.c")) + list(d.glob("*.cpp")):
                text = src.read_text()
                for fn in BUS_FUNCS:
                    self.assertNotRegex(text, r"\n(static\s+)?\w+\s+" + fn + r"\s*\(", f"{src.name}: {fn}")

    def test_bus_functions_live_in_bcmbus(self):
        text = (WIN / "bcmbus/BcmBus.c").read_text()
        for fn in BUS_FUNCS:
            self.assertRegex(text, r"\n(static\s+)?\w+\s*\n?" + fn + r"\s*\(", fn)


if __name__ == "__main__":
    unittest.main()
