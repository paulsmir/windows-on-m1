import struct
from types import SimpleNamespace
import unittest


class GenerateAgxRenderTemplateTests(unittest.TestCase):
    def _template(self):
        from tools.agx_materialized_job import (
            build_relocation_template,
            capture_materialized_job,
        )

        first_address = 0x1600000000
        second_address = 0x1600018000
        objects = (
            SimpleNamespace(
                _ctx=63,
                _addr=first_address,
                _size=16,
                _name="first object",
                _map_flags={},
                _dead=False,
                _paddr=0x80004000,
                _data=struct.pack("<QQ", second_address, 0),
            ),
            SimpleNamespace(
                _ctx=63,
                _addr=second_address,
                _size=16,
                _name="second object",
                _map_flags={},
                _dead=False,
                _paddr=0x80008000,
                _data=struct.pack("<QQ", first_address, 0),
            ),
        )
        capture = capture_materialized_job(
            objects=objects,
            read_physical=lambda _address, _size: self.fail("cached capture"),
            ta_roots=(first_address,),
            d3_roots=(second_address,),
            context_id=63,
            queue_index=1,
            chip_generation="G13",
            firmware_version="V13_5",
        )
        return build_relocation_template(capture)

    def test_generated_metadata_is_deterministic_and_preserves_manifest_indices(self):
        from tools.generate_agx_render_template import render_source

        template = self._template()
        first_source, first_report = render_source(template)
        second_source, second_report = render_source(template)
        self.assertEqual(first_source, second_source)
        self.assertEqual(first_report, second_report)
        self.assertEqual(first_report["object_count"], 2)
        self.assertEqual(first_report["runtime_object_count"], 3)
        self.assertEqual(first_report["arena_object_index"], 2)
        self.assertEqual(first_report["relocation_count"], 2)
        self.assertIn('  {0u, "first object",', first_source)
        self.assertIn('  {1u, "second object",', first_source)
        self.assertIn(
            "  {0u, 0u, 1u, 0u, "
            "AppleAgxExp208RelocationGpuVa, "
            "AppleAgxExp208RelocationExactU64, 0x0ULL},",
            first_source,
        )
        self.assertIn(
            "  {1u, 0u, 0u, 0u, "
            "AppleAgxExp208RelocationGpuVa, "
            "AppleAgxExp208RelocationExactU64, 0x0ULL},",
            first_source,
        )


if __name__ == "__main__":
    unittest.main()
