"""Host tests of tools/wifi_bt/wifi_bench_read.py (L1/T1 result readers): the sheet's rules
applied to synthetic data in the exact line formats tput_client / tput_server print."""
import importlib.util
import io
import json
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("wbr", ROOT / "tools/wifi_bt/wifi_bench_read.py")
wbr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(wbr)


def echo(p50, p95, loss=0, err=None):
    d = {"side": "client", "mode": "echo", "sent": 290, "unsent": 0, "answered": 290, "lost": 0, "late": 0,
         "loss_pct": loss, "reconnects": 0, "rtt_ms_p50": p50, "rtt_ms_p95": p95, "rtt_ms_max": p95 + 5}
    if err:
        d["error"] = err
    return d


def bulk(mode, mbit, bytes_, zero=0, err=None):
    d = {"side": "client", "mode": mode, "seconds": 30, "bytes": bytes_, "mbit_s": mbit, "zero_seconds": zero,
         "per_sec_mbit": [mbit] * 30}
    if err:
        d["error"] = err
    return d


class Reader(unittest.TestCase):
    def setUp(self):
        self.d = Path(tempfile.mkdtemp())

    def write(self, name, rows):
        p = self.d / name
        p.write_text("".join(json.dumps(r) + "\n" for r in rows) + '{"side":"client","event":"done"}\n')
        return str(p)

    def verdicts(self, items):
        return {i: v for i, v, _ in items}

    def t1_files(self, up=(300, 310, 290), down=(250, 260, 255), loaded_p50=25, loss=0, zero=0):
        files = [self.write("idle.jsonl", [echo(10, 14)])]
        srv = []
        for k, m in enumerate(up):
            b = int(m * 30e6 / 8)
            files.append(self.write(f"up{k}.jsonl", [echo(loaded_p50, 60, loss), bulk("up", m, b, zero)]))
            srv.append({"stream": 2 * k + 2, "mode": "up", "bytes": b, "mbit_s": m, "seconds": 30.0, "per_sec_mbit": []})
        for k, m in enumerate(down):
            b = int(m * 30e6 / 8)
            files.append(self.write(f"dn{k}.jsonl", [echo(loaded_p50, 60, loss), bulk("down", m, b)]))
            srv.append({"stream": 20 + k, "mode": "down", "bytes": int(b * 1.002), "mbit_s": m, "seconds": 30.0,
                        "per_sec_mbit": []})
        return files, srv

    def test_t1_pass(self):
        files, srv = self.t1_files()
        v = self.verdicts(wbr.read_t1(files, srv, phy_tx=480, phy_rx=480, rssi=-55))
        self.assertEqual(v["T1 up median"], "PASS")              # 300 / 480 = 62 %
        self.assertEqual(v["T1 down median"], "PASS")            # 255 / 480 = 53 %
        self.assertEqual(v["T1 zero_seconds"], "PASS")
        self.assertEqual(v["T1 latency under load"], "PASS")     # 25 <= 10 + 30, p95 60
        self.assertEqual(v["T1 client vs server bytes"], "PASS") # 0.2 %
        self.assertEqual(wbr.report(wbr.read_t1(files, srv, 480, 480, -55), out=io.StringIO()), 0)

    def test_t1_fail_cases(self):
        files, srv = self.t1_files(down=(200, 210, 190), loaded_p50=55, loss=2, zero=4)
        v = self.verdicts(wbr.read_t1(files, srv, phy_tx=480, phy_rx=480, rssi=-55))
        self.assertEqual(v["T1 down median"], "FAIL")            # 200 / 480 = 42 %
        self.assertEqual(v["T1 zero_seconds"], "FAIL")
        self.assertEqual(v["T1 latency under load"], "FAIL")     # p50 55 > 40, loss 2 %
        srv[0]["bytes"] = int(srv[0]["bytes"] * 1.05)
        v = self.verdicts(wbr.read_t1(files, srv, 480, 480, -55))
        self.assertEqual(v["T1 client vs server bytes"], "FAIL")

    def test_t1_not_judged_without_phy_or_weak_signal(self):
        files, srv = self.t1_files()
        self.assertEqual(self.verdicts(wbr.read_t1(files, srv))["T1 up median"], "INFO")
        self.assertEqual(self.verdicts(wbr.read_t1(files, srv, 480, 480, -72))["T1 up median"], "INFO")

    def test_receipts_reg_query_and_json(self):
        p = self.d / "r.txt"
        p.write_text("HKEY_LOCAL_MACHINE\\...\\Device Parameters\n    ScbAuthoLost    REG_DWORD    0x0\n"
                     "    StallEpisodes    REG_DWORD    0x2\n    Name    REG_SZ    x\n")
        self.assertEqual(wbr.load_receipts(str(p)), {"ScbAuthoLost": 0, "StallEpisodes": 2})
        j = self.d / "r.json"
        j.write_text(json.dumps({"ScbFallback": 1, "Note": "x"}))
        self.assertEqual(wbr.load_receipts(str(j))["ScbFallback"], 1)

    def l1_snapshots(self, fail=0, auth=10):
        before = {"DropLinkRuns": 0, "WlanDisassociations": 3, "WlanConnectTasks": 4, "WlanConnectOk": 4,
                  "WlanConnectFail": 0, "ScbAuthSent": 4, "StallEpisodes": 0, "LiveTxPosted": 9, "LiveTxStatus": 9,
                  "ScbAuthoLost": 0, "ScbFallback": 0, "ScbRepairs": 0, "ScbAuthoClear": 0}
        after = dict(before, DropLinkRuns=10, WlanDisassociations=13, WlanConnectTasks=14 + fail,
                     WlanConnectOk=14, WlanConnectFail=fail, ScbAuthSent=4 + auth, LiveTxPosted=500, LiveTxStatus=500)
        return before, after

    def test_l1_pass(self):
        b, a = self.l1_snapshots()
        drops = [{"drop_utc": str(1000 + 120 * k), "connected_utc": str(1000 + 120 * k + 7)} for k in range(10)]
        boots = [{"logon_utc": "2026-11-18T09:00:00Z", "connected_utc": "2026-11-18T09:00:12Z"}]
        q = [{"utc": str(t), "signal_pct": "72", "rx_mbps": "400", "tx_mbps": "480",
              "linkq_last": str(70 | 480 << 8), "linkq_samples": str(10 + t), "linkq_indications": "3"} for t in range(30)]
        items = wbr.read_l1(b, a, drops, boots, q)
        v = self.verdicts(items)
        self.assertTrue(all(x in ("PASS", "INFO") for x in v.values()), items)
        self.assertEqual(v["L1-b reconnect <= 15 s"], "PASS")
        self.assertEqual(v["L1-d signal vs quality (+-10)"], "PASS")

    def test_l1_w2_race_and_slow_reconnect(self):
        b, a = self.l1_snapshots(fail=1)
        drops = [{"drop_utc": "0", "connected_utc": "20"}] + [{"drop_utc": "100", "connected_utc": "105"}] * 9
        v = self.verdicts(wbr.read_l1(b, a, drops))
        self.assertEqual(v["L1-b WlanConnectFail"], "FAIL")
        self.assertEqual(v["L1-b WlanConnectTasks"], "FAIL")
        self.assertEqual(v["L1-b reconnect <= 15 s"], "FAIL")

    def test_l1_r1_residual_is_info_and_gate_fails(self):
        b, a = self.l1_snapshots()
        a["ScbFallback"] = 1
        q = [{"utc": str(t), "signal_pct": "72", "rx_mbps": "1", "tx_mbps": "1", "linkq_last": "0",
              "linkq_samples": str(10 + t), "linkq_indications": "0"} for t in range(5)]
        v = self.verdicts(wbr.read_l1(b, a, quality=q, r1_residual_expected=True))
        self.assertEqual(v["L1-d indications"], "INFO")             # 0.1.66.0: known residual
        self.assertEqual(v["gate ScbFallback"], "FAIL")
        v = self.verdicts(wbr.read_l1(b, a, quality=q))
        self.assertEqual(v["L1-d indications"], "FAIL")             # >= 0.1.67.1: R1 fixed

    def test_l1d_rate_only_without_signal_source(self):
        # EXP2728: no permission-free signal percent (netsh needs Location); the rates come from
        # Get-NetAdapter.  An empty signal column must not turn into a silent PASS.
        b, a = self.l1_snapshots()
        q = [{"utc": str(t), "signal_pct": "", "rx_mbps": "400", "tx_mbps": "480",
              "linkq_last": str(70 | 480 << 8), "linkq_samples": str(10 + t), "linkq_indications": "3"} for t in range(5)]
        v = self.verdicts(wbr.read_l1(b, a, quality=q))
        self.assertEqual(v["L1-d signal vs quality (+-10)"], "n/a")
        self.assertEqual(v["L1-d tx rate vs indicated"], "PASS")
        q[2]["tx_mbps"] = "866.7"                                # Windows still shows the association rate
        self.assertEqual(self.verdicts(wbr.read_l1(b, a, quality=q))["L1-d tx rate vs indicated"], "FAIL")

    def test_cli(self):
        files, srv = self.t1_files()
        s = self.d / "srv.jsonl"
        s.write_text("".join(json.dumps(r) + "\n" for r in srv))
        self.assertEqual(wbr.main(["t1", "--client", *files, "--server", str(s), "--phy-tx", "480", "--phy-rx", "480",
                                   "--rssi", "-55", "--json"]), 0)
        self.assertEqual(wbr.main(["l1", "--before", str(self.d / "missing.json"), "--after", "x"]), 2)


if __name__ == "__main__":
    unittest.main()
