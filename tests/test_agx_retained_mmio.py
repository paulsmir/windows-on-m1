from pathlib import Path
import subprocess
import tempfile
import unittest

from m1n1_tree import m1n1_path
ROOT=Path(__file__).resolve().parents[1]
class RetainedMmioTests(unittest.TestCase):
    def test_rejected_requests_never_execute(self):
        with tempfile.TemporaryDirectory() as temp:
            exe=Path(temp)/'test'
            subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror',
                '-fsanitize=address,undefined','-I',str(m1n1_path('src')),
                str(ROOT/'tests/agx_retained_mmio_test.c'),
                str(m1n1_path('src/hv_agx_retained_mmio.c')),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
