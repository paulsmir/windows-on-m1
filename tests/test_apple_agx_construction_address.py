from pathlib import Path
import os, subprocess, tempfile, unittest
from bounded_run import bounded_run
ROOT=Path(__file__).resolve().parents[1]; W=ROOT/'drivers/apple-agx/mesa/winsys'; S=ROOT/'drivers/apple-agx/shared/include'
class ConstructionAddressTests(unittest.TestCase):
 def test_invariants(self):
  with tempfile.TemporaryDirectory() as d:
   exe=Path(d)/'construction'; subprocess.run([os.environ.get('CC','cc'),'-std=c11','-Wall','-Wextra','-Werror','-I',str(W),'-I',str(S),str(W/'agx_win32_construction_address_test.c'),str(W/'agx_win32_construction_address.c'),'-o',str(exe)],check=True);bounded_run([str(exe)],check=True)
