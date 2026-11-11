"""Wom1GpuReset v7: the TDR-3H-R1 host-halt recovery (Wom1TdrHaltRecover).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The R1 reading (reset succeeded / resumed but job silent / still halted /
  not acknowledged / skipped) comes from these bytes only. A decoder field
  order that differs from the C struct, or a v7 tail read at the wrong
  offset, would report a wrong outcome, a wrong N or a wrong hung queue.
- The real EXP2340 v6 record must keep decoding exactly as before v7
  (fixtures/exp2340_wom1_gpu_reset_v6.{hex,json}: bytes from the guest,
  expected output from the pre-v7 decoder).
- The outcome rule: only a PENDING outcome of an ADAPTER reset is
  classified, so the switch-off block (all zero) stays zero and an engine
  reset never relabels a host-halt result; a failed reset without an owned
  end sample is UNOBSERVED, never guessed as silent or halted.
- The step rule: the recovery routine runs only after a sent and
  acknowledged halt; every other path writes nothing more.
- "Never" and "no event"/"no queue" are not values (0xffffffff sentinels).
"""
import json
import pathlib
import re
import struct
import unittest

from test_render_gpu_reset_receipt_v5 import RENDER, run_c
from test_wom1_gpu_fault_receipt import DECODER

FIXTURES = pathlib.Path(__file__).resolve().parent / "fixtures"

PROGRAM = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "render_gpu_fault.h"

static unsigned outcome(ADMISSION_GPU_TDR_HALT_RECOVER *r, unsigned entry,
                        unsigned succeeded) {
  return AdmissionTdrHaltRecoverOutcome(r, entry, succeeded);
}

int main(void) {
  ADMISSION_GPU_RESET_RECEIPT reset;
  ADMISSION_GPU_TDR_HALT_RECOVER *r = &reset.HaltRecover, z;
  ADMISSION_GPU_RECOVERY_SNAPSHOT s;
  unsigned sent, ok, acked, value;
  assert(offsetof(ADMISSION_GPU_RESET_RECEIPT, HaltObserve) == 1064u);
  assert(offsetof(ADMISSION_GPU_RESET_RECEIPT, HaltRecover) == 1144u);
  assert(sizeof(ADMISSION_GPU_TDR_HALT_RECOVER) == 30u * 4u);
  assert(sizeof(reset) == 1144u + 30u * 4u);

  /* Step rule: only sent + acknowledged calls the routine. */
  for (sent = 0u; sent < 2u; ++sent)
    for (ok = 0u; ok < 2u; ++ok)
      for (acked = 0u; acked < 2u; ++acked) {
        value = AdmissionTdrHaltRecoverStep(sent, ok, acked);
        assert((value == ADMISSION_TDR_RECOVER_SKIP_NONE) == (sent && ok && acked));
        assert(sent || value == ADMISSION_TDR_RECOVER_SKIP_HALT);
        assert(!sent || ok || value == ADMISSION_TDR_RECOVER_SKIP_SEND);
        assert(!sent || !ok || acked || value == ADMISSION_TDR_RECOVER_SKIP_NOT_ACKED);
      }

  /* Outcome rule. */
  memset(&z, 0, sizeof(z));
  assert(outcome(NULL, ADMISSION_GPU_RESET_ADAPTER, 1u) == ADMISSION_TDR_RECOVER_OUTCOME_NONE);
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 1u) == ADMISSION_TDR_RECOVER_OUTCOME_NONE);
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 0u) == ADMISSION_TDR_RECOVER_OUTCOME_NONE);
  z.Outcome = ADMISSION_TDR_RECOVER_OUTCOME_NOT_ACKED;
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 1u) == ADMISSION_TDR_RECOVER_OUTCOME_NOT_ACKED);
  z.Outcome = ADMISSION_TDR_RECOVER_OUTCOME_PENDING;
  assert(outcome(&z, ADMISSION_GPU_RESET_ENGINE, 1u) == ADMISSION_TDR_RECOVER_OUTCOME_PENDING);
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 1u) ==
         ADMISSION_TDR_RECOVER_OUTCOME_RESET_SUCCEEDED);
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 0u) == ADMISSION_TDR_RECOVER_OUTCOME_UNOBSERVED);
  z.QuiesceEnd = 1u;
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 0u) == ADMISSION_TDR_RECOVER_OUTCOME_JOB_SILENT);
  z.AtQuiesceEnd[2] = 1u;
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 0u) ==
         ADMISSION_TDR_RECOVER_OUTCOME_STILL_HALTED);
  assert(outcome(&z, ADMISSION_GPU_RESET_ADAPTER, 1u) ==
         ADMISSION_TDR_RECOVER_OUTCOME_RESET_SUCCEEDED);

  /* Hung queue: first masked queue whose read done differs from its end. */
  memset(&s, 0, sizeof(s));
  assert(AdmissionTdrHaltRecoverHungQueue(NULL) == ADMISSION_TDR_RECOVER_NO_QUEUE);
  assert(AdmissionTdrHaltRecoverHungQueue(&s) == ADMISSION_TDR_RECOVER_NO_QUEUE);
  s.Captured = 1u;
  assert(AdmissionTdrHaltRecoverHungQueue(&s) == ADMISSION_TDR_RECOVER_NO_QUEUE);
  s.QueueMask = 3u;  /* render: TA and 3D */
  assert(AdmissionTdrHaltRecoverHungQueue(&s) == 0u);
  s.Queues[1].ReadMask = 2u; s.Queues[1].Done = 1u; s.Queues[1].ExpectedDone = 2u;
  assert(AdmissionTdrHaltRecoverHungQueue(&s) == 1u);
  s.Queues[0].ReadMask = 2u; s.Queues[0].Done = 5u; s.Queues[0].ExpectedDone = 6u;
  assert(AdmissionTdrHaltRecoverHungQueue(&s) == 0u);
  s.QueueMask = 4u;  /* compute; done not read -> still the job's queue */
  assert(AdmissionTdrHaltRecoverHungQueue(&s) == 2u);

  /* A resumed host halt whose reset failed with the firmware still running. */
  memset(&reset, 0, sizeof(reset));
  reset.Version = ADMISSION_GPU_RESET_RECEIPT_VERSION; reset.Bytes = sizeof(reset);
  reset.Entry = ADMISSION_GPU_RESET_ADAPTER;
  reset.HaltObserve.Observe = ADMISSION_TDR_HALT_OBSERVE_RAN;
  reset.HaltObserve.Endpoint = 0x21u; reset.HaltObserve.Acked = 1u;
  reset.HaltObserve.FirstChangeMs = 2u; reset.HaltObserve.AckMs = 2u;
  r->Recover = ADMISSION_TDR_HALT_RECOVER_RAN;
  r->SkipReason = ADMISSION_TDR_RECOVER_SKIP_NONE;
  r->HostCount = 3u; r->Fence = 0x51u; r->ResumeWritten = 1u; r->RecoverMs = 1u;
  r->Outcome = ADMISSION_TDR_RECOVER_OUTCOME_PENDING;
  r->HaltedZeroMs = 0u; r->ResumeClearMs = 4u; r->ReHaltMs = ADMISSION_TDR_RECOVER_NEVER;
  r->Samples = 1001u; r->EventsAfter = 2u; r->LastEventKind = 4u;
  r->HungQueue = 2u; r->HungDone = 1u; r->HungWrite = 2u; r->HungStamp = 0x80u;
  r->HungExpectedStamp = 0x81u; r->HungReadMask = 7u;
  r->QueueResult = ADMISSION_TDR_RECOVER_QUEUE_OK;
  r->AfterResume[0] = 4u; r->AfterResume[1] = 0u; r->AfterResume[2] = 0u; r->AfterResume[3] = 1u;
  r->AtQuiesceEnd[0] = 4u; r->AtQuiesceEnd[1] = 1u; r->AtQuiesceEnd[2] = 0u;
  r->AtQuiesceEnd[3] = 0u;
  r->QuiesceEnd = 1u; r->QuiesceEndMs = 1000u;
  r->Outcome = AdmissionTdrHaltRecoverOutcome(r, reset.Entry, 0u);
  assert(r->Outcome == ADMISSION_TDR_RECOVER_OUTCOME_JOB_SILENT);
  assert(fwrite(&reset, 1, sizeof(reset), stdout) == sizeof(reset));
  return 0;
}
'''


def blank(version, size):
    data = bytearray(size)
    struct.pack_into('<2I', data, 0, version, size)
    return data


def recover_words(**fields):
    names = ('recover skip host_count fence resumed recover_ms outcome quiesce_end '
             'halted_zero_ms resume_clear_ms rehalt_ms quiesce_end_ms samples events '
             'last_kind queue done write stamp expected_stamp').split()
    words = [0] * 30
    if 'queue_result' in fields:
        words[29] = fields.pop('queue_result')
    for name, value in fields.items():
        words[names.index(name)] = value
    return words


class ReceiptV7(unittest.TestCase):
    def test_c_layout_rules_and_decoder(self):
        data = run_c(PROGRAM, includes=(RENDER / "include",),
                     extra=(RENDER / "src" / "render_gpu_fault.c",))
        self.assertEqual(len(data), DECODER.RESET_V7)
        reset = DECODER.decode_reset(data)
        self.assertEqual(reset['version'], 7)
        self.assertTrue(reset['tdr_halt_observe']['acked'])
        self.assertEqual(reset['tdr_halt_recover'], {
            'recover': 'ran', 'skip_reason': 'none', 'host_count_n': 3, 'fence': '0x51',
            'resume_written': True, 'recover_ms': 1, 'queue_result': 'ok',
            'outcome': 'resumed-job-silent',
            'after_resume': {'halt_count': 4, 'halted': 0, 'resume': 1},
            'halted_zero_ms': 0, 'resume_clear_ms': 4, 'rehalt_ms': None, 'samples': 1001,
            'events_after_resume': {'count': 2, 'last': 'timeout'},
            'quiesce_end': {'halt_count': 4 | (1 << 32), 'halted': 0, 'resume': 0},
            'quiesce_end_ms': 1000,
            'hung_queue': {'queue': 'compute', 'done': 1, 'write': 2, 'stamp': '0x80',
                           'expected_stamp': '0x81'}})

    def test_exp2340_v6_record_decodes_as_before(self):
        data = bytes.fromhex((FIXTURES / 'exp2340_wom1_gpu_reset_v6.hex').read_text())
        self.assertEqual(len(data), DECODER.RESET_V6)
        expected = json.loads((FIXTURES / 'exp2340_wom1_gpu_reset_v6.json').read_text())
        decoded = json.loads(json.dumps(DECODER.decode_reset(data)))
        self.assertEqual(decoded, expected)
        self.assertNotIn('tdr_halt_recover', decoded)
        self.assertEqual(decoded['tdr_halt_observe']['after'],
                         {'halt_count': 1, 'halted': 1, 'resume': 0})

    def test_v7_sentinels_skips_and_rejections(self):
        data = blank(7, DECODER.RESET_V7)
        self.assertEqual(DECODER.decode_reset(data)['tdr_halt_recover'], {'recover': 'off'})
        DECODER.HALT_RECOVER.pack_into(data, DECODER.RESET_V6, *recover_words(
            recover=2, skip=3, host_count=1, fence=0x40, outcome=5))
        self.assertEqual(DECODER.decode_reset(data)['tdr_halt_recover'], {
            'recover': 'skipped', 'skip_reason': 'not-acknowledged', 'host_count_n': 1,
            'fence': '0x40', 'resume_written': False, 'recover_ms': 0,
            'queue_result': 'not-called', 'outcome': 'not-acknowledged'})
        # Acknowledged, routine refused: still halted, nothing armed.
        DECODER.HALT_RECOVER.pack_into(data, DECODER.RESET_V6, *recover_words(
            recover=1, outcome=4, queue_result=3, halted_zero_ms=0xffffffff, resume_clear_ms=0xffffffff,
            rehalt_ms=0xffffffff, quiesce_end_ms=0xffffffff, last_kind=0xffffffff,
            queue=0xffffffff))
        recover = DECODER.decode_reset(data)['tdr_halt_recover']
        self.assertEqual((recover['outcome'], recover['queue_result'], recover['halted_zero_ms'],
                          recover['quiesce_end'], recover['events_after_resume'],
                          recover['hung_queue']),
                         ('still-halted', 'reset-failed', None, None,
                          {'count': 0, 'last': None}, None))
        DECODER.HALT_RECOVER.pack_into(data, DECODER.RESET_V6, *recover_words(
            recover=1, resumed=1, outcome=7, events=1, last_kind=0xfffffffe,
            queue=0, quiesce_end_ms=0xffffffff))
        recover = DECODER.decode_reset(data)['tdr_halt_recover']
        self.assertEqual((recover['outcome'], recover['events_after_resume']['last'],
                          recover['hung_queue']['done'], recover['quiesce_end_ms']),
                         ('unobserved', 'undecoded', None, None))
        for words in (recover_words(recover=3), recover_words(recover=2, skip=0),
                      recover_words(recover=1, outcome=8), recover_words(recover=2, skip=4),
                      recover_words(recover=1, queue_result=5)):
            bad = blank(7, DECODER.RESET_V7)
            DECODER.HALT_RECOVER.pack_into(bad, DECODER.RESET_V6, *words)
            with self.assertRaises(ValueError):
                DECODER.decode_reset(bad)
        for length in (DECODER.RESET_V6, DECODER.RESET_V7 - 1):
            with self.assertRaises(ValueError):
                DECODER.decode_reset(data[:length])
        struct.pack_into('<I', data, 0, 6)
        with self.assertRaises(ValueError):
            DECODER.decode_reset(data)
        # The host halt kind the routine records decodes by name.
        self.assertEqual(DECODER.EVENT_KINDS[0x85], 'host_halt')

    def test_decoder_names_follow_the_header(self):
        header = (RENDER / "include" / "render_gpu_fault.h").read_text()

        def values(prefix):
            return [int(v) for v in re.findall(r"#define " + prefix + r"\w* (\d+)u", header)]
        self.assertEqual(values('ADMISSION_TDR_HALT_RECOVER_(?:OFF|RAN|SKIPPED)'),
                         list(range(len(DECODER.HALT_RECOVER_STATES))))
        self.assertEqual(values('ADMISSION_TDR_RECOVER_SKIP_'),
                         list(range(len(DECODER.HALT_RECOVER_SKIPS))))
        self.assertEqual(values('ADMISSION_TDR_RECOVER_OUTCOME_'),
                         list(range(len(DECODER.HALT_RECOVER_OUTCOMES))))
        self.assertEqual(values('ADMISSION_TDR_HALT_SKIP_'),
                         list(range(len(DECODER.HALT_SKIP_REASONS))))
        self.assertEqual(values('ADMISSION_TDR_RECOVER_QUEUE_'),
                         list(range(len(DECODER.HALT_RECOVER_QUEUE_RESULTS))))
        self.assertIn('#define ADMISSION_TDR_HOST_HALT_EVENT_KIND 0x85u', header)


if __name__ == "__main__":
    unittest.main()
