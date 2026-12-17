"""Wom1StopReceipt v2 decoder (tools/decode_stop_receipt.py) against the KMD layout.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
3083's hardware checkpoint (remove the device while explorer holds one) is read
from Wom1StopReceipt v2 Event.Detail. A decoder whose offsets drift from
receipts.c would name the wrong refused check. This compiles the real
ADMISSION_STOP_EVENT (render_admission.h) and the ring types from receipts.c,
fills entries the way AdmissionRecordStopReceipt does and decodes them.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import decode_stop_receipt as dec  # noqa: E402

RENDER = ROOT / "drivers/apple-agx/render-admission"
SHARED = ROOT / "drivers/apple-agx/shared/include"


def block(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i) + len(end)]


class DecodeStopReceipt(unittest.TestCase):
    def test_layout_and_decode(self):
        header = (RENDER / "include/render_admission.h").read_text()
        receipts = (RENDER / "src/receipts.c").read_text()
        release = (SHARED / "apple_agx_post_display_release.h").read_text()
        event = block(header, "typedef struct _ADMISSION_STOP_EVENT {", "} ADMISSION_STOP_EVENT;")
        defines = "\n".join(l for l in header.splitlines()
                            if re.match(r"#define (ADMISSION_STOP_|ADMISSION_STOP_CALLER)", l))
        ring = block(receipts, "#define ADMISSION_STOP_RING 4u", "} ADMISSION_STOP_RECEIPT;")
        info = block(release, "typedef struct _APPLE_AGX_RELEASE_INFO {", "} APPLE_AGX_RELEASE_INFO;")
        code = r"""
#include <stdio.h>
#include <string.h>
typedef unsigned int ULONG, APPLE_AGX_SCANOUT_U32; typedef long long LONGLONG;
typedef unsigned long long APPLE_AGX_SCANOUT_U64;
""" + info + "\n" + event + "\n" + defines + "\n" + ring + r"""
int main(int argc, char **argv) {
  ADMISSION_STOP_RECEIPT r; FILE *f;
  memset(&r, 0, sizeof(r));
  r.Version = 2u; r.Bytes = sizeof(r); r.Count = 3u; r.Next = 3u;
  r.Entry[0].Sequence = 1u; r.Entry[0].Qpc = 100;
  r.Entry[0].Event.Caller = ADMISSION_STOP_CALLER_STOP; r.Entry[0].Event.Status = 0x80000011u;
  r.Entry[0].Event.Detail = ADMISSION_STOP_REFUSED_DEVICE_COUNT;
  r.Entry[1].Sequence = 2u; r.Entry[1].Event.Caller = ADMISSION_STOP_CALLER_REMOVE;
  r.Entry[2].Sequence = 3u; r.Entry[2].Event.Caller = ADMISSION_STOP_CALLER_REMOVE;
  r.Entry[2].Event.Status = 0x80000011u;
  r.Entry[2].Event.Detail = ADMISSION_STOP_REFUSED_G3 | ADMISSION_STOP_DETAIL_QUIESCED |
      ADMISSION_STOP_QUIESCE_PLATFORM | ADMISSION_STOP_DETAIL_PINNED;
  r.Entry[2].Event.Info.PhysicalAddress = 0x1122334455667788ULL;
  if (argc != 2 || !(f = fopen(argv[1], "wb"))) return 1;
  fwrite(&r, sizeof(r), 1, f); fclose(f);
  printf("%zu %zu\n", sizeof(ADMISSION_STOP_EVENT), sizeof(r));
  return 0;
}
"""
        with tempfile.TemporaryDirectory(prefix="stop-receipt-") as path:
            tmp = Path(path)
            (tmp / "c.c").write_text(code)
            built = subprocess.run(["clang", "-std=c11", "-Wall", "-Werror", str(tmp / "c.c"),
                                    "-o", str(tmp / "c")], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(tmp / "c"), str(tmp / "r.bin")], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout.split(), [str(dec.EVENT_SIZE), str(dec.SIZE)])
            state = dec.decode((tmp / "r.bin").read_bytes())
        e = state["entries"]
        self.assertEqual([x["caller"] for x in e], ["stop", "remove", "remove"])
        self.assertEqual((e[0]["refused"], e[0]["quiesced"], e[0]["status"]),
                         ("device-count", False, 0x80000011))
        self.assertEqual((e[1]["refused"], e[1]["quiesced"]), ("none", False))
        self.assertEqual((e[2]["refused"], e[2]["quiesced"], e[2]["pinned"], e[2]["quiesce_timeouts"]),
                         ("g3", True, True, ["platform"]))


if __name__ == "__main__":
    unittest.main()
