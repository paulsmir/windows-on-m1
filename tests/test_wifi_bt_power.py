"""Wireless port vs. SSD power ownership (offline).

Catches: a machine row whose shared power domains (wireless port ancestors that the
SSD also depends on) are not on the guest-lifetime-on list; an m1n1 change that makes
pcie_shutdown() touch PMGR, or calls it from a runtime path after guest start, or
powers down / resets an APCIE or ANS domain outside the pre-guest NVMe code.
"""
import json
import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TABLE = json.loads((ROOT / "config/wireless-machines.json").read_text())


def closure(parents, leaves):
    seen, todo = set(), list(leaves)
    while todo:
        n = todo.pop()
        if n not in seen:
            seen.add(n)
            todo += parents.get(n, [])
    return seen


def m1n1_src():
    cand = [ROOT / "m1n1_windows/src"]
    try:
        common = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--git-common-dir"],
                                capture_output=True, text=True, check=True).stdout.strip()
        cand.append((ROOT / common).resolve().parent / "m1n1_windows/src")
    except (OSError, subprocess.CalledProcessError):
        pass
    for c in cand:
        if (c / "pcie.c").is_file():
            return c
    return None


def function_body(text, name):
    m = re.search(r"^int\s+" + name + r"\s*\(void\)\s*\{", text, re.M)
    if not m:
        return None
    depth, i = 1, m.end()
    while depth and i < len(text):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
    return text[m.end():i]


class PowerOwnership(unittest.TestCase):
    def test_shared_domains_stay_on_for_the_guest_lifetime(self):
        for name, row in TABLE["machines"].items():
            pw = row["power"]
            wl = closure(pw["parents"], [pw["wireless_leaf"]])
            st = closure(pw["parents"], pw["storage_leaves"])
            self.assertEqual(set(pw["wireless_domains"]), wl, name)
            self.assertEqual(set(pw["shared_with_storage"]), wl & st, name)
            self.assertTrue(wl | st <= set(pw["guest_lifetime_on"]), name)
            for scope in pw["wireless_reset_scope"]:
                self.assertNotRegex(scope.lower(), r"pmgr|power domain|controller|rc\b", name)


class M1n1Static(unittest.TestCase):
    def setUp(self):
        self.src = m1n1_src()
        if self.src is None:
            self.skipTest("m1n1 source not checked out")

    def test_pcie_shutdown_makes_no_pmgr_call(self):
        body = function_body((self.src / "pcie.c").read_text(), "pcie_shutdown")
        self.assertIsNotNone(body)
        self.assertNotIn("pmgr_", body)

    def test_pcie_shutdown_only_before_guest_or_from_proxy(self):
        callers = set()
        for f in self.src.glob("*.c"):
            if f.name == "pcie.c":
                continue
            if re.search(r"\bpcie_shutdown\s*\(", f.read_text()):
                callers.add(f.name)
        self.assertEqual(callers, {"hv.c", "proxy.c"})
        hv = (self.src / "hv.c").read_text()
        body = hv[hv.index("bool hv_init(void)"):]
        body = body[:body.index("\n}\n")]
        self.assertRegex(body, r"\bpcie_shutdown\s*\(")
        self.assertEqual(len(re.findall(r"\bpcie_shutdown\s*\(", hv)), 1)

    def test_no_apcie_or_ans_power_down_outside_nvme(self):
        pat = re.compile(r"pmgr_(adt_power_disable(_index)?|reset)\s*\([^;]*?"
                         r"(apcie|APCIE|ANS2|\"ANS\"|/arm-io/ans)", re.S)
        hits = [f.name for f in self.src.glob("*.c")
                if f.name not in {"nvme.c", "pcie.c"} and pat.search(f.read_text())]
        self.assertEqual(hits, [])


if __name__ == "__main__":
    unittest.main()
