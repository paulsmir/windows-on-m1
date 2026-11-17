#!/usr/bin/env python3
"""AppleTypeCPort: KMDF-independent logic, and the mailbox ABI shared with m1n1."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TYPEC = ROOT / 'drivers' / 'apple-typec'
M1N1_MBOX = ROOT / '.local' / 'usb-m1n1-dev' / 'src' / 'hv_usb_mailbox.h'


def defines(text, prefix):
    out = {}
    for name, val in re.findall(r'#define\s+%s(\w+)\s+\(?\s*(0x[0-9a-fA-F]+|\d+)' % prefix, text):
        out[name] = int(val, 0)
    return out


class AppleTypeCTest(unittest.TestCase):
    def test_logic(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(TYPEC / 'windows' / 'include'), '-o', str(exe),
                            str(TYPEC / 'windows' / 'tests' / 'apple_typec_logic_test.c'),
                            str(TYPEC / 'windows' / 'src' / 'apple_typec_logic.c')], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            self.assertIn('apple_typec_logic_test: ok', r.stdout)

    def test_hotplug_end_to_end(self):
        """m1n1 port glue + AppleTypeCPort decisions + a UrsCx model (P4 contract)."""
        src = M1N1_MBOX.parent
        if not src.exists():
            self.skipTest('m1n1 usb/port-dev worktree not present')
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'e2e'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                            '-DHV_USB_TYPEC_HOST_TEST', '-DHV_USB_MAILBOX_HOST_TEST',
                            '-I', str(src), '-I', str(TYPEC / 'windows' / 'include'), '-o', str(exe),
                            str(TYPEC / 'tests' / 'hotplug_e2e_test.c'),
                            str(src / 'hv_usb_port.c'), str(src / 'hv_usb_typec.c'),
                            str(src / 'hv_usb_mailbox.c'),
                            str(TYPEC / 'windows' / 'src' / 'apple_typec_logic.c')], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            self.assertIn('hotplug_e2e_test: ok', r.stdout)

    def test_mailbox_abi_matches_m1n1(self):
        win = defines((TYPEC / 'shared' / 'include' / 'apple_typec_mailbox.h').read_text(), 'ATC_MBOX_')
        if not M1N1_MBOX.exists():
            self.skipTest('m1n1 usb/port-dev worktree not present')
        el2 = defines(M1N1_MBOX.read_text(), 'HV_USB_MBOX_')
        pairs = {k: k for k in ('MAGIC', 'VERSION', 'PORT_STATE', 'EVENT_SEQ', 'ACK_SEQ', 'GUEST_ROLE',
                                'FLAGS', 'DRIVER_PRESENT', 'PC_STATUS', 'PC_DATA', 'PC_POWER',
                                'PHY_REQUEST', 'PHY_RESULT', 'INT_EVENTS', 'CAPS', 'PHY_PLAN',
                                'PLAN_SEQ', 'REQUEST_SEQ', 'STRIDE', 'MAGIC_VALUE')}
        for w, e in pairs.items():
            self.assertEqual(win[w], el2[e], w)
        self.assertEqual(win['VERSION_MAJOR'], el2['VERSION_VALUE'] >> 16)


if __name__ == '__main__':
    unittest.main()
