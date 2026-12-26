#!/usr/bin/env python3
"""Reference bytes of "swap submit" messages, made by m1n1's own builder.

    make_swap_fixture.py <m1n1 checkout> <output.json>

m1n1's src/dcp_iomfb_present.c drives the internal panel on the hardware.  The
fixture lets tests/dcp_hw_test.c compare the driver's builder with it without
an m1n1 checkout.  The four pictures are the ones of WriteSwaps() there.
"""

import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

SIZE = 0x1884
SOURCE = r"""
#include "dcp_iomfb_present.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  FILE *f = argc == 2 ? fopen(argv[1], "wb") : NULL;
  if (!f)
    return 2;
  for (uint32_t i = 0; i < 4; i++) {
    struct dcp_iomfb_present_layer l[DCP_IOMFB_J313_LAYERS];
    struct dcp_iomfb_present_request r;
    memset(l, 0, sizeof(l));
    l[0] = (struct dcp_iomfb_present_layer){
        0x12340000, 2560, 1600, 10240, DCP_IOMFB_FORMAT_BGRA,
        {0, 0, 2560, 1600}, {0, 0, 2560, 1600}, 3, false};
    if (i == 1)
      l[0] = (struct dcp_iomfb_present_layer){
          0x12340000, 1920, 1080, 7680, DCP_IOMFB_FORMAT_BGRA,
          {0, 0, 1920, 1080}, {0, 80, 2560, 1440}, 3, false};
    if (i >= 2)
      l[1] = (struct dcp_iomfb_present_layer){
          0x56780000, 640, 480, 2560, DCP_IOMFB_FORMAT_RGBA,
          {0, 0, 640, 480}, {100, 200, 640, 480}, 4, true};
    if (!dcp_iomfb_present_build_layers_v13_5(&r, l, i == 3) ||
        !dcp_iomfb_present_set_swap_id_v13_5(&r, 77 + i) ||
        fwrite(r.bytes, 1, sizeof(r.bytes), f) != sizeof(r.bytes))
      return 1;
  }
  return fclose(f) != 0;
}
"""


def sparse(blob):
    """Runs of bytes that contain something: {offset: hex}."""
    runs, at = {}, 0
    while at < len(blob):
        if blob[at] == 0:
            at += 1
            continue
        end = at
        while end < len(blob) and any(blob[end:end + 4]):
            end += 4
        end = min(end, len(blob))
        runs[f"{at:#x}"] = blob[at:end].hex()
        at = end
    return runs


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    source = Path(sys.argv[1]).resolve() / "src"
    commit = subprocess.run(["git", "-C", str(source), "rev-parse", "HEAD"], check=True,
                            capture_output=True, text=True).stdout.strip()
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        (temp / "ref.c").write_text(SOURCE)
        subprocess.run(["clang", "-std=gnu11", "-DDCP_IOMFB_PRESENT_HOST_TEST", "-I", str(source),
                        str(temp / "ref.c"), str(source / "dcp_iomfb_present.c"),
                        "-o", str(temp / "ref")], check=True)
        subprocess.run([str(temp / "ref"), str(temp / "out")], check=True)
        blob = (temp / "out").read_bytes()
    if len(blob) != 4 * SIZE:
        sys.exit("unexpected size")
    names = ["src/dcp_iomfb_present.c", "src/dcp_iomfb_present.h"]
    result = {
        "m1n1_commit": commit,
        "sha256": {n: hashlib.sha256((source.parent / n).read_bytes()).hexdigest()
                   for n in names},
        "size": SIZE,
        "swaps": [sparse(blob[i * SIZE:(i + 1) * SIZE]) for i in range(4)],
    }
    Path(sys.argv[2]).write_text(json.dumps(result, indent=1) + "\n")


if __name__ == "__main__":
    main()
