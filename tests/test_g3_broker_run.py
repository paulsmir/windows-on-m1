"""MAP_RUN: one broker call maps a run of consecutive leaf entries.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a run that ends in another broker or KMD state than the single calls, a page
  list read twice by m1n1, a changed request sequence on an m1n1 without
  MAP_RUN (tests/g3_broker_run_replay.c, with the real m1n1 broker);
- a Wom1BrokerRun reader that turns runs off for anything but REG_DWORD 0, or
  a start path that queries the capability although runs are switched off.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

from test_g3_retained_slots import function, m1n1_source

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / 'drivers/apple-agx/shared'
RENDER = ROOT / 'drivers/apple-agx/render-admission'
FLAGS = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
         '-fsanitize=address,undefined']


def kmd_functions():
    paging = (RENDER / 'src/gpuva_g3_paging_windows.c').read_text()
    private = (RENDER / 'src/gpuva_g3_private.h').read_text().replace(
        'static inline ', 'static ')
    g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
    return '\n'.join([function(private, 'AdmissionG3NativeInvalidatePtes')] +
                     [function(paging, n) for n in (
                         'AdmissionG3GroupComplete', 'AdmissionG3MapGroupRun',
                         'AdmissionG3UpdateLeaf')] +
                     [function(g3, n) for n in (
                         'AdmissionG3TvbUnmapPages', 'AdmissionG3TvbMapBlock')])


class BrokerRunReplay(unittest.TestCase):
    def replay(self, *defines):
        m1n1 = m1n1_source()
        if m1n1 is None:
            self.skipTest('m1n1_windows is uninitialized (set AGX_M1N1_SOURCE); '
                          'never replace the real broker with a stub')
        if 'AGX_GPUVA_V5_MAP_RUN' not in (
                m1n1 / 'src/hv_agx_retained_platform.c').read_text():
            self.skipTest('this m1n1 has no MAP_RUN')
        with tempfile.TemporaryDirectory(prefix='broker-run-') as tmp:
            d = Path(tmp)
            shutil.copytree(m1n1 / 'src', d / 'm1n1/src')
            shutil.copytree(m1n1 / 'tests', d / 'm1n1/tests')
            (d / 'drivers/apple-agx').mkdir(parents=True)
            (d / 'drivers/apple-agx/shared').symlink_to(SHARED.resolve())
            platform = (m1n1 / 'src/hv_agx_retained_platform.c').read_text()
            case = (ROOT / 'tests/g3_broker_run_replay.c').read_text()
            for marker, text in (('/* GPUVA_EXECUTE */', function(platform, 'gpuva_execute')),
                                 ('/* KMD_FUNCTIONS */', kmd_functions())):
                self.assertEqual(case.count(marker), 1)
                case = case.replace(marker, text)
            (d / 'case.c').write_text(case)
            subprocess.run([os.environ.get('CC', 'clang'), '-O1', *FLAGS, *defines,
                            '-I' + str(d / 'm1n1/src'), '-I' + str(d / 'm1n1/tests'),
                            '-I' + str(SHARED / 'include'), '-I' + str(RENDER / 'include'),
                            str(d / 'case.c'),
                            str(d / 'm1n1/src/hv_agx_gpuva_v5.c'),
                            str(d / 'm1n1/src/hv_agx_gpuva_v5_mmio.c'),
                            str(SHARED / 'src/apple_agx_uat.c'),
                            str(SHARED / 'src/apple_agx_gpuva_broker_v5_client.c'),
                            str(SHARED / 'src/apple_agx_gpuva_g3_graph.c'),
                            str(SHARED / 'src/apple_agx_gpuva_g3_translation.c'),
                            '-o', str(d / 'case')], check=True, timeout=120)
            ran = subprocess.run([str(d / 'case')], capture_output=True, text=True,
                                 timeout=110)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn('g3_broker_run_replay: PASS', ran.stdout)
            if os.environ.get('BROKER_RUN_VERBOSE'): print(ran.stdout)

    def test_runs_equal_single_calls(self):
        self.replay()

    def test_native_staging_update_never_uses_a_run(self):
        self.replay('-DAPPLE_AGX_NATIVE_STAGING')

    def test_nodes_from_slabs_change_nothing(self):
        self.replay('-DNODE_SLAB')


class BrokerRunSwitch(unittest.TestCase):
    def test_only_dword_zero_switches_runs_off(self):
        reader = function((RENDER / 'src/gpuva_g3_windows.c').read_text(),
                          'AdmissionBrokerRunDisabled')
        with tempfile.TemporaryDirectory(prefix='broker-run-switch-') as tmp:
            d = Path(tmp)
            (d / 'case.c').write_text(r'''
#include <assert.h>
#include <string.h>
#include <wchar.h>
typedef unsigned ULONG; typedef unsigned long long ULONGLONG;
typedef unsigned char UCHAR; typedef int BOOLEAN; typedef void *HANDLE;
typedef struct {const wchar_t *text;} UNICODE_STRING;
typedef struct {ULONG TitleIndex,Type,DataLength;UCHAR Data[1];}
    KEY_VALUE_PARTIAL_INFORMATION,*PKEY_VALUE_PARTIAL_INFORMATION;
typedef struct {void *PhysicalDeviceObject;} ADMISSION_CONTEXT;
#define TRUE 1
#define FALSE 0
#define PLUGPLAY_REGKEY_DEVICE 1
#define KEY_QUERY_VALUE 1
#define KeyValuePartialInformation 2
#define REG_DWORD 4
#define NT_SUCCESS(s) ((s)>=0)
static ULONG value,type,length; static int query,opened,closed,open_result;
static int IoOpenDeviceRegistryKey(void *p,int k,int a,HANDLE *h) {
  assert(k==1 && a==1); if (open_result) return open_result; *h=p; ++opened; return 0;}
static void RtlInitUnicodeString(UNICODE_STRING *s,const wchar_t *t) {s->text=t;}
static int ZwQueryValueKey(HANDLE k,UNICODE_STRING *n,int w,
    PKEY_VALUE_PARTIAL_INFORMATION v,ULONG cap,ULONG *bytes) {
  assert(k && w==2 && cap>=16 && !wcscmp(n->text,L"Wom1BrokerRun"));
  v->Type=type;v->DataLength=length;memcpy(v->Data,&value,4);*bytes=16;return query;}
static void ZwClose(HANDLE k) {assert(k);++closed;}
''' + reader + r'''
int main(void) {
  int device; ADMISSION_CONTEXT c={&device};
  type=REG_DWORD;length=4;value=0;
  assert(AdmissionBrokerRunDisabled(&c));                 /* 0: off */
  value=1; assert(!AdmissionBrokerRunDisabled(&c));
  value=2; assert(!AdmissionBrokerRunDisabled(&c));
  value=0;length=2; assert(!AdmissionBrokerRunDisabled(&c));
  length=4;type=3; assert(!AdmissionBrokerRunDisabled(&c));
  type=REG_DWORD;query=-1; assert(!AdmissionBrokerRunDisabled(&c)); /* absent */
  assert(opened==6 && closed==6);
  open_result=-1; assert(!AdmissionBrokerRunDisabled(&c) && closed==6);
  c.PhysicalDeviceObject=0; assert(!AdmissionBrokerRunDisabled(&c));
  return 0;
}
''')
            subprocess.run([os.environ.get('CC', 'clang'), *FLAGS, str(d / 'case.c'),
                            '-o', str(d / 'case')], check=True, timeout=60)
            subprocess.run([str(d / 'case')], check=True, timeout=30)

    def test_start_queries_after_the_mailbox_and_only_when_allowed(self):
        start = function((RENDER / 'src/gpuva_g3_windows.c').read_text(),
                         'AdmissionGpuvaG3Start')
        self.assertRegex(start, re.compile(
            r'AdmissionG3AttachMailbox\(state\);\s*'
            r'if \(!AdmissionBrokerRunDisabled\(context\)\)\s*'
            r'\(void\)AppleAgxGpuvaV5ClientEnableRuns\(&state->Client\);'))


if __name__ == '__main__':
    unittest.main()
