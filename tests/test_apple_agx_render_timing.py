"""Check the production fixed-panel timing projection against EXP495 live data."""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class PanelTimingTests(unittest.TestCase):
    def test_target_initialization_preserves_allocator_minimum_refresh_sentinel(self):
        source = (ROOT / 'drivers/apple-agx/render-admission/src/display.c').read_text()
        # 0b4ee48db: one helper adds every target mode, native or scaled.
        helpers = [re.search(pattern + r'\(.*?^}', source, re.S | re.M) for pattern in (
            'static VOID AdmissionFillPanelSignalInfo',
            'static VOID AdmissionFillScaledSignalInfo',
            'static BOOLEAN AdmissionDisplayTargetIsNative',
            'static NTSTATUS AdmissionDisplayAddTargetMode')]
        for helper in helpers:
            self.assertIsNotNone(helper)
        shim = r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
#define VOID void
#define CONST const
#define TRUE 1
#define FALSE 0
#define APPLE_AGX_SCANOUT_J313_WIDTH 2560u
#define APPLE_AGX_SCANOUT_J313_HEIGHT 1600u
#define D3DKMDT_MP_NOTPREFERRED 2u
typedef uint32_t ULONG,UINT;typedef unsigned long long ULONGLONG;typedef int NTSTATUS,BOOLEAN;
typedef void *D3DKMDT_HVIDPNTARGETMODESET;
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define NT_SUCCESS(s) ((s)>=0)
#define D3DKMDT_VSS_OTHER 255u
#define D3DDDI_VSSLO_PROGRESSIVE 1u
#define D3DKMDT_MP_PREFERRED 1u
typedef struct {uint32_t Numerator,Denominator;} RATIONAL;
typedef struct {uint32_t cx,cy;} SIZE2;
typedef struct {uint32_t VideoStandard; SIZE2 TotalSize,ActiveSize;
 RATIONAL VSyncFreq,HSyncFreq; uint64_t PixelRate; uint32_t ScanLineOrdering;}
 D3DKMDT_VIDEO_SIGNAL_INFO;
typedef struct {uint32_t Id; D3DKMDT_VIDEO_SIGNAL_INFO VideoSignalInfo;
 uint32_t Preference; RATIONAL MinimumVSyncFreq;} D3DKMDT_VIDPN_TARGET_MODE;
typedef struct {
 NTSTATUS (*pfnCreateNewModeInfo)(void *,D3DKMDT_VIDPN_TARGET_MODE **);
 NTSTATUS (*pfnAddMode)(void *,D3DKMDT_VIDPN_TARGET_MODE *);
 NTSTATUS (*pfnReleaseModeInfo)(void *,D3DKMDT_VIDPN_TARGET_MODE *);
} DXGK_VIDPNTARGETMODESET_INTERFACE;
'''
        cases = r'''
static D3DKMDT_VIDPN_TARGET_MODE mode;
static unsigned added;
static NTSTATUS create(void *set,D3DKMDT_VIDPN_TARGET_MODE **out) {(void)set;*out=&mode;return 0;}
static NTSTATUS add(void *set,D3DKMDT_VIDPN_TARGET_MODE *m) {(void)set;assert(m==&mode);++added;return 0;}
static NTSTATUS release(void *set,D3DKMDT_VIDPN_TARGET_MODE *m) {(void)set;(void)m;assert(0);return 0;}
int main(void) {
 const DXGK_VIDPNTARGETMODESET_INTERFACE sets={create,add,release};
 mode.Id=37;
 mode.MinimumVSyncFreq.Numerator=UINT32_MAX;
 mode.MinimumVSyncFreq.Denominator=UINT32_MAX;
 assert(AdmissionDisplayAddTargetMode(&sets,&mode,2560u,1600u)==0 && added==1);
 assert(mode.MinimumVSyncFreq.Numerator==UINT32_MAX);
 assert(mode.MinimumVSyncFreq.Denominator==UINT32_MAX);
 assert(mode.Id==37);
 assert(mode.Preference==D3DKMDT_MP_PREFERRED);
 assert(mode.VideoSignalInfo.PixelRate==266630000ULL);
 assert(mode.VideoSignalInfo.TotalSize.cx==2642);
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            program = Path(tmp) / 'target.c'
            program.write_text(shim + '\n'.join(h.group(0) for h in helpers) + cases)
            binary = Path(tmp) / 'target'
            subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra',
                            '-Werror','-fsanitize=address,undefined',str(program),
                            '-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True)

    def test_actual_signal_tuple_has_native_totals_and_consistent_frequencies(self):
        source = (ROOT / 'drivers/apple-agx/render-admission/src/display.c').read_text()
        match = re.search(r'static VOID AdmissionFillPanelSignalInfo\(.*?^}',
                          source, re.S | re.M)
        self.assertIsNotNone(match, 'Native signal-info projection is missing')
        shim = r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
#define VOID void
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define D3DKMDT_VSS_OTHER 255u
#define D3DDDI_VSSLO_PROGRESSIVE 1u
typedef struct {uint32_t Numerator, Denominator;} RATIONAL;
typedef struct {uint32_t cx,cy;} SIZE2;
typedef struct {uint32_t VideoStandard; SIZE2 TotalSize,ActiveSize;
 RATIONAL VSyncFreq,HSyncFreq; uint64_t PixelRate; uint32_t ScanLineOrdering;}
 D3DKMDT_VIDEO_SIGNAL_INFO;
'''
        cases = r'''
int main(void) {
 D3DKMDT_VIDEO_SIGNAL_INFO signal;
 memset(&signal,0xa5,sizeof(signal));
 AdmissionFillPanelSignalInfo(&signal);
 assert(signal.ActiveSize.cx==2560 && signal.ActiveSize.cy==1600);
 assert(signal.TotalSize.cx==2642 && signal.TotalSize.cy==1682);
 assert(signal.PixelRate==266630000ULL);
 assert(signal.HSyncFreq.Numerator!=0 && signal.HSyncFreq.Denominator!=0);
 assert(signal.VSyncFreq.Numerator!=0 && signal.VSyncFreq.Denominator!=0);
 assert((uint64_t)signal.HSyncFreq.Numerator*2642 ==
        signal.PixelRate*signal.HSyncFreq.Denominator);
 assert((uint64_t)signal.VSyncFreq.Numerator*2642*1682 ==
        signal.PixelRate*signal.VSyncFreq.Denominator);
 assert(signal.ScanLineOrdering==D3DDDI_VSSLO_PROGRESSIVE);
 assert(signal.VideoStandard==D3DKMDT_VSS_OTHER);
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            program = Path(tmp) / 'timing.c'
            program.write_text(shim + match.group(0) + cases)
            binary = Path(tmp) / 'timing'
            subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra',
                            '-Werror','-fsanitize=address,undefined',str(program),
                            '-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True)


if __name__ == '__main__':
    unittest.main()
