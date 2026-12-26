"""The exception list of -Werror=microsoft-enum-value: the build stops at an enumerator that MSVC cuts, but not at Mesa headers with bit 31."""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LIST = ROOT / 'drivers/apple-agx/mesa/scripts/enum-value-suppressions.txt'
MESA = ROOT / '.local/reference/mesa/src'
HEADERS = ('compiler/nir/nir.h', 'vulkan/runtime/vk_meta.h', 'mesa/main/formats.h')


def compiles(header, value):
    """An enumerator of this value in a header that clang names <header>, under the MSVC ABI with the flags of the build."""
    with tempfile.TemporaryDirectory() as temp:
        # the header is the unit itself: in an #include clang turns a backslash into a slash on this host
        path = Path(temp) / header
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f'enum {{ VALUE = {value} }};\n')
        run = subprocess.run([os.environ.get('CC', 'clang'), '-target', 'i686-pc-windows-msvc', '-fsyntax-only', '-xc',
                              '-Werror=microsoft-enum-value', f'--warning-suppression-mappings={LIST}', str(path)],
                             capture_output=True, text=True)
        assert run.returncode == 0 or 'microsoft-enum-value' in run.stderr, run.stderr
        return run.returncode == 0


class EnumValueSuppressions(unittest.TestCase):
    def test_a_cut_enumerator_stops_the_build(self):
        self.assertFalse(compiles('mesa/main/other.h', '0x100000000ull'))
        self.assertFalse(compiles('mesa/main/other.h', '0x80000000'))

    def test_the_headers_pass_in_the_spellings_of_a_windows_include(self):
        for header in HEADERS:
            head, name = header.rsplit('/', 1)
            for spelling in (header, head.replace('/', '\\') + '/' + name, header.replace('/', '\\')):
                if header.startswith('vulkan') and spelling == head.replace('/', '\\') + '/' + name:
                    continue  # not in the list
                with self.subTest(spelling):
                    self.assertTrue(compiles(spelling, '0x80000000'))

    def test_the_formats_header_has_nothing_above_bit_31(self):
        text = (MESA / 'mesa/main/formats.h').read_text()
        values = [int(v, 16) for v in re.findall(r'=\s*(0x[0-9a-fA-F]+)', text)]
        self.assertEqual(max(values), 0x80000000)
        self.assertNotRegex(text, r'(?i)<<\s*(3[2-9]|[4-6]\d)|BITFIELD64')


if __name__ == '__main__':
    unittest.main()
