import hashlib
import json
import struct
from types import SimpleNamespace
import unittest
import zipfile
from io import BytesIO


class MaterializedJobTests(unittest.TestCase):
    def _objects(self):
        return (
            SimpleNamespace(
                _ctx=0,
                _addr=0x100004000,
                _size=16,
                _name="barrier",
                _map_flags={"AttrIndex": 0},
                _dead=False,
                _paddr=0x80004000,
                _data=None,
            ),
            SimpleNamespace(
                _ctx=63,
                _addr=0x1500000000,
                _size=16,
                _name="output",
                _map_flags={"AP": 0, "PXN": 1},
                _dead=False,
                _paddr=0x80008000,
                _data=None,
            ),
        )

    def test_capture_is_canonical_and_records_exact_queue_roots(self):
        from tools.agx_materialized_job import capture_materialized_job

        memory = {
            0x80004000: (
                struct.pack("<Q", 0x1500000000) +
                struct.pack("<Q", 0x80008000)
            ),
            0x80008000: bytes(range(16)),
        }

        def read_physical(address, size):
            return memory[address][:size]

        kwargs = dict(
            objects=self._objects(),
            read_physical=read_physical,
            ta_roots=(0x100004000, 0x1500000000),
            d3_roots=(0x100004000, 0x1500000000),
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        first = capture_materialized_job(**kwargs)
        second = capture_materialized_job(**kwargs)
        self.assertEqual(first, second)

        with zipfile.ZipFile(BytesIO(first)) as archive:
            manifest = json.loads(archive.read("manifest.json"))
            self.assertEqual(manifest["ta_roots"], [0x100004000, 0x1500000000])
            self.assertEqual(manifest["d3_roots"], [0x100004000, 0x1500000000])
            self.assertEqual(manifest["object_count"], 2)
            self.assertEqual(manifest["version"], 2)
            self.assertEqual(manifest["total_bytes"], 32)
            self.assertEqual(
                manifest["objects"][0]["physical_address"], 0x80004000
            )
            for item in manifest["objects"]:
                blob = archive.read(item["member"])
                self.assertEqual(hashlib.sha256(blob).hexdigest(), item["sha256"])

        from tools.agx_materialized_job import validate_materialized_job

        validated = validate_materialized_job(first)
        self.assertEqual(validated["object_count"], 2)
        self.assertEqual(validated["ta_roots"], [0x100004000, 0x1500000000])

        from tools.agx_materialized_job import analyze_exact_relocations

        analysis = analyze_exact_relocations(first)
        self.assertEqual(analysis["relocation_count"], 2)
        self.assertEqual(analysis["reachable_object_count"], 2)
        self.assertEqual(analysis["unreachable_objects"], [])
        self.assertEqual(analysis["relocations"][0]["offset"], 0)
        self.assertEqual(
            analysis["relocations"][0]["target_gpu_va"], 0x1500000000
        )
        self.assertEqual(analysis["relocations"][0]["address_space"], "gpu_va")
        self.assertEqual(analysis["relocations"][1]["offset"], 8)
        self.assertEqual(analysis["relocations"][1]["address_space"], "physical")

    def test_capture_rejects_short_reads_and_missing_roots(self):
        from tools.agx_materialized_job import (
            MaterializedJobError,
            capture_materialized_job,
        )

        objects = self._objects()
        common = dict(
            objects=objects,
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        with self.assertRaisesRegex(MaterializedJobError, "short physical read"):
            capture_materialized_job(
                read_physical=lambda _address, size: bytes(size - 1),
                ta_roots=(objects[0]._addr,),
                d3_roots=(objects[1]._addr,),
                **common,
            )
        with self.assertRaisesRegex(MaterializedJobError, "queue root"):
            capture_materialized_job(
                read_physical=lambda address, size: bytes(size),
                ta_roots=(0xDEADBEEF,),
                d3_roots=(objects[1]._addr,),
                **common,
            )

    def test_capture_is_bounded(self):
        from tools.agx_materialized_job import (
            MAX_MATERIALIZED_BYTES,
            MaterializedJobError,
            capture_materialized_job,
        )

        obj = SimpleNamespace(
            _ctx=63,
            _addr=0x1500000000,
            _size=MAX_MATERIALIZED_BYTES + 1,
            _name="too-large",
            _map_flags={},
            _dead=False,
            _paddr=0x80000000,
            _data=None,
        )
        with self.assertRaisesRegex(MaterializedJobError, "size limit"):
            capture_materialized_job(
                objects=(obj,),
                read_physical=lambda _address, size: bytes(size),
                ta_roots=(obj._addr,),
                d3_roots=(obj._addr,),
                context_id=63,
                queue_index=1,
                chip_generation="G13",
                firmware_version="V13_5",
            )

    def test_capture_uses_exact_cached_push_bytes_without_usb_reads(self):
        from tools.agx_materialized_job import capture_materialized_job

        objects = self._objects()
        objects[0]._data = bytes(range(16))
        objects[1]._data = bytes(range(16, 32))

        payload = capture_materialized_job(
            objects=objects,
            read_physical=lambda _address, _size: self.fail(
                "cached capture must not read physical memory"
            ),
            ta_roots=(objects[0]._addr,),
            d3_roots=(objects[1]._addr,),
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        with zipfile.ZipFile(BytesIO(payload)) as archive:
            manifest = json.loads(archive.read("manifest.json"))
            self.assertEqual(
                archive.read(manifest["objects"][0]["member"]), bytes(range(16))
            )

    def test_analysis_follows_documented_buffer_manager_page_numbers(self):
        from tools.agx_materialized_job import (
            analyze_exact_relocations,
            capture_materialized_job,
        )

        root = SimpleNamespace(
            _ctx=63,
            _addr=0x1600018000,
            _size=16,
            _name="BM BlockList",
            _map_flags={},
            _dead=False,
            _paddr=0x80004000,
            _data=struct.pack("<IIII", 0x1600028000 // 0x8000, 0, 0, 0),
        )
        block = SimpleNamespace(
            _ctx=63,
            _addr=0x1600028000,
            _size=0x20000,
            _name="BM Block",
            _map_flags={},
            _dead=False,
            _paddr=0x80008000,
            _data=bytes(0x20000),
        )
        payload = capture_materialized_job(
            objects=(root, block),
            read_physical=lambda _address, _size: self.fail("cached capture"),
            ta_roots=(root._addr,),
            d3_roots=(root._addr,),
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        analysis = analyze_exact_relocations(payload)
        self.assertEqual(analysis["reachable_object_count"], 2)
        self.assertEqual(analysis["unreachable_objects"], [])
        self.assertEqual(analysis["relocations"][0]["encoding"], "gpu_va_page_32k_u32")

    def test_analysis_follows_only_known_ta_flagged_gpu_addresses(self):
        from tools.agx_materialized_job import (
            analyze_exact_relocations,
            capture_materialized_job,
        )

        target_address = 0x16002E3F00
        root = SimpleNamespace(
            _ctx=63,
            _addr=0xFFFF_FFA0_2004_79E0,
            _size=16,
            _name="WorkCommandTA",
            _map_flags={},
            _dead=False,
            _paddr=0x80004000,
            _data=struct.pack("<QQ", target_address | 0x4_0000_0000_0000, 0),
        )
        target = SimpleNamespace(
            _ctx=63,
            _addr=target_address,
            _size=0x100,
            _name="Deflake 3",
            _map_flags={},
            _dead=False,
            _paddr=0x80008000,
            _data=bytes(0x100),
        )
        payload = capture_materialized_job(
            objects=(root, target),
            read_physical=lambda _address, _size: self.fail("cached capture"),
            ta_roots=(root._addr,),
            d3_roots=(root._addr,),
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        analysis = analyze_exact_relocations(payload)
        self.assertEqual(analysis["reachable_object_count"], 2)
        self.assertEqual(analysis["unreachable_objects"], [])
        self.assertEqual(analysis["relocations"][0]["encoding"], "ta_flagged_gpu_va")

    def test_template_relocates_exact_flagged_and_buffer_manager_edges(self):
        from tools.agx_materialized_job import (
            build_relocation_template,
            capture_materialized_job,
            instantiate_relocation_template,
            validate_relocation_template,
        )

        ta_address = 0x1600000000
        list_address = 0x1600018000
        block_address = 0x1600028000
        flagged_address = 0x1600048000
        objects = (
            SimpleNamespace(
                _ctx=63, _addr=ta_address, _size=16, _name="WorkCommandTA",
                _map_flags={}, _dead=False, _paddr=0x80004000,
                _data=(struct.pack("<Q", list_address) + struct.pack(
                    "<Q", flagged_address | 0x4_0000_0000_0000
                )),
            ),
            SimpleNamespace(
                _ctx=63, _addr=list_address, _size=8, _name="BM BlockList",
                _map_flags={}, _dead=False, _paddr=0x80008000,
                _data=struct.pack("<II", block_address // 0x8000, 0),
            ),
            SimpleNamespace(
                _ctx=63, _addr=block_address, _size=0x100, _name="BM Block",
                _map_flags={}, _dead=False, _paddr=0x8000C000,
                _data=bytes(0x100),
            ),
            SimpleNamespace(
                _ctx=63, _addr=flagged_address, _size=0x100,
                _name="Deflake 3", _map_flags={}, _dead=False,
                _paddr=0x80010000, _data=bytes(0x100),
            ),
        )
        capture = capture_materialized_job(
            objects=objects,
            read_physical=lambda _address, _size: self.fail("cached capture"),
            ta_roots=(ta_address,), d3_roots=(ta_address,), context_id=63,
            queue_index=1, chip_generation="G13", firmware_version="V13_5",
        )
        template = build_relocation_template(capture)
        manifest = validate_relocation_template(template)
        self.assertEqual(manifest["object_count"], 4)
        self.assertEqual(manifest["relocation_count"], 3)

        relocated = {
            ta_address: 0x200000,
            list_address: 0x208000,
            block_address: 0x210000,
            flagged_address: 0x230000,
        }
        image = instantiate_relocation_template(template, relocated)
        blobs = {item["original_gpu_va"]: item["data"] for item in image["objects"]}
        self.assertEqual(struct.unpack_from("<Q", blobs[ta_address], 0)[0], 0x208000)
        self.assertEqual(
            struct.unpack_from("<Q", blobs[ta_address], 8)[0],
            0x230000 | 0x4_0000_0000_0000,
        )
        self.assertEqual(
            struct.unpack_from("<I", blobs[list_address], 0)[0],
            0x210000 // 0x8000,
        )
        self.assertEqual(image["ta_roots"], [0x200000])

    def test_template_rejects_unaligned_or_incomplete_address_maps(self):
        from tools.agx_materialized_job import (
            MaterializedJobError,
            build_relocation_template,
            capture_materialized_job,
            instantiate_relocation_template,
        )

        root, target = self._objects()
        root._data = struct.pack("<Q", target._addr) + bytes(8)
        target._data = bytes(16)
        capture = capture_materialized_job(
            objects=(root, target), read_physical=lambda *_args: b"",
            ta_roots=(root._addr,), d3_roots=(root._addr,), context_id=63,
            queue_index=1, chip_generation="G13", firmware_version="V13_5",
        )
        template = build_relocation_template(capture)
        with self.assertRaisesRegex(MaterializedJobError, "missing relocated GPU address"):
            instantiate_relocation_template(template, {root._addr: 0x200000})

    def test_validation_rejects_tampered_or_extra_members(self):
        from tools.agx_materialized_job import (
            MaterializedJobError,
            capture_materialized_job,
            validate_materialized_job,
        )

        objects = self._objects()
        memory = {
            0x80004000: bytes(range(16)),
            0x80008000: bytes(range(16)),
        }
        payload = capture_materialized_job(
            objects=objects,
            read_physical=lambda address, size: memory[address][:size],
            ta_roots=(objects[0]._addr,),
            d3_roots=(objects[1]._addr,),
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        with zipfile.ZipFile(BytesIO(payload)) as source:
            members = {name: source.read(name) for name in source.namelist()}
            object_member = json.loads(members["manifest.json"])["objects"][0]["member"]

        damaged = BytesIO()
        with zipfile.ZipFile(damaged, "w") as archive:
            for name, data in members.items():
                if name == object_member:
                    data = b"X" + data[1:]
                archive.writestr(name, data)
        with self.assertRaisesRegex(MaterializedJobError, "hash mismatch"):
            validate_materialized_job(damaged.getvalue())

        extra = BytesIO()
        with zipfile.ZipFile(extra, "w") as archive:
            for name, data in members.items():
                archive.writestr(name, data)
            archive.writestr("unexpected.bin", b"x")
        with self.assertRaisesRegex(MaterializedJobError, "member set"):
            validate_materialized_job(extra.getvalue())


if __name__ == "__main__":
    unittest.main()
