"""AppleBcmProbe version contract: PROBE_VERSION, INF DriverVer and the vcxproj Inf
TimeStamp (which overwrites DriverVer at build time) name the same revision.

Regression for 2026-11-15: rev 4 source kept TimeStamp 0.0.3.0, so the rev-4 package
would have been stamped as rev 3.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROBE = ROOT / "drivers/wireless/windows/probe"


class ProbeVersion(unittest.TestCase):
    def test_versions_agree(self):
        rev = int(re.search(r"#define PROBE_VERSION (\d+)u", (PROBE / "AppleBcmProbe.c").read_text()).group(1))
        inf = re.search(r"DriverVer=[^,]+,(\S+)", (PROBE / "AppleBcmProbe.inf").read_text()).group(1)
        stamp = re.search(r"<Inf><TimeStamp>([^<]+)</TimeStamp>", (PROBE / "AppleBcmProbe.vcxproj").read_text()).group(1)
        self.assertEqual(inf, f"0.0.{rev}.0")
        self.assertEqual(stamp, inf)


if __name__ == "__main__":
    unittest.main()
