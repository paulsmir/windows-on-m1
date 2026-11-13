#!/usr/bin/env python3
"""TBX-S0c tool: exact bytes, bounded command poll mirroring m1n1, refusals."""
import json
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools' / 'usb'))
import pc_ssps_s0c as s0c  # noqa: E402

M1N1_CMD_H = ROOT / '.local' / 'usb-m1n1-dev' / 'src' / 'tps6598x_cmd.h'


class FakeController:
    """A tipd-family controller behind a fake PASemi bus driven through p.*32."""

    def __init__(self, regs, ssps_result='done', busy_reads=2):
        self.regs = dict(regs)
        self.tx = []
        self.rx = []
        self.ssps_result = ssps_result
        self.busy_reads = busy_reads
        self.cmd_pending = False

    # proxy interface
    def set32(self, addr, val):
        pass

    def read32(self, addr):
        off = addr & 0xff
        if off == s0c.FIFO_RX:
            return self.rx.pop(0) if self.rx else s0c.RX_EMPTY
        return 0  # STATUS: never busy

    def write32(self, addr, val):
        off = addr & 0xff
        if off == s0c.I2C_STATUS:
            self.tx = []
            return
        if off != s0c.FIFO_TX:
            return
        self.tx.append(val)
        if val & s0c.TX_READ:
            self._serve_read(self.tx[1] & 0xff, (val & 0xff) - 1)
        elif val & s0c.TX_STOP and len(self.tx) >= 3 and not self.tx[0] & 1:
            self._serve_write(self.tx[1] & 0xff, bytes(v & 0xff for v in self.tx[2:]))

    def _serve_read(self, reg, length):
        if reg == s0c.REG_CMD1 and self.cmd_pending:
            if self.busy_reads:
                self.busy_reads -= 1
                data = b'SSPS'
            elif self.ssps_result == 'done':
                self.cmd_pending = False
                self.regs[s0c.REG_POWER_STATE] = b'\x00'
                self.regs[s0c.REG_DATA1] = b'\x00\x00\x00\x00'
                data = b'\0\0\0\0'
            elif self.ssps_result == 'invalid':
                data = b'!CMD'
            else:
                data = b'SSPS'
        else:
            data = self.regs.get(reg, b'\0' * length)
        self.rx = [length] + list(data[:length].ljust(length, b'\0'))

    def _serve_write(self, reg, block):
        self.writes = getattr(self, 'writes', []) + [(reg, block.hex())]
        if reg == s0c.REG_CMD1 and block[1:] == b'SSPS':
            self.cmd_pending = True


PORT1_PROXY = {s0c.REG_STATUS: bytes.fromhex('00000010'), s0c.REG_POWER_STATE: b'\x07',
               s0c.REG_CMD1: b'\0\0\0\0'}
PORT0_HOST_LINK = {s0c.REG_STATUS: (0x100cb60d).to_bytes(4, 'little'),
                   s0c.REG_POWER_STATE: b'\x07'}


class Clock:
    def __init__(self):
        self.t = 0.0

    def __call__(self):
        return self.t

    def sleep(self, d):
        self.t += d


class S0cTest(unittest.TestCase):
    def bus(self, ctrl):
        return s0c.Bus(ctrl, 0x235010000, 0x3f)

    def test_constants_match_m1n1(self):
        self.assertEqual(s0c.CMD_INVALID, int.from_bytes(b'!CMD', 'little'))
        if M1N1_CMD_H.exists():
            h = M1N1_CMD_H.read_text()
            self.assertEqual(int(re.search(r'CMD_INVALID\s+(0x[0-9a-fA-F]+)', h).group(1), 16),
                             s0c.CMD_INVALID)
            self.assertEqual(int(re.search(r'CMD_TIMEOUT_US\s+(\d+)', h).group(1)),
                             s0c.CMD_TIMEOUT_US)
        for v, t, want in [(0, 0, 'done'), (s0c.CMD_INVALID, 0, 'invalid'),
                           (0x21434d44, 0, 'busy'), (int.from_bytes(b'SSPS', 'little'),
                                                     s0c.CMD_TIMEOUT_US, 'timeout')]:
            self.assertEqual(s0c.classify_cmd1(v, t), want)

    def test_exact_bytes_and_success(self):
        ctrl = FakeController(PORT1_PROXY)
        bus = self.bus(ctrl)
        clk = Clock()
        res = s0c.ssps_s0(bus, clock=clk, sleep=clk.sleep)
        self.assertEqual(res['verdict'], 'done')
        self.assertEqual(res['task_result'], 0)
        self.assertEqual(bus.writes, [(0x09, '0100'), (0x08, '0453535053')])
        # TX sequence of the CMD1 write: START|addr, reg, len, 'S','S','P','S'|STOP
        self.assertEqual(ctrl.writes, [(0x09, '0100'), (0x08, '0453535053')])
        self.assertEqual(s0c.snapshot(bus, [(s0c.REG_POWER_STATE, 1)])['0x20'], '00')

    def test_rejected_command_stops(self):
        ctrl = FakeController(PORT1_PROXY, ssps_result='invalid', busy_reads=0)
        clk = Clock()
        res = s0c.ssps_s0(self.bus(ctrl), clock=clk, sleep=clk.sleep)
        self.assertEqual(res['verdict'], 'invalid')
        self.assertNotIn('task_result', res)

    def test_timeout_is_bounded(self):
        ctrl = FakeController(PORT1_PROXY, ssps_result='never', busy_reads=0)
        clk = Clock()
        res = s0c.ssps_s0(self.bus(ctrl), clock=clk, sleep=clk.sleep)
        self.assertEqual(res['verdict'], 'timeout')
        self.assertLessEqual(clk.t, s0c.CMD_TIMEOUT_US / 1e6 + 0.01)

    def test_no_command_when_already_s0_or_busy(self):
        regs = dict(PORT1_PROXY)
        regs[s0c.REG_POWER_STATE] = b'\x00'
        bus = self.bus(FakeController(regs))
        self.assertEqual(s0c.ssps_s0(bus)['action'], 'none')
        self.assertEqual(bus.writes, [])
        regs = dict(PORT1_PROXY)
        regs[s0c.REG_CMD1] = b'SSPS'
        bus = self.bus(FakeController(regs))
        self.assertIn('busy', s0c.ssps_s0(bus)['reason'])
        self.assertEqual(bus.writes, [])

    def test_only_the_two_writes_are_possible(self):
        bus = self.bus(FakeController(PORT1_PROXY))
        for reg, data in [(0x08, b'SWDF'), (0x09, b'\x01'), (0x18, b'\xff' * 9), (0x16, b'\0' * 9)]:
            with self.assertRaises(PermissionError):
                bus.write(reg, data)
        self.assertEqual(bus.writes, [])

    def test_debug_host_port_refused(self):
        self.assertIsNotNone(s0c.proxy_link_guard(self.bus(FakeController(PORT0_HOST_LINK))))
        self.assertIsNone(s0c.proxy_link_guard(self.bus(FakeController(PORT1_PROXY))))
        # Guest-time port 1 (we are source/DFP with the dock): not a host link either.
        guest = {s0c.REG_STATUS: (0x108282ff).to_bytes(4, 'little')}
        self.assertIsNone(s0c.proxy_link_guard(self.bus(FakeController(guest))))

    def test_resolve_from_contract(self):
        c = json.loads((ROOT / 'tests/fixtures/j313-usb-contract.json').read_text())
        self.assertEqual(s0c.resolve(c, 1), (0x235010000, 0x3f))
        with self.assertRaises(LookupError):
            s0c.resolve(c, 5)


if __name__ == '__main__':
    unittest.main()
