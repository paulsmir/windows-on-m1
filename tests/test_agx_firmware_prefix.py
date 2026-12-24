from pathlib import Path
import subprocess
import tempfile
import unittest

from m1n1_tree import m1n1_path

ROOT = Path(__file__).resolve().parents[1]

class FirmwarePrefixTests(unittest.TestCase):
    def test_wire_and_read_only_live_transport(self):
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / 'prefix'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-fsanitize=address,undefined', '-I', str(m1n1_path('src')),
                str(ROOT / 'tests/agx_firmware_prefix_test.c'),
                str(m1n1_path('src/hv_agx_firmware_prefix.c')),
                '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
