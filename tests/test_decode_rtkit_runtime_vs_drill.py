"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

The 3022 candidate (gpu/cand-3022-b23-rtk) carries the RTKit runtime receipt Wom1RtkitRuntimeMessages but not the H1
drill receipt Wom1FwRestartDrill (the drill commits stayed out; the cherry-pick conflict in decode_wom1_gpu_fault.py was
resolved to the runtime receipt only). One decoder must read both kinds of receipt sets correctly:
- a candidate receipt set: Wom1RtkitRuntimeMessages decoded field by field (seen, echoed, skips, pending, dropped, last
  message, per endpoint);
- an H1RD (30.0.3023.0) receipt set, which carries Wom1FwRestartDrill: the candidate decoder ignores the value it does
  not know (no exception, no drill key) and still decodes the shared receipts, and the H1RD decoder
  (db748b7bd) decodes the drill from the same file.
"""
import importlib.util
import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "decode_wom1_gpu_fault.py"
H1RD_COMMIT = "db748b7bdb18cba854cd9f5f456b90258a57e503"


def reg(values):
    lines = ["Windows Registry Editor Version 5.00", "", "[HKEY_LOCAL_MACHINE\\x]"]
    for name, data in values.items():
        lines.append('"%s"=hex:%s' % (name, ",".join("%02x" % b for b in data)))
    return "\r\n".join(lines) + "\r\n"


def runtime_receipt():
    # receipts.c AdmissionRecordRtkitRuntime: 27 ULONGs, v1, 108 bytes
    by_ep = [0] * 16
    by_ep[2], by_ep[4], by_ep[3] = 3, 2, 1
    return struct.pack("<27I", 1, 108, 6, 2, 2, 2, 0, 0, 3, 1, 0, *by_ep)


def drill_receipt():
    # render_fw_restart_drill.h ADMISSION_FW_RESTART_DRILL_RECEIPT v1: 7 + 14 + 5 ULONGs + a u64 = 112 bytes
    entry = [3, 0, 1, 1, 0, 1, 1, 0, 0x10, 1, 0, 1, 0, 1]
    return struct.pack("<7I14I5IQ", 1, 112, 2, 0, 0, 0, 0, *entry, 0xffffffff, 0, 0, 0, 0, 0)


def run(tool, path):
    r = subprocess.run([sys.executable, "-I", str(tool), str(path)], capture_output=True, text=True)
    return r.returncode, r.stdout, r.stderr


class DecoderReadsCandidateAndH1rd(unittest.TestCase):
    def test_candidate_receipt_set(self):
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d) / "cand.reg"
            p.write_text(reg({"Wom1RtkitRuntimeMessages": runtime_receipt()}))
            rc, out, err = run(TOOL, p)
        self.assertEqual(rc, 0, err)
        rt = json.loads(out)["Wom1RtkitRuntimeMessages"]
        self.assertEqual((rt["seen"], rt["echoed"], rt["skipped_buffer"], rt["skipped_other"]), (6, 2, 2, 2))
        self.assertEqual((rt["echo_pending"], rt["echo_dropped"]), (0, 0))
        self.assertEqual(rt["last"], {"endpoint": 3, "payload": "0x0000000000000001"})
        self.assertEqual(rt["seen_by_endpoint"], {"syslog": 3, "debug": 1, "ioreport": 2})

    def test_h1rd_receipt_set(self):
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d) / "h1rd.reg"
            p.write_text(reg({"Wom1FwRestartDrill": drill_receipt(), "Wom1RtkitRuntimeMessages": runtime_receipt()}))
            rc, out, err = run(TOOL, p)
            self.assertEqual(rc, 0, err)
            got = json.loads(out)
            self.assertNotIn("Wom1FwRestartDrill", got)  # not carried by the candidate: ignored, not misread
            self.assertEqual(got["Wom1RtkitRuntimeMessages"]["seen"], 6)
            # the H1RD package's own decoder reads the drill from the same file
            h1 = pathlib.Path(d) / "decode_h1rd.py"
            h1.write_bytes(subprocess.check_output(["git", "-C", str(ROOT), "show",
                                                    f"{H1RD_COMMIT}:tools/decode_wom1_gpu_fault.py"]))
            rc, out, err = run(h1, p)
        self.assertEqual(rc, 0, err)
        dr = json.loads(out)["Wom1FwRestartDrill"]
        self.assertEqual(dr["operation"], "read-entry")
        self.assertFalse(dr["refused"])
        self.assertIsNone(dr["session_result"])
        self.assertTrue(dr["entry"]["cpu_run"])


    def test_cold_stop_receipt(self):
        # receipts.c AdmissionRecordRtkitStop: ok, phase complete, 2 skipped (first ep 0x20), 1 echoed, 37 ms, stop 1
        data = struct.pack("<11I", 1, 44, 0, 5, 2, 1, 0x20, 0x00000001, 0x00420000, 37, 1)
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d) / "stop.reg"
            p.write_text(reg({"Wom1RtkitStop": data}))
            rc, out, err = run(TOOL, p)
        self.assertEqual(rc, 0, err)
        st = json.loads(out)["Wom1RtkitStop"]
        self.assertEqual((st["result"], st["stop_phase"], st["skipped"], st["echoed"]), ("ok", "complete", 2, 1))
        self.assertEqual(st["first_skipped"], {"endpoint": 0x20, "payload": "0x0042000000000001"})
        self.assertEqual((st["elapsed_ms"], st["cold_stops"]), (37, 1))

if __name__ == "__main__":
    unittest.main()
