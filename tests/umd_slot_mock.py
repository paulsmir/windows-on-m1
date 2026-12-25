"""The real umd_slot_table.h over a test's own slot type, for host tests of UMD functions.

A test program defines its Windows types and ADMISSION_UMD_SCREEN_BUFFER (with SLOT_LINKS first), then
places slot_table(); its device has `ADMISSION_UMD_SLOT_TABLE ScreenBuffers;`."""
import os
from pathlib import Path

# clang reads CPATH: test programs include umd_slot_array.h (plain slots set by hand)
os.environ['CPATH'] = os.pathsep.join(
    p for p in (str(Path(__file__).resolve().parent), os.environ.get('CPATH')) if p)
HEADER = (Path(__file__).resolve().parents[1] /
          'drivers/apple-agx/render-admission/umd/src/umd_slot_table.h')
WIN32 = r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifndef ReadAcquire
#define ReadAcquire(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define WriteRelease(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#endif
'''
HEAP = r'''
#ifndef HEAP_ZERO_MEMORY
#define HEAP_ZERO_MEMORY 8u
#endif
static int SlotHeapRefuse; static long SlotHeapLive;
static inline void *SlotHeapAlloc(size_t n) {
  if (SlotHeapRefuse) return NULL;
  ++SlotHeapLive; return calloc(1, n);
}
static inline int SlotHeapFree(void *p) { --SlotHeapLive; free(p); return 1; }
'''


def slot_table(own_heap=True):
    text = HEADER.read_text()
    if own_heap:  # the test's HeapAlloc may count or refuse; the table keeps its own
        text = (text.replace('HeapAlloc(GetProcessHeap(),\n        HEAP_ZERO_MEMORY, ', 'SlotHeapAlloc(')
                    .replace('HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,\n', 'SlotHeapAlloc(\n')
                    .replace('HeapAlloc(GetProcessHeap(), 0, ', 'SlotHeapAlloc(')
                    .replace('HeapFree(GetProcessHeap(), 0, ', 'SlotHeapFree('))
        assert 'HeapAlloc(Get' not in text and 'HeapFree(Get' not in text
    return WIN32 + (HEAP if own_heap else '') + text
