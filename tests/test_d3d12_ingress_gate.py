"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C84 C2 (D3D12-C84-incoming-queue-wait.md, REVISION 2 step 6): the per-queue FIFO state machine
(agx_d3d12_ingress_gate.h) must keep queue order and fail closed. Caught here, host-compiled with ASan/UBSan:
- an Execute whose ingress passed at issue still queues behind a deferred one (no overtaking), including while the
  head is being replayed (an entry leaves the FIFO only after its replay);
- egress values are handed out in FIFO order, so an entry's egress can be signalled only after its own replay;
- IDLE -> DEFERRING -> DRAINING -> IDLE with drain batches that end on an empty FIFO or a re-arm;
- REMOVED (replay failure, ingress removal sentinel, removal seen by an Execute) drops every pending entry and refuses
  later work; STOPPED (queue destroy) drops pending entries and never replays them, also when the head's event never
  fires (TDR); an arm failure replays the entry when it reaches the head instead of hanging;
- a full FIFO and a non-monotonic ingress are refused, never overwritten.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
GATE = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ingress_gate.h'

PRELUDE = r'''
#include <assert.h>
#include <string.h>
#include "agx_d3d12_ingress_gate.h"
static AgxC2Gate g;
static AgxC2Entry mk(unsigned long long seq, unsigned long long ingress, unsigned flags) {
  AgxC2Entry e; memset(&e, 0, sizeof(e));
  e.sequence = seq; e.ingress = ingress; e.flags = flags; e.kind = AGX_C2_KIND_EXECUTE; e.lists = 1;
  return e;
}
static void reset(void) { memset(&g, 0, sizeof(g)); }
'''

CASES = {
    # The core transition chain and the queue-behind rule.
    'order_behind_deferred': r'''
  AgxC2Entry e, h; unsigned closed;
  reset();
  assert(g.state == AGX_C2_IDLE);
  assert(agx_c2_admit(&g, 0, 1) == AGX_C2_ADMIT_DEFER_INGRESS);          /* Execute 1: Wait pending */
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e) && e.egress == 1 && e.depth == 1);
  assert(g.state == AGX_C2_DEFERRING);
  /* Execute 2: its ingress passed at issue (the read says 2 >= 2 is impossible while 1 is held, but test the rule) */
  assert(agx_c2_admit(&g, 5, 2) == AGX_C2_ADMIT_DEFER_FIFO);
  e = mk(2, 2, AGX_C2_ENTRY_PASSED); assert(agx_c2_push(&g, &e) && e.egress == 2 && e.depth == 2);
  /* worker: head not passed -> WAIT on its event */
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_WAIT && h.sequence == 1 && closed == 0);
  assert(g.state == AGX_C2_DEFERRING);
  /* event fired: ingress 2 reached -> replay head 1 */
  assert(agx_c2_step(&g, 2, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 1 && h.egress == 1);
  assert(g.state == AGX_C2_DRAINING);
  /* while 1 replays, a third Execute with a passed ingress must still queue (head still in the FIFO) */
  assert(agx_c2_admit(&g, 3, 3) == AGX_C2_ADMIT_DEFER_FIFO);
  e = mk(3, 3, AGX_C2_ENTRY_PASSED); assert(agx_c2_push(&g, &e) && e.egress == 3);
  assert(agx_c2_replayed(&g, 0, &closed) && closed == 0);
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 2 && h.egress == 2);
  assert(agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 3 && h.egress == 3);
  assert(agx_c2_replayed(&g, 0, &closed));
  /* drained: back to IDLE, batch of 3 closed */
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_SLEEP && closed == 3 && g.state == AGX_C2_IDLE);
  assert(g.batches == 1 && g.replayed == 3 && g.deferred == 3 && g.max_depth == 3);
  /* now an Execute with a passed ingress and an empty FIFO is immediate */
  assert(agx_c2_admit(&g, 4, 4) == AGX_C2_ADMIT_IMMEDIATE); agx_c2_immediate(&g); assert(g.immediate == 1);
''',
    # Drain stops on the first entry whose ingress has not passed and re-arms on it.
    'rearm_on_not_passed': r'''
  AgxC2Entry e, h; unsigned closed;
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  e = mk(2, 2, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));   /* a second runtime Wait between 1 and 2 */
  e = mk(3, 3, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 1);
  assert(agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_WAIT && h.sequence == 2 && closed == 1);
  assert(g.state == AGX_C2_DEFERRING);
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 2 && closed == 0);
  assert(agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 3);
  assert(agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_SLEEP && closed == 2);
  assert(g.batches == 2);
''',
    # Egress: each entry's egress value is its FIFO rank; the value is known before replay but the caller signals it
    # only after agx_c2_replayed (the order replays happen in is the egress order).
    'egress_after_replay_in_order': r'''
  AgxC2Entry e, h; unsigned closed, i; unsigned long long signalled = 0;
  reset();
  for (i = 1; i <= 10; ++i) { e = mk(i, i, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e) && e.egress == i); }
  for (i = 1; i <= 10; ++i) {
    assert(agx_c2_step(&g, 10, &h, &closed) == AGX_C2_STEP_REPLAY);
    assert(h.egress == signalled + 1);       /* never ahead of an unreplayed entry */
    assert(agx_c2_replayed(&g, 0, &closed));
    signalled = h.egress;                    /* the caller signals egress here, after the replay */
  }
  assert(signalled == 10 && g.egress == 10);
''',
    # Arm failure: the entry replays at once when it is the head, whatever the ingress (receipted contract violation).
    'arm_failure_replays': r'''
  AgxC2Entry e, h; unsigned closed;
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_ARM_FAILED); assert(agx_c2_push(&g, &e));
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_REPLAY && (h.flags & AGX_C2_ENTRY_ARM_FAILED));
  assert(agx_c2_replayed(&g, 0, &closed));
  e = mk(2, 1, AGX_C2_ENTRY_NO_INGRESS); assert(agx_c2_push(&g, &e));  /* refused ingress signal: same rule */
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 2);
  assert(agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_SLEEP && closed == 2);
''',
    # Device removal reported by a replay: the head left, the rest dropped, later work refused.
    'removed_by_replay': r'''
  AgxC2Entry e, h; unsigned closed, dropped = 0;
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  e = mk(2, 2, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  e = mk(3, 3, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_REPLAY);
  assert(agx_c2_replayed(&g, 1, &closed) && closed == 1 && g.state == AGX_C2_REMOVED);
  while (agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_DROP) { assert(agx_c2_take(&g, &e) && e.sequence == h.sequence); ++dropped; }
  assert(dropped == 2 && g.dropped == 2 && g.count == 0);
  assert(agx_c2_step(&g, 3, &h, &closed) == AGX_C2_STEP_SLEEP);
  assert(agx_c2_admit(&g, 4, 4) == AGX_C2_ADMIT_REMOVED);
  e = mk(4, 4, 0); assert(!agx_c2_push(&g, &e) && g.refused == 1);
''',
    # Device removal seen through the ingress fence (removal sentinel) by the worker and by an Execute thread.
    'removed_by_sentinel': r'''
  AgxC2Entry e, h; unsigned closed;
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  assert(agx_c2_step(&g, AGX_C2_COMPLETED_REMOVED, &h, &closed) == AGX_C2_STEP_DROP && g.state == AGX_C2_REMOVED);
  assert(agx_c2_take(&g, &e) && e.sequence == 1);
  reset();
  assert(agx_c2_admit(&g, AGX_C2_COMPLETED_REMOVED, 1) == AGX_C2_ADMIT_REMOVED);
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  assert(agx_c2_remove(&g) == 1 && g.state == AGX_C2_REMOVED);
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_DROP);
  assert(!agx_c2_passed(AGX_C2_COMPLETED_REMOVED, 1) && agx_c2_passed(1, 1) && !agx_c2_passed(0, 1));
''',
    # Queue destroy with entries pending: the never-signalled Wait's work is dropped, passed work still runs.
    'shutdown': r'''
  AgxC2Entry e, h; unsigned closed, dropped = 0;
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  e = mk(2, 2, AGX_C2_ENTRY_PASSED); assert(agx_c2_push(&g, &e));
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_WAIT);       /* the event never fires */
  assert(agx_c2_stop(&g) == 2 && g.state == AGX_C2_STOPPED);
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_EXIT);
  while (agx_c2_take(&g, &e)) ++dropped;
  assert(dropped == 2 && g.replayed == 0);
  assert(agx_c2_admit(&g, 9, 9) == AGX_C2_ADMIT_STOPPED);
  e = mk(3, 3, 0); assert(!agx_c2_push(&g, &e));
  assert(agx_c2_remove(&g) == 0 && g.state == AGX_C2_STOPPED);      /* STOPPED stays terminal */
  /* the first has passed, the second not */
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  e = mk(2, 2, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e));
  agx_c2_stop(&g);
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 1);
  assert(agx_c2_replayed(&g, 0, &closed) && g.state == AGX_C2_STOPPED);
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_EXIT && g.count == 1);
  /* a refused ingress signal proves nothing; after a removal nothing runs, stopped or not */
  reset();
  e = mk(1, 1, AGX_C2_ENTRY_NO_INGRESS); assert(agx_c2_push(&g, &e)); agx_c2_stop(&g);
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_EXIT);
  reset();
  e = mk(1, 1, 0); assert(agx_c2_push(&g, &e)); e = mk(2, 1, 0); assert(agx_c2_push(&g, &e)); agx_c2_stop(&g);
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_REPLAY && agx_c2_replayed(&g, 1, &closed));
  agx_c2_stop(&g); assert(g.state == AGX_C2_REMOVED && agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_DROP);
''',
    # Capacity and monotonic ingress: refused, never overwritten.
    'full_and_monotonic': r'''
  AgxC2Entry e, h; unsigned i, closed;
  reset();
  for (i = 1; i <= AGX_C2_FIFO_ENTRIES; ++i) { e = mk(i, i, AGX_C2_ENTRY_ARMED); assert(agx_c2_push(&g, &e)); }
  e = mk(999, 999, 0); assert(!agx_c2_push(&g, &e) && g.refused == 1 && g.count == AGX_C2_FIFO_ENTRIES);
  assert(agx_c2_step(&g, 1, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 1);
  assert(agx_c2_replayed(&g, 0, &closed));
  e = mk(1000, 5, 0); assert(!agx_c2_push(&g, &e));                  /* below the tail's ingress */
  e = mk(1000, AGX_C2_FIFO_ENTRIES, AGX_C2_ENTRY_NO_INGRESS); assert(agx_c2_push(&g, &e)); /* equal: allowed, wraps */
  for (i = 2; i <= AGX_C2_FIFO_ENTRIES; ++i) {
    assert(agx_c2_step(&g, ~0ull - 1, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == i);
    assert(agx_c2_replayed(&g, 0, &closed));
  }
  assert(agx_c2_step(&g, ~0ull - 1, &h, &closed) == AGX_C2_STEP_REPLAY && h.sequence == 1000);
  assert(agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_step(&g, 0, &h, &closed) == AGX_C2_STEP_SLEEP && g.count == 0 && g.egress == AGX_C2_FIFO_ENTRIES + 1);
  assert(!agx_c2_push(0, &e) && !agx_c2_take(&g, &e) && !agx_c2_replayed(&g, 0, &closed));
  assert(agx_c2_admit(0, 0, 0) == AGX_C2_ADMIT_REMOVED && agx_c2_step(0, 0, 0, 0) == AGX_C2_STEP_EXIT);
''',
}


@unittest.skipUnless(shutil.which('cc') or shutil.which('clang'), 'no host C compiler')
class Gate(unittest.TestCase):
    def build_and_run(self, name, body):
        cc = shutil.which('cc') or shutil.which('clang')
        src = PRELUDE + 'int main(void) {\n' + body + '  return 0;\n}\n'
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d)
            (p / 't.c').write_text(src)
            subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wconversion', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', '-I', str(GATE.parent), str(p / 't.c'), '-o', str(p / 't')],
                           check=True)
            subprocess.run([str(p / 't')], check=True)

    def test_cases(self):
        for name, body in CASES.items():
            with self.subTest(name):
                self.build_and_run(name, body)

    def test_cpp_compiles(self):
        # the DDI includes the header from C++ (MSVC /W4 /WX): it must also compile as C++ without warnings
        cxx = shutil.which('c++') or shutil.which('clang++')
        if not cxx:
            self.skipTest('no host C++ compiler')
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d)
            (p / 't.cpp').write_text(PRELUDE + 'int main() { reset(); AgxC2Entry e = mk(1, 1, 0); return agx_c2_push(&g, &e) ? 0 : 1; }\n')
            subprocess.run([cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wconversion', '-I', str(GATE.parent),
                            str(p / 't.cpp'), '-o', str(p / 't')], check=True)

    def test_every_state_and_step_is_exercised(self):
        text = '\n'.join(CASES.values())
        for token in ('AGX_C2_ADMIT_IMMEDIATE', 'AGX_C2_ADMIT_DEFER_INGRESS', 'AGX_C2_ADMIT_DEFER_FIFO',
                      'AGX_C2_ADMIT_REMOVED', 'AGX_C2_ADMIT_STOPPED', 'AGX_C2_STEP_SLEEP', 'AGX_C2_STEP_WAIT',
                      'AGX_C2_STEP_REPLAY', 'AGX_C2_STEP_DROP', 'AGX_C2_STEP_EXIT', 'AGX_C2_IDLE', 'AGX_C2_DEFERRING',
                      'AGX_C2_DRAINING', 'AGX_C2_REMOVED', 'AGX_C2_STOPPED', 'agx_c2_remove', 'agx_c2_stop'):
            self.assertIn(token, text)


if __name__ == '__main__':
    unittest.main()
