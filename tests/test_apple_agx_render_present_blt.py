"""Reproduce EXP505's real CDD buffered BLT against the production callback."""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT/'drivers/apple-agx/render-admission'
SHARED = ROOT/'drivers/apple-agx/shared'


class PresentBltTests(unittest.TestCase):
    def test_copy_codec_overlap_clipping_and_read_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary=Path(tmp)/'codec'
            subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=address,undefined','-I',str(RENDER/'include'),'-I',str(SHARED/'include'),
                            str(RENDER/'tests/render_present_test.c'),str(RENDER/'src/render_present.c'),
                            str(RENDER/'src/render_allocation.c'),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True)

    def test_exp505_buffered_blt_generates_copy_and_both_references(self):
        source = (RENDER/'src/callbacks.c').read_text()
        callback = re.search(r'_Use_decl_annotations_ NTSTATUS AdmissionDdiPresent\(.*?^}',source,re.S|re.M).group(0)
        shim = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "render_objects.h"
#include "render_allocation.h"
#include "render_present.h"
#include "render_submission.h"
#include "render_submit_trace.h"
#include "apple_agx_dma_shadow.h"
#include "mpo_contract.h"
#define _Use_decl_annotations_
#define APPLE_AGX_GPUVA_G3_QUALIFICATION
#define C_ASSERT(x) _Static_assert(x,#x)
#define TRUE 1
#define FALSE 0
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory(p,q,n) memcpy(p,q,n)
#define FIELD_OFFSET(t,f) ((unsigned)offsetof(t,f))
#define STATUS_SUCCESS 0
#define NT_SUCCESS(s) ((s)>=0)
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INVALID_HANDLE (-2)
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE (-3)
#define STATUS_INVALID_ADDRESS (-4)
#define STATUS_INVALID_USER_BUFFER (-5)
#define STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER (-6)
#define STATUS_NOT_SUPPORTED (-7)
#define STATUS_GRAPHICS_CANNOTCOLORCONVERT (-8)
#define STATUS_DEVICE_BUSY (-9)
#define STATUS_INSUFFICIENT_RESOURCES (-10)
#define APPLE_AGX_PRESENT_MAX_RECTS 64u
#define D3DDDIFMT_A8R8G8B8 21
#define APPLE_AGX_SCANOUT_J313_SURFACE_SIZE 0xfa0000ULL
#define ADMISSION_OPEN_ALLOCATION_MAGIC 0x4f504152u
#define DXGK_PRESENT_SOURCE_INDEX 1
#define DXGK_PRESENT_DESTINATION_INDEX 2
#define CONTAINING_RECORD(p,t,f) ((t *)((char *)(p)-offsetof(t,f)))
typedef void *HANDLE;
typedef void *PVOID;
typedef void VOID;
typedef unsigned UINT;
typedef unsigned ULONG;
typedef int NTSTATUS;
typedef int BOOLEAN;
typedef unsigned long long ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef unsigned char *PUCHAR;
typedef struct {int32_t left,top,right,bottom;} RECT;
typedef struct {int64_t QuadPart;} PHYSICAL_ADDRESS;
typedef struct {HANDLE hDeviceSpecificAllocation; unsigned WriteOperation:1,SegmentId:5,Reserved:26;
 union {PHYSICAL_ADDRESS PhysicalAddress;uint64_t VirtualAddress;};} DXGK_ALLOCATIONLIST;
typedef struct {HANDLE hDeviceSpecificAllocation;uint64_t AllocationVirtualAddress;
 PHYSICAL_ADDRESS PhysicalAddress;uint16_t SegmentId,PhysicalAdapterIndex;} DXGK_PRESENTALLOCATIONINFO;
typedef struct {unsigned AllocationIndex,SlotId,DriverId,AllocationOffset,PatchOffset,SplitOffset;} D3DDDI_PATCHLOCATIONLIST;
typedef struct {ADMISSION_OBJECT_DEVICE Object;} ADMISSION_DEVICE;
typedef struct {ADMISSION_OBJECT_CONTEXT Object;struct {int Active;} SchedulerContext;
 void *GpuvaG3Process;int GpuvaG3Poisoned;} ADMISSION_RENDER_CONTEXT;
typedef struct {ADMISSION_OBJECT_ADAPTER ObjectAdapter;int Started;
 unsigned CommittedWidth,CommittedHeight,CommittedStride;
 int PresentSkipOff;ULONGLONG PresentCopyFaultVa;} ADMISSION_CONTEXT;
typedef struct {ADMISSION_ALLOCATION_OBJECT Object;ULONG ScanoutCapable,GdiType,SrgbEncoded;} ADMISSION_ALLOCATION_HANDLE;
typedef struct {unsigned Magic;ADMISSION_DEVICE *Device;unsigned RuntimeAllocation;
 ADMISSION_ALLOCATION_OBJECT *Allocation;int ReadOnly;unsigned NativeLayout;} ADMISSION_OPEN_ALLOCATION;
typedef struct {void *pDmaBuffer;unsigned DmaSize;void *pDmaBufferPrivateData;
 unsigned DmaBufferPrivateDataSize;
 union {DXGK_ALLOCATIONLIST *pAllocationList;DXGK_PRESENTALLOCATIONINFO *pAllocationInfo;};
 D3DDDI_PATCHLOCATIONLIST *pPatchLocationListOut;unsigned PatchLocationListOutSize;
 unsigned MultipassOffset,Color;RECT DstRect,SrcRect;unsigned SubRectCnt;
 const RECT *pDstSubRects;unsigned FlipInterval;union {unsigned Value;} Flags;
 unsigned DmaBufferSegmentId;PHYSICAL_ADDRESS DmaBufferPhysicalAddress;
 unsigned Reserved;uint64_t DmaBufferGpuVirtualAddress;
 unsigned NumSrcAllocations,NumDstAllocations,PrivateDriverDataSize;void *pPrivateDriverData;
} DXGKARG_PRESENT;
typedef struct {HANDLE hContext;union {unsigned Value;} Flags;unsigned EngineOrdinal;
 void *pDmaBuffer;unsigned DmaBufferSize;void *pDmaBufferPrivateData;unsigned DmaBufferPrivateDataSize;
 DXGK_ALLOCATIONLIST *pAllocationList;unsigned AllocationListSize;
 D3DDDI_PATCHLOCATIONLIST *pPatchLocationList;unsigned PatchLocationListSize;
 unsigned PatchLocationListSubmissionStart,PatchLocationListSubmissionLength;
 unsigned DmaBufferSubmissionStartOffset,DmaBufferSubmissionEndOffset;
 unsigned DmaBufferPrivateDataSubmissionStartOffset,DmaBufferPrivateDataSubmissionEndOffset;
 unsigned SubmissionFenceId;
} DXGKARG_PATCH;
typedef struct {HANDLE hContext;union {unsigned Value;struct {unsigned Paging:1,Present:1,Other:30;};} Flags;
 unsigned EngineOrdinal,NodeOrdinal,SubmissionFenceId;
 void *pDmaBufferPrivateData;unsigned DmaBufferPrivateDataSize,DmaBufferSize;
 unsigned DmaBufferSubmissionStartOffset,DmaBufferSubmissionEndOffset;
 unsigned DmaBufferPrivateDataSubmissionStartOffset,DmaBufferPrivateDataSubmissionEndOffset;
} DXGKARG_SUBMITCOMMAND;
typedef struct {HANDLE hContext;uint64_t DmaBufferVirtualAddress;unsigned DmaBufferSize;
 void *pDmaBufferPrivateData;unsigned DmaBufferPrivateDataSize,DmaBufferUmdPrivateDataSize;
 unsigned SubmissionFenceId,VidPnSourceId,FlipInterval;
 union {unsigned Value;struct {unsigned Paging:1,Present:1,Other:30;};} Flags;
 unsigned EngineOrdinal,NodeOrdinal;} DXGKARG_SUBMITCOMMANDVIRTUAL;
static unsigned traced_field,traced_value;
static void AdmissionSubmitTraceValueWindows(ADMISSION_CONTEXT *c,BOOLEAN enabled,
 unsigned field,unsigned value){(void)c;if(enabled){traced_field=field;traced_value=value;}}
/* G2 HW2b: the GPU present path; NOT_SUPPORTED keeps the CPU path. */
static unsigned gpu_present_calls,gpu_present_rects,gpu_present_version=2u;
static NTSTATUS gpu_present_status=STATUS_NOT_SUPPORTED;
static unsigned gpu_present_path=7u;
static NTSTATUS AdmissionGpuvaG3SubmitPresentCompute(ADMISSION_CONTEXT *a,
 ADMISSION_RENDER_CONTEXT *c,const DXGKARG_SUBMITCOMMANDVIRTUAL *s,
 const ADMISSION_PRESENT_BLT_COMMAND *command,const APPLE_AGX_GDI_RECT *rects,unsigned n,
 ULONG *path){(void)a;(void)c;(void)s;*path=gpu_present_status==0?0u:gpu_present_path;assert(command->Version==gpu_present_version &&
 rects!=NULL && n==command->RectCount);++gpu_present_calls;gpu_present_rects=n;
 return gpu_present_status;}
static unsigned queue_calls,queued_fence,queued_bytes;
static NTSTATUS queue_status=STATUS_SUCCESS;
static unsigned char queued_copy[4096];
static NTSTATUS AdmissionPagingSubmitPresent(ADMISSION_CONTEXT *c,const DXGKARG_SUBMITCOMMAND *a,
 const VOID *data,UINT bytes){assert(c->Started);assert(bytes<=4096);++queue_calls;
 queued_fence=a->SubmissionFenceId;queued_bytes=bytes;memcpy(queued_copy,data,bytes);return queue_status;}
/* The empty packet: a fence completed in order, no data, nothing copied. */
#define ADMISSION_CPU_PACKET_NOP 3u
static unsigned empty_calls,empty_fence;
static NTSTATUS empty_status=STATUS_SUCCESS;
static NTSTATUS AdmissionCpuQueueSubmit(ADMISSION_CONTEXT *c,const DXGKARG_SUBMITCOMMAND *a,
 ULONG kind,const VOID *data,UINT bytes){assert(c->Started && a->hContext!=NULL);
 assert(kind==ADMISSION_CPU_PACKET_NOP && data==NULL && bytes==0u && a->NodeOrdinal==0u);
 ++empty_calls;empty_fence=a->SubmissionFenceId;return empty_status;}
#define RTL_NUMBER_OF(x) (sizeof(x)/sizeof((x)[0]))
#define ADMISSION_PRESENT_STAGING_BLT_ARGUMENTS 16u
#define ADMISSION_PRESENT_STAGING_BLT_HANDLE 17u
#define ADMISSION_PRESENT_STAGING_BLT_SEGMENT 18u
#define ADMISSION_PRESENT_STAGING_BLT_BUFFER 19u
#define ADMISSION_PRESENT_STAGING_BLT_LAYOUT 20u
#define ADMISSION_PRESENT_STAGING_CPU_COPY 10u
#define ADMISSION_PRESENT_STAGING_LAST_WORDS 16u
typedef enum {AdmissionPresentStagingBltBuilt,AdmissionPresentStagingBltRefused,
 AdmissionPresentStagingGpuQueued,AdmissionPresentStagingGpuConverted,
 AdmissionPresentStagingSkipped,AdmissionPresentStagingCopyFailed,STAGING_EVENTS} STAGING_EVENT;
typedef int LONG;typedef int KSPIN_LOCK;typedef int KIRQL;
static void KeAcquireSpinLock(KSPIN_LOCK *l,KIRQL *i){assert(!*l);*l=1;*i=0;}
static void KeReleaseSpinLock(KSPIN_LOCK *l,KIRQL i){(void)i;assert(*l);*l=0;}
static LONG InterlockedCompareExchange(volatile LONG *p,LONG v,LONG c){LONG o=*p;if(o==c)*p=v;return o;}
static LONG InterlockedIncrement(volatile LONG *p){return ++*p;}
static LONG InterlockedDecrement(volatile LONG *p){return --*p;}
static unsigned skip_run,skip_longest;
static unsigned staging_events[STAGING_EVENTS],staging_reason;static NTSTATUS staging_status;
static void AdmissionNotePresentStaging(ADMISSION_CONTEXT *c,STAGING_EVENT e,ULONG reason,
 NTSTATUS s,const ULONG *d,ULONG n){assert(c!=NULL);++staging_events[e];
 if(e==AdmissionPresentStagingSkipped){assert(n>=12);skip_run=d[8];skip_longest=d[9];}
 staging_reason=reason;staging_status=s;}
typedef enum {AdmissionGdiPresentBuilt,AdmissionGdiPresentRefused,AdmissionGdiPresentQueued,
 AdmissionGdiPresentConverted,AdmissionGdiPresentSkipped,AdmissionGdiPresentFailed,GDI_EVENTS} GDI_EVENT;
static unsigned gdi_events[GDI_EVENTS],gdi_reason;
static void AdmissionNoteGdiSurface(ADMISSION_CONTEXT *c,GDI_EVENT e,ULONG type,ULONG reason,
 ULONGLONG bytes,NTSTATUS s,const ULONG *d,ULONG n){(void)d;(void)n;(void)s;
 assert(c!=NULL && type==ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE && !bytes);
 ++gdi_events[e];gdi_reason=reason;}
static void AdmissionQueueMpoPublish(ADMISSION_CONTEXT *c){(void)c;}
typedef unsigned D3DDDIFORMAT;
static int AdmissionScanoutMpoEffective(ADMISSION_CONTEXT *c){(void)c;return 0;}
static int AdmissionScanoutFormatSupported(ADMISSION_CONTEXT *c,D3DDDIFORMAT f){(void)c;return f==21;}
static int AdmissionScanoutSourceModeSupported(ADMISSION_CONTEXT *c,UINT w,UINT h,UINT s){
 (void)c;return w==2560 && h==1600 && s==10240;}
static size_t RtlCompareMemory(const void *a,const void *b,size_t n){return memcmp(a,b,n)==0?n:0;}
static void AdmissionRecordPresent(ADMISSION_DEVICE *d,const DXGKARG_PRESENT *p,unsigned b,NTSTATUS s){(void)d;(void)p;(void)b;(void)s;}
/* G2 HW3: the DDI receipt sees only virtual, non-system/GDI contexts. */
static unsigned ddi_receipt_calls;static NTSTATUS ddi_receipt_status;
static void AdmissionRecordG2PresentDdi(ADMISSION_CONTEXT *a,ADMISSION_DEVICE *d,HANDLE c,
 const DXGKARG_PRESENT *p,NTSTATUS s){assert(a!=NULL && d!=NULL && c!=NULL && p!=NULL);
 ++ddi_receipt_calls;ddi_receipt_status=s;}
static void AdmissionDwmRecordPresent(ADMISSION_CONTEXT *a,HANDLE c,
 const DXGKARG_PRESENT *p,NTSTATUS s){(void)a;(void)c;(void)p;(void)s;}
static unsigned open_receipt_calls;
static ADMISSION_PRESENT_OPEN_ENDPOINT recorded_source,recorded_destination;
static void AdmissionRecordPresentOpenFailure(ADMISSION_DEVICE *device,HANDLE context,
 const DXGKARG_PRESENT *present,const ADMISSION_PRESENT_OPEN_ENDPOINT *source,
 const ADMISSION_PRESENT_OPEN_ENDPOINT *destination){
 assert(device!=NULL && context!=NULL && present->Flags.Value==1u);
 ++open_receipt_calls;recorded_source=*source;recorded_destination=*destination;
}
static void AdmissionFlushPresentTransfer(ADMISSION_CONTEXT *c){(void)c;}
static void AdmissionFlushGdiReceipt(ADMISSION_CONTEXT *c){(void)c;}
'''
        cases = r'''
int main(void){
 assert(sizeof(ADMISSION_PRESENT_OPEN_ENDPOINT)==64);
 assert(sizeof(DXGK_ALLOCATIONLIST)==24 && sizeof(DXGK_PRESENTALLOCATIONINFO)==32);
 assert(offsetof(DXGK_PRESENTALLOCATIONINFO,AllocationVirtualAddress)==8);
 ADMISSION_CONTEXT adapter={{ADMISSION_OBJECT_ADAPTER_MAGIC,1,1},1,2560,1600,10240};
 ADMISSION_DEVICE device={{ADMISSION_OBJECT_DEVICE_MAGIC,2,&adapter.ObjectAdapter,0,1,2}};
 ADMISSION_RENDER_CONTEXT context={{ADMISSION_OBJECT_CONTEXT_MAGIC,2,&device.Object,0,0,1,0},{1},NULL,0};
 ADMISSION_ALLOCATION_HANDLE src_handle={.ScanoutCapable=1},dst_handle={0};
#define src src_handle.Object
#define dst dst_handle.Object
 assert(AdmissionAllocationDescribe(2560,1600,4,1,21,1,&src.Description));
 assert(AdmissionAllocationDescribe(2560,1600,4,1,21,0,&dst.Description));
 src.Magic=dst.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;
 ADMISSION_OPEN_ALLOCATION os={ADMISSION_OPEN_ALLOCATION_MAGIC,&device,1,&src,1,0};
 ADMISSION_OPEN_ALLOCATION od={ADMISSION_OPEN_ALLOCATION_MAGIC,&device,2,&dst,0,0};
 DXGK_ALLOCATIONLIST a[3]={0};a[1].hDeviceSpecificAllocation=&os;a[1].SegmentId=2;
 a[1].PhysicalAddress.QuadPart=0x1501000000LL;a[2].hDeviceSpecificAllocation=&od;
 a[2].SegmentId=2;a[2].WriteOperation=1;a[2].PhysicalAddress.QuadPart=0x1500000000LL;
 unsigned char dma[4096]={0},private_data[8192]={0};D3DDDI_PATCHLOCATIONLIST patches[256]={0};
 RECT rects[2]={{10,20,76,88},{100,120,140,160}};DXGKARG_PRESENT p={0};
 p.pDmaBuffer=dma;p.DmaSize=4096;p.pDmaBufferPrivateData=private_data;p.DmaBufferPrivateDataSize=8192;
 p.pAllocationList=a;p.pPatchLocationListOut=patches;p.PatchLocationListOutSize=256;
 p.SrcRect=p.DstRect=(RECT){10,20,140,160};p.SubRectCnt=2;p.pDstSubRects=rects;
 /* EXP3310: Windows presents a half-float window with Blt | LinearToSrgb. The
  * driver took only Blt, so nothing was ever shown. The pixels are encoded
  * before the present: the job is that of a plain blt. Every other flag beside
  * Blt asks for something the copy does not do. */
 unsigned char srgb_dma[4096];
 {DXGKARG_PRESENT q=p;unsigned bit;q.Flags.Value=0x41;
  /* linear 8-bit pixels (D3DPRESENT_LINEAR_CONTENT) would be shown too dark */
  assert(AdmissionDdiPresent(&context,&q)==STATUS_GRAPHICS_CANNOTCOLORCONVERT);
  src_handle.SrgbEncoded=1;
  /* another size of the destination: refused as for a plain blt */
  {unsigned f;for(f=1;f<=0x41;f+=0x40){q=p;q.Flags.Value=f;++q.DstRect.right;
   assert(AdmissionDdiPresent(&context,&q)==STATUS_INVALID_PARAMETER);}}
  q=p;q.Flags.Value=0x41;
  assert(AdmissionDdiPresent(&context,&q)==STATUS_SUCCESS && q.MultipassOffset==2);
  memcpy(srgb_dma,dma,sizeof(dma));memset(dma,0,sizeof(dma));
  memset(private_data,0,sizeof(private_data));memset(patches,0,sizeof(patches));
  for(bit=1;bit<32;++bit){if(bit==6)continue;
   q=p;q.Flags.Value=1u|1u<<bit;assert(AdmissionDdiPresent(&context,&q)==STATUS_INVALID_PARAMETER);
   q=p;q.Flags.Value=0x41u|1u<<bit;assert(AdmissionDdiPresent(&context,&q)==STATUS_INVALID_PARAMETER);}
  q=p;q.Flags.Value=0x40;assert(AdmissionDdiPresent(&context,&q)==STATUS_INVALID_PARAMETER);
  src_handle.SrgbEncoded=0;}
 p.Flags.Value=1;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_SUCCESS);
 assert(!memcmp(srgb_dma,dma,sizeof(dma)));
 assert(ddi_receipt_calls==0); /* a physical context is not a GL/D3D blt */
 assert((unsigned char *)p.pDmaBuffer>dma && (unsigned char *)p.pDmaBuffer<=dma+4096);
 assert(p.pPatchLocationListOut==patches+2);
 assert(patches[0].AllocationIndex==1 && patches[1].AllocationIndex==2);
 assert(patches[0].PatchOffset==144 && patches[1].PatchOffset==152);
 assert(p.MultipassOffset==2);
 APPLE_AGX_DMA_SHADOW shadow;APPLE_AGX_DMA_SHADOW_VIEW view;ADMISSION_PRESENT_BLT_COMMAND command;
 assert(AppleAgxDmaShadowOpen(&shadow,private_data,8192));
 assert(AppleAgxDmaShadowFind(private_data,shadow.BytesUsed,0,200,&view));
 assert(AdmissionPresentBltValidate(view.Bytes,200,1,&command));
 assert(command.RectCount==2);
 assert(command.SourceRect.Left==10 && command.SourceRect.Top==20 &&
        command.SourceRect.Right==140 && command.SourceRect.Bottom==160);
 assert(command.DestinationRect.Left==10 && command.DestinationRect.Top==20 &&
        command.DestinationRect.Right==140 && command.DestinationRect.Bottom==160);
 assert(command.SourceLocation==0x0200001501000000ULL && command.DestinationLocation==0x0200001500000000ULL);
 DXGKARG_SUBMITCOMMAND submit={0};submit.hContext=&context;submit.Flags.Value=2;submit.SubmissionFenceId=37;
 submit.pDmaBufferPrivateData=private_data;submit.DmaBufferPrivateDataSize=8192;submit.DmaBufferSize=4096;
 submit.DmaBufferSubmissionEndOffset=200;submit.DmaBufferPrivateDataSubmissionEndOffset=shadow.BytesUsed;
 assert(AdmissionPresentSubmit(&adapter,&submit)==0); /* no Patch call */
 assert(queue_calls==1 && queued_fence==37 && queued_bytes==200);
 submit.SubmissionFenceId=38;submit.DmaBufferPrivateDataSubmissionEndOffset=0;
 assert(AdmissionPresentSubmit(&adapter,&submit)==0); /* nonpaging zero private subrange */
 assert(queue_calls==2 && queued_fence==38 && queued_bytes==200);
 submit.DmaBufferPrivateDataSubmissionEndOffset=shadow.BytesUsed-1;
 traced_field=traced_value=0;
 assert(AdmissionPresentSubmitTraced(&adapter,&submit,TRUE)==STATUS_INVALID_PARAMETER);
 assert(traced_field==AdmissionSubmitTracePresentGuard);
 assert(traced_value==AdmissionPresentSubmitPrivateEndLow);
 assert(queue_calls==2);
 submit.DmaBufferPrivateDataSubmissionEndOffset=shadow.BytesUsed;
 DXGKARG_PATCH patch={0};patch.hContext=&context;patch.Flags.Value=2;
 patch.pDmaBuffer=dma;patch.DmaBufferSize=4096;patch.pDmaBufferPrivateData=private_data;
 patch.DmaBufferPrivateDataSize=8192;patch.pAllocationList=a;patch.AllocationListSize=3;
 patch.pPatchLocationList=patches;patch.PatchLocationListSize=2;patch.PatchLocationListSubmissionLength=2;
 patch.DmaBufferSubmissionEndOffset=200;patch.DmaBufferPrivateDataSubmissionEndOffset=shadow.BytesUsed;
 patch.SubmissionFenceId=39;a[1].PhysicalAddress.QuadPart=0x1501800000LL;
 assert(AdmissionPresentPatch(&adapter,&patch)==0);
 assert(AdmissionPresentPatch(&adapter,&patch)==0); /* idempotent relocation */
 assert(AdmissionPresentBltValidate(view.Bytes,200,1,&command));
 assert(command.SourceLocation==0x0200001501800000ULL);
 assert(AdmissionPresentBltValidate(queued_copy,queued_bytes,1,&command));
 assert(command.SourceLocation==0x0200001501000000ULL); /* prior queued snapshot immutable */
 submit.SubmissionFenceId=39;assert(AdmissionPresentSubmit(&adapter,&submit)==0);
 assert(queue_calls==3 && queued_fence==39);
 assert(AppleAgxDmaShadowPatchU64(private_data,shadow.BytesUsed,144,0));
 assert(AdmissionPresentSubmit(&adapter,&submit)==STATUS_INVALID_PARAMETER);
 assert(queue_calls==3); /* cannot submit unresolved source */
 traced_field=traced_value=0;
 assert(AdmissionPresentSubmitTraced(&adapter,&submit,TRUE)==STATUS_INVALID_PARAMETER);
 assert(traced_field==AdmissionSubmitTracePresentGuard);
 assert(traced_value==AdmissionPresentSubmitResidency);
 assert(AppleAgxDmaShadowPatchU64(private_data,shadow.BytesUsed,144,0x0200001501800000ULL));
 submit.DmaBufferSubmissionStartOffset=1;traced_field=traced_value=0;
 assert(AdmissionPresentSubmitTraced(&adapter,&submit,TRUE)==STATUS_INVALID_PARAMETER);
 assert(traced_field==AdmissionSubmitTracePresentGuard);
 assert(traced_value==AdmissionPresentSubmitDmaStart);
 context.Object.Flags=ADMISSION_CONTEXT_VIRTUAL_ADDRESSING;
 context.GpuvaG3Process=&context;
 DXGK_PRESENTALLOCATIONINFO virtual_allocations[3]={0};
 virtual_allocations[1].hDeviceSpecificAllocation=&os;
 virtual_allocations[1].AllocationVirtualAddress=0x100000ULL;
 virtual_allocations[2].hDeviceSpecificAllocation=&od;
 virtual_allocations[2].AllocationVirtualAddress=0x200000ULL;
 p.pAllocationInfo=virtual_allocations;
 memset(dma,0,sizeof(dma));memset(private_data,0,sizeof(private_data));
 p.pDmaBuffer=dma;p.DmaSize=4096;p.pDmaBufferPrivateData=private_data;
 p.DmaBufferPrivateDataSize=8192;p.pPatchLocationListOut=NULL;
 p.PatchLocationListOutSize=0;p.MultipassOffset=0;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_SUCCESS);
 assert(ddi_receipt_calls==1 && ddi_receipt_status==STATUS_SUCCESS);
 assert(AppleAgxDmaShadowOpen(&shadow,private_data,8192));
 assert(AppleAgxDmaShadowFind(private_data,shadow.BytesUsed,0,200,&view));
 assert(AdmissionPresentBltValidate(view.Bytes,view.DmaBytes,1,&command));
 assert(command.Version==ADMISSION_PRESENT_BLT_GPUVA_VERSION);
 assert(command.SourceLocation==0x100000ULL && command.DestinationLocation==0x200000ULL);
 patch.DmaBufferSubmissionEndOffset=view.DmaBytes;
 assert(AdmissionPresentPatch(&adapter,&patch)==STATUS_INVALID_PARAMETER);
 DXGKARG_SUBMITCOMMANDVIRTUAL virtual_submit={0};
 virtual_submit.hContext=&context;virtual_submit.DmaBufferVirtualAddress=0x60000ULL;
 virtual_submit.DmaBufferSize=4096;virtual_submit.pDmaBufferPrivateData=private_data;
 virtual_submit.DmaBufferPrivateDataSize=8192;virtual_submit.SubmissionFenceId=40;
 virtual_submit.Flags.Value=2;
 assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
 assert(queue_calls==4 && queued_fence==40 && queued_bytes==200);
 /* G2 HW2b: a present the GPU path takes never reaches the CPU queue. */
 assert(gpu_present_calls==1 && gpu_present_rects==command.RectCount);
 gpu_present_status=STATUS_SUCCESS;
 assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
 assert(gpu_present_calls==2 && queue_calls==4);
 gpu_present_status=STATUS_INVALID_PARAMETER;
 assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_INVALID_PARAMETER);
 assert(gpu_present_calls==3 && queue_calls==4);
 gpu_present_status=STATUS_NOT_SUPPORTED;
 p.pDmaBuffer=dma;p.DmaSize=4096;p.pDmaBufferPrivateData=private_data;
 p.DmaBufferPrivateDataSize=8192;p.MultipassOffset=0;
 virtual_allocations[1].SegmentId=1;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_PARAMETER);
 assert(ddi_receipt_calls==2 && ddi_receipt_status==STATUS_INVALID_PARAMETER);
 context.Object.Flags=ADMISSION_CONTEXT_VIRTUAL_ADDRESSING|ADMISSION_CONTEXT_GDI;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_PARAMETER);
 assert(ddi_receipt_calls==2); /* CDD's GDI context is not recorded */
 context.Object.Flags=ADMISSION_CONTEXT_VIRTUAL_ADDRESSING;
 virtual_allocations[1].SegmentId=0;
 virtual_allocations[2].PhysicalAdapterIndex=1;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_PARAMETER);
 virtual_allocations[2].PhysicalAdapterIndex=0;
 virtual_allocations[1].hDeviceSpecificAllocation=NULL;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(open_receipt_calls==1);
 assert(recorded_source.Index==1 && recorded_source.Reason==ADMISSION_PRESENT_OPEN_NULL_HANDLE);
 assert(recorded_source.Handle==0 && recorded_source.GpuVirtualAddress==0x100000ULL);
 assert(recorded_destination.Index==2 && recorded_destination.Reason==ADMISSION_PRESENT_OPEN_OK);
 assert(recorded_destination.Handle==(unsigned long long)(uintptr_t)&od);
 virtual_allocations[1].hDeviceSpecificAllocation=&os;od.ReadOnly=1;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(open_receipt_calls==2);
 assert(recorded_source.Reason==ADMISSION_PRESENT_OPEN_OK);
 assert(recorded_destination.Reason==ADMISSION_PRESENT_OPEN_READ_ONLY);
 od.ReadOnly=0;
 os.Magic=0;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(recorded_source.Reason==ADMISSION_PRESENT_OPEN_BAD_MAGIC);
 os.Magic=ADMISSION_OPEN_ALLOCATION_MAGIC;
 ADMISSION_DEVICE foreign_device={{ADMISSION_OBJECT_DEVICE_MAGIC,2,&adapter.ObjectAdapter,0,1,2}};
 os.Device=&foreign_device;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(recorded_source.Reason==ADMISSION_PRESENT_OPEN_FOREIGN_DEVICE);
 os.Device=&device;
 os.Allocation=NULL;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(recorded_source.Reason==ADMISSION_PRESENT_OPEN_NULL_ALLOCATION);
 os.Allocation=&src;
 src.Magic=0;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(recorded_source.Reason==ADMISSION_PRESENT_OPEN_BAD_ALLOCATION_MAGIC);
 src.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;
 src.Description.Magic=0;
 assert(AdmissionDdiPresent(&context,&p)==STATUS_INVALID_HANDLE);
 assert(recorded_source.Reason==ADMISSION_PRESENT_OPEN_BAD_DESCRIPTION);
 assert(recorded_destination.Reason==ADMISSION_PRESENT_OPEN_OK);
 /* A redirected present's staging surface. Everything that is not a GPU job
  * completes its fence and copies nothing: a refused submission or a faulted
  * copy would put the application's device in error. */
 {
  ADMISSION_ALLOCATION_HANDLE staging_handle={0};
#define staging staging_handle.Object
  ADMISSION_OPEN_ALLOCATION ot={ADMISSION_OPEN_ALLOCATION_MAGIC,&device,3,&staging,0,0};
  static const unsigned formats[]={21,22,32,33,23,28,36,113};
  unsigned i,j;
  staging.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;
  assert(AdmissionAllocationDescribe(2560,1600,4,ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING,
                                     22,1,&staging.Description));
  virtual_allocations[2].hDeviceSpecificAllocation=&ot;
  for(i=0;i<8;++i) for(j=0;j<2;++j){ /* staging, then a window surface */
   const BOOLEAN convert=i==1||i==2||i==3;
   unsigned queued=queue_calls;NTSTATUS built;
   assert(AdmissionAllocationDescribe(2560,1600,4,1,formats[i],0,&src.Description));
   virtual_allocations[2].hDeviceSpecificAllocation=j?&od:&ot;
#define BUILD() (memset(dma,0,sizeof(dma)),memset(private_data,0,sizeof(private_data)),\
    p.pDmaBuffer=dma,p.DmaSize=4096,p.pDmaBufferPrivateData=private_data,\
    p.DmaBufferPrivateDataSize=8192,p.MultipassOffset=0,AdmissionDdiPresent(&context,&p))
   memset(staging_events,0,sizeof(staging_events));
   built=BUILD();
   if(i>=4){
    assert(built==STATUS_GRAPHICS_CANNOTCOLORCONVERT);
    assert(staging_events[AdmissionPresentStagingBltRefused]==1);
    assert(staging_reason==ADMISSION_PRESENT_BLT_BAD_FORMAT_PAIR && staging_status==built);
    continue;
   }
   assert(built==STATUS_SUCCESS);
   virtual_submit.SubmissionFenceId=100+i;
   /* no GPU job: unreachable (7), context busy (5), queue full (8) */
   for(gpu_present_path=5;gpu_present_path<9;++gpu_present_path){
    unsigned empty=empty_calls,skipped=staging_events[AdmissionPresentStagingSkipped];
    gpu_present_status=STATUS_NOT_SUPPORTED;
    assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
    if(j&&!convert){assert(queue_calls==++queued && empty_calls==empty);continue;}
    assert(queue_calls==queued && empty_calls==empty+1 && empty_fence==100+i);
    assert(staging_events[AdmissionPresentStagingSkipped]==skipped+1);
    assert(staging_reason==gpu_present_path);
   }
   gpu_present_status=STATUS_SUCCESS;
   assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
   assert(queue_calls==queued);
   if(!j){
    assert(staging_events[AdmissionPresentStagingGpuQueued]==1);
    assert(staging_events[AdmissionPresentStagingGpuConverted]==(i>=2));
   }
   assert(!staging_events[AdmissionPresentStagingCopyFailed]);
  }
  /* Equal pixels to a window surface keep the CPU copy, but its queue refuses
   * a context with work in flight (EXP3276 follow-up): one picture is lost,
   * not the device. The packet the queue refused is not stored. */
  virtual_allocations[2].hDeviceSpecificAllocation=&od;
  assert(AdmissionAllocationDescribe(2560,1600,4,1,21,0,&src.Description));
  assert(BUILD()==STATUS_SUCCESS);
  {
   unsigned empty=empty_calls,skipped=staging_events[AdmissionPresentStagingSkipped];
   gpu_present_status=STATUS_NOT_SUPPORTED;gpu_present_path=8u;queue_status=STATUS_DEVICE_BUSY;
   virtual_submit.SubmissionFenceId=120;
   assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
   assert(empty_calls==empty+1 && empty_fence==120 && staging_reason==8);
   assert(staging_events[AdmissionPresentStagingSkipped]==skipped+1);
   /* A frozen window is a run: it grows with each skipped picture, and one
    * picture that is copied ends it. */
   { unsigned run=skip_run,longest;
    assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
    assert(skip_run==run+1 && skip_longest>=skip_run);longest=skip_longest;
    gpu_present_status=STATUS_SUCCESS;
    assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
    gpu_present_status=STATUS_NOT_SUPPORTED;
    assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
    assert(skip_run==1 && skip_longest==longest);
   }
   /* a refusal that is not about time stays one; so does a stopped queue */
   queue_status=STATUS_INVALID_PARAMETER;
   assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_INVALID_PARAMETER);
   queue_status=STATUS_DEVICE_BUSY;empty_status=STATUS_DEVICE_BUSY;
   assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_DEVICE_BUSY);
   assert(staging_events[AdmissionPresentStagingCopyFailed]==1);
   empty_status=STATUS_SUCCESS;adapter.PresentSkipOff=1;empty=empty_calls;
   assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_DEVICE_BUSY);
   assert(empty_calls==empty);adapter.PresentSkipOff=0;queue_status=STATUS_SUCCESS;
   staging_events[AdmissionPresentStagingCopyFailed]=0;
  }
  /* The copy itself: a page unmapped and nothing written is a lost picture.
   * A half-written one, a failure without a page, the switch: still errors. */
  {
   APPLE_AGX_DMA_SHADOW s;APPLE_AGX_DMA_SHADOW_VIEW v;
   unsigned skipped=staging_events[AdmissionPresentStagingSkipped];
   assert(AppleAgxDmaShadowOpen(&s,private_data,8192));
   assert(AppleAgxDmaShadowFind(private_data,s.BytesUsed,0,200,&v));
#define OUTCOME(copied,status) AdmissionPresentCopyOutcome(&adapter,v.Bytes,v.DmaBytes,copied,status)
   assert(OUTCOME(64,STATUS_SUCCESS)==STATUS_SUCCESS);
   assert(OUTCOME(0,STATUS_INVALID_ADDRESS)==STATUS_INVALID_ADDRESS);
   assert(staging_events[AdmissionPresentStagingSkipped]==skipped);
   assert(OUTCOME(0,STATUS_INSUFFICIENT_RESOURCES)==STATUS_SUCCESS);
   adapter.PresentCopyFaultVa=0x201000ULL;
   assert(OUTCOME(0,STATUS_INVALID_ADDRESS)==STATUS_SUCCESS);
   assert(staging_reason==ADMISSION_PRESENT_STAGING_CPU_COPY && staging_status==STATUS_INVALID_ADDRESS);
   assert(staging_events[AdmissionPresentStagingSkipped]==skipped+2);
   assert(OUTCOME(64,STATUS_INVALID_ADDRESS)==STATUS_INVALID_ADDRESS);
   adapter.PresentSkipOff=1;assert(OUTCOME(0,STATUS_INVALID_ADDRESS)==STATUS_INVALID_ADDRESS);
   adapter.PresentSkipOff=0;adapter.PresentCopyFaultVa=0;
  }
  /* a stopped queue is a refusal, and is named */
  virtual_allocations[2].hDeviceSpecificAllocation=&ot;
  assert(AdmissionAllocationDescribe(2560,1600,4,1,21,0,&src.Description));
  assert(BUILD()==STATUS_SUCCESS);
  gpu_present_status=STATUS_NOT_SUPPORTED;gpu_present_path=7u;empty_status=STATUS_DEVICE_BUSY;
  assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_DEVICE_BUSY);
  assert(staging_events[AdmissionPresentStagingCopyFailed]==1 && staging_reason==7);
  empty_status=STATUS_SUCCESS;
  /* a layout the Mesa layer owns is no picture, at either end */
  os.NativeLayout=1;assert(BUILD()==STATUS_INVALID_PARAMETER);
  assert(staging_reason==ADMISSION_PRESENT_STAGING_BLT_LAYOUT);os.NativeLayout=0;
  ot.NativeLayout=1;assert(BUILD()==STATUS_INVALID_PARAMETER);ot.NativeLayout=0;
  assert(BUILD()==STATUS_SUCCESS);
  /* a context without GPU addresses copies on the CPU, which converts nothing */
  context.Object.Flags=0;
  p.pAllocationList=a;a[2].hDeviceSpecificAllocation=&od;
  p.pPatchLocationListOut=patches;p.PatchLocationListOutSize=256;
  assert(AdmissionAllocationDescribe(2560,1600,4,1,32,0,&src.Description));
  assert(BUILD()==STATUS_GRAPHICS_CANNOTCOLORCONVERT);
  assert(AdmissionAllocationDescribe(2560,1600,4,1,21,0,&src.Description));
  assert(BUILD()==STATUS_SUCCESS);
  context.Object.Flags=ADMISSION_CONTEXT_VIRTUAL_ADDRESSING;
 }
 /* Wom1GdiAccel: the redirected present goes straight into the window's GDI
  * texture. Only the GPU runs it; without a job its fence still completes. */
 {
  static const unsigned source_formats[]={21,22,32,33};
  static const unsigned window_formats[]={21,22,32,33};
  const RECT whole={0,0,2560,1600},window={-8,-31,1272,769},clip[2]={{0,0,600,769},{600,40,1264,700}};
  unsigned i,j,queued=queue_calls;
  for(i=0;i<GDI_EVENTS;++i) assert(gdi_events[i]==0); /* nothing above is one */
  p.pAllocationInfo=virtual_allocations;p.pPatchLocationListOut=NULL;p.PatchLocationListOutSize=0;
  virtual_allocations[1].hDeviceSpecificAllocation=&os;
  virtual_allocations[2].hDeviceSpecificAllocation=&od;
  memset(staging_events,0,sizeof(staging_events));
  for(i=0;i<4;++i) for(j=0;j<4;++j){
   const BOOLEAN swap=(i>=2)!=(j>=2),opaque=(i&1)&&!(j&1);
   assert(AdmissionAllocationDescribe(2560,1600,4,1,source_formats[i],0,&src.Description));
   assert(AdmissionAllocationDescribe(1264,769,4,1,window_formats[j],0,&dst.Description));
   p.SrcRect=whole;p.DstRect=window;p.SubRectCnt=2;p.pDstSubRects=clip;
   /* a texture that is no GDI surface: refused as before */
   dst_handle.GdiType=0;
   assert(BUILD()==(j>=2?STATUS_GRAPHICS_CANNOTCOLORCONVERT:STATUS_INVALID_PARAMETER));
   assert(!gdi_events[AdmissionGdiPresentBuilt] && !gdi_events[AdmissionGdiPresentRefused]);
   dst_handle.GdiType=ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE;
   assert(BUILD()==STATUS_SUCCESS && gdi_events[AdmissionGdiPresentBuilt]==1);
   assert(AppleAgxDmaShadowOpen(&shadow,private_data,8192));
   assert(AppleAgxDmaShadowFind(private_data,shadow.BytesUsed,0,200,&view));
   assert(AdmissionPresentBltValidate(view.Bytes,view.DmaBytes,1,&command));
   assert(command.Version==ADMISSION_PRESENT_BLT_GPUONLY_VERSION && command.RectCount==2);
   assert((int)command.DestinationRect.Left==-8 && (int)command.DestinationRect.Top==-31);
   assert(AdmissionPresentPair(&command)==(ADMISSION_PRESENT_PAIR_COPY|
    (swap?ADMISSION_PRESENT_PAIR_SWAP:0)|(opaque?ADMISSION_PRESENT_PAIR_OPAQUE:0)));
   gpu_present_version=3u;gpu_present_status=STATUS_SUCCESS;
   assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
   assert(gdi_events[AdmissionGdiPresentQueued]==1);
   assert(gdi_events[AdmissionGdiPresentConverted]==(unsigned)(swap||opaque));
   gpu_present_status=STATUS_NOT_SUPPORTED;gpu_present_path=7u;
   {const unsigned empty=empty_calls;
    assert(AdmissionPresentSubmitVirtual(&adapter,&context,&virtual_submit)==STATUS_SUCCESS);
    assert(empty_calls==empty+1 && gdi_events[AdmissionGdiPresentSkipped]==1 && gdi_reason==7);}
   gpu_present_version=2u;
   memset(gdi_events,0,sizeof(gdi_events));
  }
  assert(queue_calls==queued); /* the CPU never touches the texture */
  for(i=0;i<STAGING_EVENTS;++i)
   assert(i==AdmissionPresentStagingBltRefused || staging_events[i]==0);
  /* a clip rectangle outside the texture is refused, and named */
  {const RECT outside={0,0,1265,769};p.SubRectCnt=1;p.pDstSubRects=&outside;
   assert(BUILD()==STATUS_INVALID_PARAMETER);
   assert(gdi_events[AdmissionGdiPresentRefused]==1 && gdi_reason==ADMISSION_PRESENT_BLT_BAD_SUBRECT);}
  dst_handle.GdiType=0;
 }
 /* EXP955: dxgkrnl issues the legacy DWM MMIO flip (no DMA buffer) with
  * Flip|FlipWithNoWait (0xC); FlipOnVSyncMmIo flips never stall the pipeline,
  * so both forms describe the same SetVidPnSourceAddress flip. */
 assert(AdmissionAllocationDescribe(2560,1600,4,1,21,0,&src.Description));
 DXGK_PRESENTALLOCATIONINFO flip_info[3]={0};
 flip_info[1].hDeviceSpecificAllocation=&os;
 DXGKARG_PRESENT flip={0};
 flip.pAllocationInfo=flip_info;flip.NumSrcAllocations=1;
 flip.Flags.Value=0x4;
 NTSTATUS plain_flip=AdmissionDdiPresent(&context,&flip);
 assert(plain_flip==STATUS_SUCCESS);
 flip.Flags.Value=0xC;
 assert(AdmissionDdiPresent(&context,&flip)==STATUS_SUCCESS);
 /* EXP956: dxgkrnl issues the FlipOnVSyncMmIo present with no allocation
  * list (NumSrcAllocations 0); SetVidPnSourceAddress performs the flip. */
 DXGKARG_PRESENT mmio={0};mmio.Flags.Value=0xC;
 assert(AdmissionDdiPresent(&context,&mmio)==STATUS_SUCCESS);
 mmio.Flags.Value=0x4;
 assert(AdmissionDdiPresent(&context,&mmio)==STATUS_SUCCESS);
 flip.Flags.Value=0x8; /* FlipWithNoWait alone is not a flip */
 assert(AdmissionDdiPresent(&context,&flip)==STATUS_INVALID_PARAMETER);
 flip.Flags.Value=0x14; /* other modifiers stay unsupported */
 assert(AdmissionDdiPresent(&context,&flip)==STATUS_INVALID_PARAMETER);
 return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            frontend=(RENDER/'src/present_windows.c').read_text()
            frontend=frontend.replace('#include "render_admission.h"','')
            program=Path(tmp)/'present.c'; program.write_text(shim+frontend+callback+cases)
            binary=Path(tmp)/'present'
            subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',
                            '-Wno-missing-field-initializers',
                            '-fsanitize=address,undefined','-I',str(RENDER/'include'),'-I',str(SHARED/'include'),str(program),
                            str(RENDER/'src/render_allocation.c'),str(RENDER/'src/render_present.c'),
                            str(RENDER/'src/render_submission.c'),str(RENDER/'src/mpo_contract.c'),
                            str(SHARED/'src/apple_agx_dma_shadow.c'),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True)
