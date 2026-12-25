"""The audio DMA window never lies where a coprocessor's firmware sits (EXP3314: 0x200000 = SIO __TEXT on J313)."""
import json
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / "tools" / "audio")]
from tools import generate_audio_contract as gen  # noqa: E402
import adt_dma_window as adw  # noqa: E402

CONFIG = gen.CONFIG_DIR / "j313-audio.json"
# /arm-io/sio segment-ranges (physical, iova, remap, size, flags) and /arm-io/dart-sio vm-base of two SoCs.
T8103 = (0x21c000, [(0x801530000, 0, 0x200000, 0x1c000, 1), (0x801f80000, 0x1c000, 0x220000, 0xf8000, 0)])
T6040 = (0x1000001c000, [(0x10001870000, 0, 0x10000000000, 0x1c000, 1), (0x10003194000, 0x1c000, 0x10000020000, 0xf8000, 0)])
SPAN = 0x200000


def node(props, children=()):
    out = struct.pack("<II", len(props), len(children))
    for k, v in props.items():
        out += k.encode().ljust(32, b"\0") + struct.pack("<I", len(v)) + v + b"\0" * (-len(v) % 4)
    return out + b"".join(children)


def tree(vm_base, segs, admac_parent=0x91):
    u32 = lambda x: struct.pack("<I", x)
    mapper = lambda n, ph: node({"name": n + b"\0", "AAPL,phandle": u32(ph)})
    dart = node({"name": b"dart-sio\0", "AAPL,phandle": u32(0x8e), "vm-base": struct.pack("<Q", vm_base)},
                [mapper(b"mapper-sio", 0x8f), mapper(b"mapper-admac", 0x91)])
    other = node({"name": b"dart-aop\0", "AAPL,phandle": u32(0x70), "vm-base": u32(0)}, [mapper(b"mapper-aop", 0x78)])
    fw = node({"name": b"sio\0", "iommu-parent": u32(0x8f), "segment-names": b"__TEXT;__DATA\0",
               "segment-ranges": b"".join(struct.pack("<QQQII", *s) for s in segs)})
    aop = node({"name": b"aop\0", "iommu-parent": u32(0x78), "segment-ranges": struct.pack("<QQQII", 0, 0, 0x400000, 0x4000, 1)})
    admac = node({"name": b"admac-sio\0", "compatible": b"admac,t8103\0", "iommu-parent": u32(admac_parent)})
    return node({"name": b"device-tree\0"}, [node({"name": b"arm-io\0"}, [aop, fw, dart, other, admac])])


class AudioDmaWindowTests(unittest.TestCase):
    def test_lowest_window_of_two_socs(self):
        for (vm, segs), want in ((T8103, 0x400000), (T6040, 0x10000200000)):
            fw = [(s[2], s[3]) for s in segs]
            self.assertEqual(gen.lowest_iova_base(vm, fw, SPAN), want)
            self.assertIsNone(gen.iova_window_problem(want, SPAN, vm, fw))
            for bad in (vm - 0x4000, fw[0][0], fw[1][0], fw[1][0] + fw[1][1] - 0x4000, want - 0x100000, 0x100000):
                self.assertIsNotNone(gen.iova_window_problem(bad, SPAN, vm, fw), hex(bad))
        # one L2 table (32 MiB) holds the whole window; 16 KiB pages
        self.assertIsNotNone(gen.iova_window_problem(0x1f00000, SPAN, 0x21c000, []))
        self.assertIsNone(gen.iova_window_problem(0x1e00000, SPAN, 0x21c000, []))
        self.assertIsNotNone(gen.iova_window_problem(0x401000, SPAN, 0x21c000, []))

    def test_contract_is_refused_with_a_window_on_firmware(self):
        good = json.loads(CONFIG.read_text())
        dma = gen.load_contract(CONFIG)["dma"]
        self.assertEqual((dma["iova_base"], gen.iova_span(dma)), ("0x400000", SPAN))
        self.assertEqual(int(dma["dart_vm_base"], 16), T8103[0])
        self.assertEqual([(int(s["base"], 16), int(s["size"], 16)) for s in dma["dart_firmware"]],
                         [(s[2], s[3]) for s in T8103[1]])
        for change in ({"iova_base": "0x100000"}, {"iova_base": "0x300000"}, {"dart_vm_base": "0x500000"},
                       {"dart_firmware": [{"name": "x", "base": "0x5fc000", "size": "0x4000"}]},
                       {"dart_firmware": None}, {"dart_vm_base": None}, {"dart_firmware_source": None}):
            data = json.loads(json.dumps(good))
            for k, v in change.items():
                if v is None:
                    del data["dma"][k]
                else:
                    data["dma"][k] = v
            with tempfile.TemporaryDirectory() as d:
                p = Path(d) / "j313-audio.json"
                p.write_text(json.dumps(data))
                with self.assertRaises((ValueError, KeyError), msg=str(change)):
                    gen.load_contract(p)

    def test_facts_from_a_device_tree(self):
        for vm, segs in (T8103, T6040):
            got = adw.facts(tree(vm, segs))
            self.assertEqual(len(got), 1)
            self.assertEqual((got[0]["dart"], got[0]["vm_base"]), ("/device-tree/arm-io/dart-sio", vm))
            self.assertEqual([(s["name"], s["base"], s["size"]) for s in got[0]["firmware"]],
                             [("/device-tree/arm-io/sio __TEXT", segs[0][2], segs[0][3]),
                              ("/device-tree/arm-io/sio __DATA", segs[1][2], segs[1][3])])  # not the AOP's: another DART
        with self.assertRaises(ValueError):
            adw.facts(tree(*T8103, admac_parent=0x1234))  # no such mapper: never "no firmware"

    def test_no_scattered_device_addresses(self):
        # The window is one value of the machine table (and one of the decoder, pinned to it).
        base = int(json.loads(CONFIG.read_text())["dma"]["iova_base"], 16)
        old = re.compile(r"0x0*(?:[12][0-9a-f]{2}|30[0-9a-f])000(?![0-9a-f])", re.I)
        allowed = ("AA_DART_STREAM_COMMAND_INVALIDATE", "AA_I2C_SMSTA_MTN", "-band 0x00200000")  # register bits
        audio = ROOT / "drivers" / "audio"
        for f in [*audio.glob("common/src/*.c"), *audio.glob("common/include/*.h"), *audio.glob("windows/src/*.c"),
                  *audio.glob("windows/include/*.h"), *audio.glob("windows/scripts/*.ps1")]:
            for n, line in enumerate(f.read_text().splitlines(), 1):
                if old.search(line) and not any(a in line for a in allowed) and f.name != "apple_audio_machines.generated.c":
                    self.fail(f"{f.name}:{n}: {line.strip()[:120]}")
        ps = (audio / "windows" / "scripts" / "d0-receipt-decode.ps1").read_text()
        self.assertEqual(re.findall(r"(?m)^\$SpkIova = (0x[0-9a-f]+)L", ps), [hex(base + 0x100000)])


if __name__ == "__main__":
    unittest.main()
