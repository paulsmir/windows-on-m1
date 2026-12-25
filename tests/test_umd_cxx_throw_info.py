"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The UMD's vectored C++-throw receipt runs in every process that loads the
UMD. Portal 2 (x86) died with 0xc0000005 at Umd32+0x6b6bd because the receipt
followed ExceptionInformation[2] of a rethrow (`throw;`, throw information
NULL) and read address 0xC; the __try around the load did not cover it in the
clang-cl x86 build (PORTAL2-DIAG-2026-12-16). This test catches:
- a walk that dereferences a rethrow, short, foreign or base-less record
  (ASan turns the NULL+12 read into a failure);
- a walk that follows a zero link inside the throw information;
- a wrong type-name decode for a valid record on either link layout;
- a receipt whose __try body loads from the record itself instead of calling
  the non-inlined walk helper (the clang-cl x86/x64 fault-coverage contract);
- a process's last fault or throw hidden behind repeats of an earlier one
  (EXP3286: the lines of a game that vanished ended before its last cause).
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
UMD = ROOT / 'drivers/apple-agx/render-admission/umd'
INC = UMD / 'include'
SRC = UMD / 'src/umd.c'

BODY = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "umd_cxx_throw_info.h"

/* The production helper's order: decision, then walk. */
static const char *decode(uint32_t code, uint32_t count, uintptr_t p0,
                          uintptr_t p2, uintptr_t p3, int image_relative) {
  uintptr_t info, base;
  if (!AdmissionUmdCxxThrowWalkable(code, count, p0, p2, p3, image_relative,
                                    &info, &base))
    return NULL;
  return AdmissionUmdCxxThrowTypeName(
      info, base, image_relative ? ADMISSION_UMD_CXX_NAME_OFFSET_64
                                 : ADMISSION_UMD_CXX_NAME_OFFSET_32);
}

/* One image: ThrowInfo at 0x00, CatchableTypeArray at 0x40, CatchableType at
 * 0x80, TypeDescriptor at 0xc0; links are offsets from the image start. */
static _Alignas(16) unsigned char image[0x200];
static void put32(uint32_t off, uint32_t v) { memcpy(image + off, &v, 4); }
static void build(uint32_t name_offset) {
  memset(image, 0, sizeof(image));
  put32(0x0c, 0x40);           /* ThrowInfo.pCatchableTypeArray */
  put32(0x40, 2);              /* nCatchableTypes */
  put32(0x44, 0x80);           /* arrayOfCatchableTypes[0] */
  put32(0x84, 0xc0);           /* CatchableType.pType */
  strcpy((char *)image + 0xc0 + name_offset, ".?AV_com_error@@");
}

int main(void) {
  const uint32_t C = ADMISSION_UMD_CXX_EXCEPTION_CODE;
  const uintptr_t M = ADMISSION_UMD_CXX_EH_MAGIC;
  const uintptr_t base = (uintptr_t)image;
  const char *name;
  uintptr_t info = 1, b = 1;

  /* Rethrow: object and throw information NULL. Must not be walked on either
   * layout (old code read *(NULL + 12)). */
  assert(decode(C, 3, M, 0, 0, 0) == NULL);
  assert(decode(C, 4, M, 0, base, 1) == NULL);
  assert(!AdmissionUmdCxxThrowWalkable(C, 3, M, 0, 0, 0, &info, &b));
  assert(info == 0 && b == 0);

  /* Short records: 32-bit needs 3 parameters, 64-bit needs the image base. */
  assert(decode(C, 2, M, base, 0, 0) == NULL);
  assert(decode(C, 0, M, base, 0, 0) == NULL);
  assert(decode(C, 3, M, base, base, 1) == NULL);
  assert(decode(C, 4, M, base, 0, 1) == NULL);

  /* Not an MSVC C++ throw. */
  assert(decode(0xC0000005u, 4, M, base, base, 1) == NULL);
  assert(decode(C, 4, 0x19930521u, base, base, 1) == NULL);

  /* Valid 64-bit layout: links relative to ExceptionInformation[3]. */
  build(ADMISSION_UMD_CXX_NAME_OFFSET_64);
  name = decode(C, 4, M, base, base, 1);
  assert(name != NULL && strcmp(name, "_com_error@@") == 0);

  /* Valid 32-bit name offset; links taken from the same base so the walk is
   * exercised on a 64-bit host (the x86 caller passes base 0). */
  build(ADMISSION_UMD_CXX_NAME_OFFSET_32);
  name = AdmissionUmdCxxThrowTypeName(base, base,
                                      ADMISSION_UMD_CXX_NAME_OFFSET_32);
  assert(name != NULL && strcmp(name, "_com_error@@") == 0);
  assert(AdmissionUmdCxxThrowWalkable(C, 3, M, base, 0, 0, &info, &b));
  assert(info == base && b == 0);

  /* Zero links inside the throw information stop the walk. */
  build(ADMISSION_UMD_CXX_NAME_OFFSET_64);
  put32(0x84, 0);
  assert(decode(C, 4, M, base, base, 1) == NULL);
  build(ADMISSION_UMD_CXX_NAME_OFFSET_64);
  put32(0x44, 0);
  assert(decode(C, 4, M, base, base, 1) == NULL);
  build(ADMISSION_UMD_CXX_NAME_OFFSET_64);
  put32(0x40, 0);
  assert(decode(C, 4, M, base, base, 1) == NULL);
  build(ADMISSION_UMD_CXX_NAME_OFFSET_64);
  put32(0x0c, 0);
  assert(decode(C, 4, M, base, base, 1) == NULL);

  /* A name shorter than the ".?A?" prefix is not skipped past its end. */
  build(ADMISSION_UMD_CXX_NAME_OFFSET_64);
  strcpy((char *)image + 0xc0 + 16, ".?A");
  name = decode(C, 4, M, base, base, 1);
  assert(name != NULL && strcmp(name, ".?A") == 0);

  puts("cxx throw info: PASS");
  return 0;
}
'''


def receipt_functions(text):
    start = text.index('static __declspec(noinline) void AdmissionUmdCxxThrowWalk(')
    receipt = text.index('static void AdmissionUmdCxxThrowReceipt(EXCEPTION_POINTERS *Info) {')
    end = text.index('\n}\n', receipt)
    return text[start:receipt], text[receipt:end]


FAULT_SHIM = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef unsigned UINT; typedef int BOOL, HRESULT, SRWLOCK; typedef void *PVOID; typedef uintptr_t ULONG_PTR;
#define FALSE 0
#define TRUE 1
#define SRWLOCK_INIT 0
#define EXCEPTION_ACCESS_VIOLATION 0xc0000005u
#define EXCEPTION_ILLEGAL_INSTRUCTION 0xc000001du
#define EXCEPTION_INT_DIVIDE_BY_ZERO 0xc0000094u
typedef struct { UINT ExceptionCode, NumberParameters; PVOID ExceptionAddress; ULONG_PTR ExceptionInformation[15]; } EXCEPTION_RECORD;
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
static PVOID InterlockedCompareExchangePointer(PVOID volatile *p, PVOID v, PVOID c) { PVOID old = *p; if (old == c) *p = v; return old; }
static UINT GetCurrentThreadId(void) { return 7; }
static UINT lines, last;
static void AdmissionUmdModuleOffset(ULONG_PTR a, UINT *n, UINT *o) { n[0] = n[1] = 1; *o = (UINT)a; }
static void AdmissionUmdDiagnostic(const char *s, HRESULT hr, const UINT *v, UINT n) {
  assert(!strcmp(s, "reject-fault") && hr < 0 && n == 7u); ++lines; last = v[3];
}
static void AdmissionUmdDiagnosticFlush(void) {}
'''

FAULT_MAIN = r'''
int main(void) {
  EXCEPTION_RECORD r = {EXCEPTION_ACCESS_VIOLATION, 2, (PVOID)0x1000, {0, 4}};
  for (int i = 0; i < 1000; ++i) AdmissionUmdFaultSite(&r);  /* a probe that repeats */
  assert(lines == 1u && last == 0x1000u);
  r.ExceptionAddress = (PVOID)0x2000;                        /* the fatal one */
  AdmissionUmdFaultSite(&r);
  assert(lines == 2u && last == 0x2000u);
  r.ExceptionCode = 0xE06D7363u; r.ExceptionAddress = (PVOID)0x3000;
  AdmissionUmdFaultSite(&r);                                 /* a C++ throw is not a fault */
  assert(lines == 2u);
  r.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
  for (uintptr_t i = 0; i < 200; ++i) { r.ExceptionAddress = (PVOID)(0x10000 + i); AdmissionUmdFaultSite(&r); }
  assert(lines == 64u);                                      /* bounded */
  UINT a[3] = {1, 2, 3}, b[3] = {1, 2, 4};
  assert(AdmissionUmdCxxSiteCount(a, 0));
  for (int i = 0; i < 40; ++i) assert(!AdmissionUmdCxxSiteCount(a, 0));
  assert(AdmissionUmdCxxSiteCount(b, 0));
  return 0;
}
'''


class CxxThrowInfo(unittest.TestCase):
    def test_decision_and_walk_on_host(self):
        self.assertTrue((INC / 'umd_cxx_throw_info.h').exists(),
                        'missing host-testable C++ throw decode')
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'test.c'
            exe = Path(d) / 'test'
            src.write_text(BODY)
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', '-I', str(INC),
                            str(src), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True,
                                 text=True).stdout
            self.assertIn('cxx throw info: PASS', out)

    def test_receipt_loads_only_through_noinline_helper(self):
        text = SRC.read_text()
        self.assertIn('#include "umd_cxx_throw_info.h"', text)
        self.assertIn('static __declspec(noinline) void AdmissionUmdCxxThrowWalk(', text,
                      'record walk must be a non-inlined callee of the __try')
        walk, receipt = receipt_functions(text)
        # The decision precedes every load in the helper.
        decide = walk.index('AdmissionUmdCxxThrowWalkable(')
        self.assertLess(decide, walk.index('AdmissionUmdCxxThrowTypeName('))
        self.assertLess(decide, walk.index('ExceptionInformation[1]'))
        # The receipt's first __try body is exactly the helper call; the
        # receipt itself never reads the record's parameters.
        body = re.search(r'__try \{(.*?)\} __except', receipt, re.S).group(1)
        self.assertEqual(body.strip(),
                         'AdmissionUmdCxxThrowWalk(record, thrown, more, strings);')
        self.assertNotIn('ExceptionInformation', receipt)
        self.assertIn('static __declspec(noinline) void AdmissionUmdCxxString(', text,
                      'string copy must stay a callee of its __try')

    def test_each_fault_and_throw_site_is_named_once(self):
        text = SRC.read_text()

        def function(marker):
            start = text.index(marker)
            return text[start:text.index('\n}\n', start) + 3]
        table = text[text.index('#define ADMISSION_UMD_CXX_SITES'):text.index('static UINT AdmissionUmdCxxCycle;')]
        body = FAULT_SHIM + table + function('static BOOL AdmissionUmdCxxSiteCount(') + \
            '#define ADMISSION_UMD_FAULT_SITES 64u\n' + function('static void AdmissionUmdFaultSite(') + FAULT_MAIN
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'fault.c'
            src.write_text(body)
            exe = Path(tmp) / 'fault'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Werror', '-fsanitize=address,undefined',
                            str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
        # the 33rd throw and later are kept when their site is new
        self.assertIn('(ddisplayResult || d3d11Com || first)', function('static void AdmissionUmdCxxThrowReceipt('))


if __name__ == '__main__':
    unittest.main()
