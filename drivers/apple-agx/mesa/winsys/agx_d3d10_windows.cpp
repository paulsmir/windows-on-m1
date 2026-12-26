#include <windows.h>
#include <wingdi.h>
#include <string.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#pragma warning(pop)
extern "C" {
#include "umd_internal.h"
#include "umd_asahi_owner.h"
#include "umd_asahi_batch_adapter.h"
}
#include "agx_win32_asahi_scene.h"
#include "agx_d3d10_windows.h"
#define AGX_DXGI_MPO_DDI_TYPES
#include "../d3d11/agx_dxgi_mpo.h"
static_assert(AGX_DXGI_MPO_FEATURE_TWO_PLANES==AGX_WIN32_DEVICE_FEATURE_MPO_TWO_PLANES,
              "agx_dxgi_mpo.h names the shared device feature bit");
static_assert(AGX_DXGI_MPO_FEATURE_STRETCH==AGX_WIN32_DEVICE_FEATURE_MPO_STRETCH,
              "agx_dxgi_mpo.h names the shared stretch feature bit");
#include "pipe/p_screen.h"
#include "pipe/p_context.h"
#include "pipe/p_state.h"

#define ADMISSION_UMD_WATCH_WINDOWS
#include "umd_va_watch.h"
extern "C" void (*AgxWin32BoIdentityHook)(unsigned, unsigned,
    unsigned long long, unsigned long long, unsigned, const char *);
static void AgxD3d10BoIdentity(unsigned event, unsigned token,
    unsigned long long va, unsigned long long bytes, unsigned flags, const char *label) {
  if(!AdmissionUmdWatchVa()) return;
  UINT v[16]={event,token,0u,(UINT)va,(UINT)(va>>32),(UINT)bytes,(UINT)(bytes>>32),flags};
  /* Fixed 32-byte label, zero-filled, no borrowed pointer in the log. */
  if(label) for(unsigned i=0;i<32u && label[i];++i)
    reinterpret_cast<char *>(&v[8])[i]=label[i];
  AdmissionUmdDiagnostic("measure-watch-bo",S_OK,v,ARRAYSIZE(v));
}

thread_local AgxD3d10RefusalScope *AgxD3d10RefusalScope::Current=nullptr;
BOOL AgxD3d10WindowsDiagnosticRefusal(HRESULT status) {
  AgxD3d10RefusalScope *scope=AgxD3d10RefusalScope::Current;
  if(!scope || !scope->Name || SUCCEEDED(status)) return FALSE;
  if(!scope->Emitted) {
    scope->Emitted=true;
    AdmissionUmdDiagnostic(scope->Name,status,scope->Values,scope->Count);
  }
  return TRUE;
}

VOID AgxD3d10WindowsDiagnostic(PCSTR Stage,HRESULT Status,
                               const UINT *Values,UINT Count) {
  AdmissionUmdDiagnostic(Stage,Status,Values,Count);
}

VOID AgxD3d10WindowsPresentMeasure(UINT Kind,HRESULT Status,
                                   const UINT *Values,UINT Count) {
  AdmissionUmdPresentMeasure(Kind,Status,Values,Count);
}

extern "C" void (*AgxWin32BackendFailHook)(unsigned site);
extern "C" void (*AgxWin32BatchRefusalHook)(unsigned kind, unsigned site,
                                            unsigned detail0, unsigned detail1);
extern "C" void (*AgxWin32FirstFaultHook)(unsigned site,uintptr_t context,
                                          unsigned flags,unsigned draws);
extern "C" void (*AgxWin32PerfHook)(const char *message);
extern "C" void (*AgxWin32VdmTraceHook)(uint64_t va,const uint32_t *words,
                                        unsigned count,unsigned draws);
extern "C" void (*AgxWin32RenderTraceHook)(const uint32_t *values,unsigned count);
extern "C" void (*AgxWin32ScratchTraceHook)(const uint32_t *values,unsigned count);
static void AgxD3d10ScratchTrace(const uint32_t *values,unsigned count) {
  static volatile LONG records;
  if(InterlockedIncrement(&records)>32 || count>16u) return;
  UINT copy[16];
  for(unsigned i=0;i<count;++i) copy[i]=values[i];
  AdmissionUmdDiagnostic("measure-scratch-helper",S_OK,copy,count);
}
static void AgxD3d10RenderTrace(const uint32_t *values,unsigned count) {
  static volatile LONG records;
  if(InterlockedIncrement(&records)>32 || count>16u) return;
  UINT copy[16];
  for(unsigned i=0;i<count;++i) copy[i]=values[i];
  AdmissionUmdDiagnostic("measure-render-msaa",S_OK,copy,count);
}
static void AgxD3d10VdmTrace(uint64_t va,const uint32_t *words,
                             unsigned count,unsigned draws) {
  static volatile LONG records;
  if(InterlockedIncrement(&records)>64 || count>13u) return;
  UINT values[16]={(UINT)va,(UINT)(va>>32),draws};
  for(unsigned i=0;i<count;++i) values[3+i]=words[i];
  AdmissionUmdDiagnostic("measure-vdm",S_OK,values,3u+count);
}

static void AgxD3d10FirstFault(unsigned site,uintptr_t context,
                              unsigned flags,unsigned draws) {
  static volatile LONG records;
  LONG count=InterlockedIncrement(&records);
  if(count>128) return;
  UINT values[6]={site,(UINT)context,(UINT)((uint64_t)context>>32),
      flags,draws,(UINT)count};
  AdmissionUmdDiagnostic("measure-native-first-fault",S_OK,values,ARRAYSIZE(values));
}

/* EXP870 diagnostic: every refused native batch, always logged ("reject-"
 * bypasses the record budget). kind 1=Begin 2=Finish precondition 3=Finish
 * fail site (detail0=GPUVA submit refusal line, detail1=callback result). */
static void AgxD3d10BatchRefusal(unsigned kind, unsigned site,
                                 unsigned detail0, unsigned detail1) {
  UINT values[4]={kind,site,detail0,detail1};
  AdmissionUmdDiagnostic("reject-batch",E_FAIL,values,4u);
}
/* EXP1070 diagnostic: per-process count of Asahi perf_debug messages (why
 * batches are flushed or synced). Digits fold to '#' so numeric variants
 * share one entry. Every 512 messages, one "measure-perf-reason" line per
 * entry that changed: {serial, new count, total, presents, text[0..23]}. */
static SRWLOCK AgxD3d10PerfLock=SRWLOCK_INIT;
static struct { UINT Hash, Count, Reported; char Text[24]; } AgxD3d10PerfTable[48];
static UINT AgxD3d10PerfTotal, AgxD3d10PerfSerial, AgxD3d10PerfLines;
static volatile LONG AgxD3d10Presents;
static void AgxD3d10PerfNote(const char *message) {
  char text[24]={0};
  UINT hash=2166136261u, index;
  for(UINT i=0;message && message[i] && message[i]!='\n' && i<63u;++i) {
    char c=message[i]>='0' && message[i]<='9' ? '#' : message[i];
    hash=(hash^(unsigned char)c)*16777619u;
    if(i<sizeof(text)) text[i]=c;
  }
  AcquireSRWLockExclusive(&AgxD3d10PerfLock);
  for(index=0;index+1u<ARRAYSIZE(AgxD3d10PerfTable);++index)
    if(!AgxD3d10PerfTable[index].Count || AgxD3d10PerfTable[index].Hash==hash) break;
  if(!AgxD3d10PerfTable[index].Count) {
    static const char other[24]="(other)";
    AgxD3d10PerfTable[index].Hash=hash;
    memcpy(AgxD3d10PerfTable[index].Text,
           index+1u<ARRAYSIZE(AgxD3d10PerfTable) ? text : other,sizeof(text));
  }
  ++AgxD3d10PerfTable[index].Count;
  if((++AgxD3d10PerfTotal & 511u)==0u && AgxD3d10PerfLines<4096u) {
    ++AgxD3d10PerfSerial;
    for(UINT i=0;i<ARRAYSIZE(AgxD3d10PerfTable) && AgxD3d10PerfTable[i].Count;++i) {
      if(AgxD3d10PerfTable[i].Count==AgxD3d10PerfTable[i].Reported) continue;
      UINT values[10]={AgxD3d10PerfSerial,
          AgxD3d10PerfTable[i].Count-AgxD3d10PerfTable[i].Reported,
          AgxD3d10PerfTotal,(UINT)AgxD3d10Presents};
      memcpy(&values[4],AgxD3d10PerfTable[i].Text,sizeof(AgxD3d10PerfTable[i].Text));
      AgxD3d10PerfTable[i].Reported=AgxD3d10PerfTable[i].Count;
      ++AgxD3d10PerfLines;
      AdmissionUmdDiagnostic("measure-perf-reason",S_OK,values,ARRAYSIZE(values));
    }
  }
  ReleaseSRWLockExclusive(&AgxD3d10PerfLock);
}

/* EXP3199 receipt: the process-lifetime shader variant store
 * (agx_win32_variant_cache.h) every 64 lookups: "measure-variant-cache"
 * {lookups, hits, misses, stores, evictions, entries, bytes,
 *  miss_blake3_lo, miss_blake3_hi, presents}; miss_blake3 is the first 8
 * bytes of the last missed shader's nir_blake3 as little-endian words. */
extern "C" void (*AgxWin32VariantCacheHook)(const uint32_t *values,unsigned count);
extern "C" void (*AgxWin32PassStoreHook)(const uint32_t *values,unsigned count);
extern "C" void agx_win32_pass_store_last(void);
static void AgxD3d10VariantCacheReceipt(const uint32_t *values,unsigned count) {
  static volatile LONG lines;
  UINT words[10]={0};
  if(!values || count!=9u || InterlockedIncrement(&lines)>4096) return;
  for(UINT i=0;i<9u;++i) words[i]=values[i];
  words[9]=(UINT)AgxD3d10Presents;
  AdmissionUmdDiagnostic("measure-variant-cache",S_OK,words,ARRAYSIZE(words));
}

/* EXP1080 diagnostic: inclusive QPC time per d3d10umd DDI (LOG_ENTRYPOINT)
 * and top-level time per window. Every ~2 s one "measure-ddi-window" line
 * {wall_us, toplevel_us, presents} and up to 12 "measure-ddi-time" lines
 * {calls, total_us, max_us, name[0..23]} sorted by total time. */
static SRWLOCK AgxD3d10DdiLock=SRWLOCK_INIT;
static struct { const char *Name; LONGLONG Ticks, Max; UINT Calls; } AgxD3d10DdiTable[96];
static LONGLONG AgxD3d10DdiTopLevel, AgxD3d10DdiWindowStart, AgxD3d10DdiFrequency;
static LONG AgxD3d10DdiWindowPresents;
static UINT AgxD3d10DdiLines;
extern "C" void AgxD3d10DdiTimerNote(const char *name, long long ticks,
                                     unsigned depth) {
  LARGE_INTEGER now;
  if(!name || ticks<0) return;
  AcquireSRWLockExclusive(&AgxD3d10DdiLock);
  if(!AgxD3d10DdiFrequency) {
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); AgxD3d10DdiFrequency=f.QuadPart;
    QueryPerformanceCounter(&now); AgxD3d10DdiWindowStart=now.QuadPart;
  }
  UINT i=0;
  for(;i<ARRAYSIZE(AgxD3d10DdiTable) && AgxD3d10DdiTable[i].Name &&
       AgxD3d10DdiTable[i].Name!=name;++i) {}
  if(i<ARRAYSIZE(AgxD3d10DdiTable)) {
    AgxD3d10DdiTable[i].Name=name; AgxD3d10DdiTable[i].Ticks+=ticks;
    if(ticks>AgxD3d10DdiTable[i].Max) AgxD3d10DdiTable[i].Max=ticks;
    ++AgxD3d10DdiTable[i].Calls;
  }
  if(depth==0) AgxD3d10DdiTopLevel+=ticks;
  QueryPerformanceCounter(&now);
  if(depth==0 && now.QuadPart-AgxD3d10DdiWindowStart>2*AgxD3d10DdiFrequency &&
     AgxD3d10DdiLines<4096u) {
    const LONGLONG us=AgxD3d10DdiFrequency/1000000 ? AgxD3d10DdiFrequency/1000000 : 1;
    UINT header[3]={(UINT)((now.QuadPart-AgxD3d10DdiWindowStart)/us),
        (UINT)(AgxD3d10DdiTopLevel/us),(UINT)InterlockedExchange(&AgxD3d10DdiWindowPresents,0)};
    AdmissionUmdDiagnostic("measure-ddi-window",S_OK,header,ARRAYSIZE(header));
    ++AgxD3d10DdiLines;
    for(UINT n=0;n<12u;++n) {
      UINT best=ARRAYSIZE(AgxD3d10DdiTable);
      for(UINT j=0;j<ARRAYSIZE(AgxD3d10DdiTable) && AgxD3d10DdiTable[j].Name;++j)
        if(AgxD3d10DdiTable[j].Calls &&
           (best==ARRAYSIZE(AgxD3d10DdiTable) ||
            AgxD3d10DdiTable[j].Ticks>AgxD3d10DdiTable[best].Ticks)) best=j;
      if(best==ARRAYSIZE(AgxD3d10DdiTable)) break;
      UINT values[9]={AgxD3d10DdiTable[best].Calls,
          (UINT)(AgxD3d10DdiTable[best].Ticks/us),(UINT)(AgxD3d10DdiTable[best].Max/us)};
      char text[24]={0};
      for(UINT k=0;k<sizeof(text) && AgxD3d10DdiTable[best].Name[k];++k)
        text[k]=AgxD3d10DdiTable[best].Name[k];
      memcpy(&values[3],text,sizeof(text));
      AdmissionUmdDiagnostic("measure-ddi-time",S_OK,values,ARRAYSIZE(values));
      ++AgxD3d10DdiLines;
      AgxD3d10DdiTable[best].Calls=0;
    }
    for(UINT j=0;j<ARRAYSIZE(AgxD3d10DdiTable);++j) {
      AgxD3d10DdiTable[j].Ticks=AgxD3d10DdiTable[j].Max=0; AgxD3d10DdiTable[j].Calls=0;
    }
    AgxD3d10DdiTopLevel=0; AgxD3d10DdiWindowStart=now.QuadPart;
  }
  ReleaseSRWLockExclusive(&AgxD3d10DdiLock);
}

/* EXP1056: kind 4 = first backend Failed transition, site = file<<16|line. */
static void AgxD3d10BackendFail(unsigned site) {
  AgxD3d10BatchRefusal(4u, site, 0u, 0u);
}

VOID AgxD3d10WindowsDiagnosticSetError(
    PCSTR function,UINT line,HRESULT status) {
  char stage[192];
  if(!function || SUCCEEDED(status)) return;
  if(_snprintf_s(stage,sizeof(stage),_TRUNCATE,
      "reject-seterror fn=%s line=%u",function,line)<0) return;
  AdmissionUmdDiagnostic(stage,status,NULL,0u);
}

VOID AgxD3d10WindowsDiagnosticResource(
    PCSTR Stage,const D3D10DDIARG_CREATERESOURCE *r) {
  UINT values[16]={0};
  if(r) {
    values[0]=(UINT)r->Format;values[1]=(UINT)r->ResourceDimension;
    values[2]=(UINT)r->Usage;values[3]=r->BindFlags;
    values[4]=r->MapFlags;values[5]=r->MiscFlags;
    values[6]=r->MipLevels;values[7]=r->ArraySize;
    values[8]=r->SampleDesc.Count;values[9]=r->SampleDesc.Quality;
    values[10]=r->pPrimaryDesc!=NULL;values[11]=r->pInitialDataUP!=NULL;
    if(r->pMipInfoList && r->MipLevels) {
      values[12]=r->pMipInfoList[0].TexelWidth;
      values[13]=r->pMipInfoList[0].TexelHeight;
      values[14]=r->pMipInfoList[0].TexelDepth;
    }
    values[15]=r->pMipInfoList!=NULL;
  }
  AdmissionUmdDiagnostic(Stage,r?S_OK:E_INVALIDARG,values,16u);
}

VOID AgxD3d10WindowsDiagnosticBufferUsage(
    const D3D10DDIARG_CREATERESOURCE *r) {
  UINT values[5]={0};
  if(r) {
    values[0]=r->Usage;
    values[1]=r->BindFlags;
    values[2]=r->MapFlags;
    values[3]=r->MiscFlags;
    if(r->pMipInfoList && r->MipLevels)
      values[4]=r->pMipInfoList[0].TexelWidth;
  }
  AdmissionUmdDiagnostic("reject-buffer-usage",E_NOTIMPL,values,ARRAYSIZE(values));
}

enum AGX_D3D10_WINDOWS_DEVICE_STAGE {
  AgxD3d10DeviceAllocated,
  AgxD3d10DeviceRuntimeReady,
  AgxD3d10DeviceNativeScreenReady,
  AgxD3d10DeviceNativeContextReady,
  AgxD3d10DeviceReady,
  AgxD3d10DeviceClosing,
  AgxD3d10DeviceNativeContextReleased,
  AgxD3d10DeviceNativeScreenReleased,
  AgxD3d10DeviceRuntimeReleased,
  AgxD3d10DeviceFreed
};

typedef struct _AGX_D3D10_WINDOWS_TERMINAL {
  struct _AGX_D3D10_WINDOWS_TERMINAL *Next;
  HRESULT Error;
  ULONG Stage,ActiveBuffersAndQueryMarkers,NativeContexts,LiveBos;
  BOOL KernelQuiesced;
} AGX_D3D10_WINDOWS_TERMINAL;
enum {
  AgxD3d10TerminalCountMask=0xffffu,
  AgxD3d10TerminalQueryShift=16u
};
static_assert(ADMISSION_UMD_SCREEN_FENCE_LIMIT<=AgxD3d10TerminalCountMask,
              "terminal query-marker field is too small");

struct AGX_D3D10_WINDOWS_ADAPTER {
  ADMISSION_UMD_ADAPTER Runtime;
  SRWLOCK Lock;
  ULONG Devices;
  AGX_D3D10_WINDOWS_DEVICE *Owners;
  AGX_D3D10_WINDOWS_TERMINAL *Terminal;
  /* S2: "measure-dxgi-mpo-feature" written (AgxD3d10WindowsKernelMpoTwoPlanes). */
  volatile LONG MpoReceipt;
};
struct AGX_D3D10_WINDOWS_DEVICE {
  ADMISSION_UMD_DEVICE Runtime;
  ADMISSION_UMD_ASAHI_OWNER Owner;
  AGX_WIN32_ASAHI_BACKEND Backend;
  AGX_WIN32_ASAHI_OWNER_OPS OwnerOperations;
  struct pipe_screen *Screen;
  struct pipe_context *Context;
  AGX_D3D10_WINDOWS_ADAPTER *Adapter;
  AGX_D3D10_WINDOWS_DEVICE *Next;
  AGX_D3D10_WINDOWS_DEVICE_STAGE Stage;
  HRESULT InitialFailure;
  HRESULT CleanupStatus;
  BOOL KernelQuiesced;
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *PendingPresentations;
  BOOL BltPresented; /* GDI-2: the kernel may still copy for a blt present */
};
struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE {
  AGX_D3D10_WINDOWS_DEVICE *Device;
  ADMISSION_UMD_RESOURCE Resource;
  AGX_WIN32_SCREEN_BUFFER RenderBuffer;
  struct pipe_resource *RenderResource;
  /* What the application renders into when RenderResource cannot be it: a
   * multisampled, 10-bit or half-float back buffer. Resolved and converted into
   * RenderResource or the Blt destination. Else NULL. */
  struct pipe_resource *Private;
  /* The chroma plane of a shared NV12, P010 or P016 texture, whose luma plane
   * is RenderResource. Else NULL. */
  struct pipe_resource *Chroma;
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Next;
};

VOID AgxD3d10WindowsDiagnosticState(AGX_D3D10_WINDOWS_DEVICE *d,PCSTR stage) {
  if(!d || d->Stage!=AgxD3d10DeviceReady) return;
  UINT state[16],bindings[16];
  AgxWin32AsahiContextDiagnostic(d->Context,state,bindings);
  AdmissionUmdDiagnostic(stage,d->Runtime.LastScreenError,state,16);
  AdmissionUmdDiagnostic("native-bindings",S_OK,bindings,16);
  ADMISSION_UMD_ASAHI_BATCH *b=(ADMISSION_UMD_ASAHI_BATCH *)d->Runtime.NativeBatchTransaction;
  UINT runtime[12]={ (UINT)d->Runtime.DrawTerminal,d->Runtime.CommandBufferSize,
      d->Runtime.AllocationListSize,d->Runtime.PatchListSize,b!=NULL,
      b?(UINT)b->Phase:0,b?(UINT)b->Submission.Phase:0,
      b?(UINT)b->Submission.RenderStatus:0,b?(UINT)b->Submission.PostStatus:0,
      b?b->Submission.CommandBytes:0,b?b->Submission.Count:0,
      b?b->Submission.Fence:0 };
  AdmissionUmdDiagnostic("native-runtime",d->Runtime.LastScreenError,runtime,12);
}
static BOOL presentation_linear_format(D3DDDIFORMAT windowsFormat,
                                       AGX_WIN32_ASAHI_LINEAR_FORMAT *format) {
  if(!format) return FALSE;
  switch(windowsFormat) {
  /* An X8 format (a GDI texture) has the same bytes; its DxgiFormat gives
   * the views an alpha of 1. */
  case D3DDDIFMT_A8R8G8B8:
  case D3DDDIFMT_X8R8G8B8:
    *format=AgxWin32AsahiLinearFormatBgra8Unorm;return TRUE;
  case D3DDDIFMT_A8B8G8R8:
  case D3DDDIFMT_X8B8G8R8:
    *format=AgxWin32AsahiLinearFormatRgba8Unorm;return TRUE;
  default: return FALSE;
  }
}

static BOOL presentation_pipe_format(const struct pipe_resource *resource,
                                     enum pipe_format *format) {
  if(!resource || !format) return FALSE;
  switch(resource->format) {
  case PIPE_FORMAT_B8G8R8A8_UNORM:
  case PIPE_FORMAT_R8G8B8A8_UNORM:
  case PIPE_FORMAT_R10G10B10A2_UNORM:
  case PIPE_FORMAT_R16G16B16A16_FLOAT:
    *format=resource->format;return TRUE;
  default: return FALSE;
  }
}

/* DXGI ("Converting data for the color space"): integer display formats hold
 * sRGB-encoded values, R16G16B16A16_FLOAT linear ones. Between two integer
 * formats the stored values are copied; half-float into 8 bits is encoded. */
static BOOL presentation_convert(enum pipe_format source,
                                 enum pipe_format *destination) {
  if(source==*destination ||
     (source!=PIPE_FORMAT_R16G16B16A16_FLOAT &&
      *destination!=PIPE_FORMAT_R16G16B16A16_FLOAT)) return TRUE;
  if(*destination==PIPE_FORMAT_B8G8R8A8_UNORM)
    *destination=PIPE_FORMAT_B8G8R8A8_SRGB;
  else if(*destination==PIPE_FORMAT_R8G8B8A8_UNORM)
    *destination=PIPE_FORMAT_R8G8B8A8_SRGB;
  else return FALSE;
  return TRUE;
}

/* What the application renders into and copies from. */
static struct pipe_resource *presentation_rendered(
    const AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record) {
  return record->Private?record->Private:record->RenderResource;
}

/* APPLE_AGX_D3D_BACK_BUFFER_FORMATS=0 in the application's environment refuses
 * 10-bit, half-float, RGBA8 sRGB and unordered-access back buffers, as before; read once per process, only
 * when such a buffer is created. */
static BOOL presentation_formats_enabled(VOID) {
  static volatile LONG cached=-1;
  LONG value=InterlockedCompareExchange(&cached,-1,-1);
  if(value<0) {
    char text[2];
    value=GetEnvironmentVariableA("APPLE_AGX_D3D_BACK_BUFFER_FORMATS",text,sizeof(text))==1 &&
        text[0]=='0'?0:1;
    InterlockedExchange(&cached,value);
  }
  return value!=0;
}

/* A blt-model swap chain in a window presents into the window's surface, a
 * shared texture the creating process never renders into (EXP1226: BGRA8, bind
 * shader resource only, for opengl32). DXGI asks for it in the swap chain's own
 * format (dxgi.dll passes that format to DwmpDxGetWindowSharedSurface). Such a
 * surface gets 8-bit storage, which its views and copies translate as for an
 * opened back buffer. sRGB and X8 storage is lossless, so there a render target
 * binding is admitted too; a 10-bit or half-float texture which an application
 * renders into and shares would lose data and stays refused.
 * DXGI_FORMAT_UNKNOWN: not such a surface. */
static DXGI_FORMAT presentation_window_surface_format(
    const D3D10DDIARG_CREATERESOURCE *r) {
  const UINT views=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET;
  DXGI_FORMAT storage;
  if(r->MiscFlags!=D3D10_DDI_RESOURCE_MISC_SHARED || r->pPrimaryDesc ||
     !(r->BindFlags & views) || (r->BindFlags & ~views)) return DXGI_FORMAT_UNKNOWN;
  switch(r->Format) {
  case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: storage=DXGI_FORMAT_R8G8B8A8_UNORM;break;
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
  case DXGI_FORMAT_B8G8R8X8_UNORM:
  case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: storage=DXGI_FORMAT_B8G8R8A8_UNORM;break;
  case DXGI_FORMAT_R10G10B10A2_UNORM:
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
    if(r->BindFlags!=D3D10_DDI_BIND_SHADER_RESOURCE) return DXGI_FORMAT_UNKNOWN;
    storage=DXGI_FORMAT_B8G8R8A8_UNORM;break;
  default: return DXGI_FORMAT_UNKNOWN;
  }
  if(!presentation_formats_enabled()) return DXGI_FORMAT_UNKNOWN;
  const UINT values[3]={(UINT)r->Format,r->BindFlags,(UINT)storage};
  AdmissionUmdDiagnostic("measure-window-surface",S_OK,values,3u);
  return storage;
}

/* The storage of an sRGB back buffer (blt model; DXGI refuses sRGB in the flip
 * model) is the UNORM one, as BGRA8's already is: its render target views
 * encode and a present copies the bytes. */
static DXGI_FORMAT presentation_storage_format(
    const D3D10DDIARG_CREATERESOURCE *r) {
  const DXGI_FORMAT surface=presentation_window_surface_format(r);
  if(surface!=DXGI_FORMAT_UNKNOWN) return surface;
  if(r->Format!=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
     !(r->BindFlags & D3D10_DDI_BIND_PRESENT) || !presentation_formats_enabled())
    return r->Format;
  const UINT values[2]={r->BindFlags,r->MiscFlags};
  AdmissionUmdDiagnostic("measure-srgb-presentation",S_OK,values,2u);
  return DXGI_FORMAT_R8G8B8A8_UNORM;
}

/* DXGI_USAGE_UNORDERED_ACCESS: a compute shader writes the back buffer. The
 * linear storage takes such writes (AgxWin32AsahiImportLinearColor32), so the
 * allocation contract, which has no name for the binding, does not see it. */
static UINT presentation_bind_flags(const D3D10DDIARG_CREATERESOURCE *r) {
  if(!(r->BindFlags & D3D11_DDI_BIND_UNORDERED_ACCESS) ||
     !presentation_formats_enabled()) return r->BindFlags;
  const UINT values[3]={(UINT)r->Format,r->BindFlags,r->MiscFlags};
  AdmissionUmdDiagnostic("measure-uav-presentation",S_OK,values,3u);
  return r->BindFlags & ~(UINT)D3D11_DDI_BIND_UNORDERED_ACCESS;
}

/* A back buffer the 8-bit single-sampled presentation storage cannot be:
 * - 2x/4x, blt model only: in a window DXGI passes it to BltDXGI with
 *   Flags.Resolve ("the source is a multi-sampled resource ... in which
 *   D3D10_DDI_BIND_PRESENT was set"); in exclusive full screen it is a primary
 *   (pPrimaryDesc), and what is scanned out is its resolved presentation
 *   allocation. Never a shared surface;
 * - R10G10B10A2 and R16G16B16A16_FLOAT, blt or flip model (D3D12's C40). DWM
 *   opens the storage and views it in the swap chain's format, which
 *   CreateShaderResourceView translates. */
static BOOL presentation_private_format(
    const D3D10DDIARG_CREATERESOURCE *r,enum pipe_format *format) {
  const BOOL single=r->SampleDesc.Count==1u;
  if((!single && r->SampleDesc.Count!=2u && r->SampleDesc.Count!=4u) ||
     r->SampleDesc.Quality!=0u || r->pInitialDataUP ||
     !(r->BindFlags & D3D10_DDI_BIND_PRESENT) ||
     /* a compute shader or a copy can fill a single-sampled one */
     (!single && !(r->BindFlags & D3D10_DDI_BIND_RENDER_TARGET)))
    return FALSE;
  if(r->SampleDesc.Count!=1u &&
     ((r->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ||
      !(AgxD3d10WindowsMsaaProbe() & 0x20u)))
    return FALSE;
  switch(r->Format) {
  case DXGI_FORMAT_B8G8R8A8_UNORM:
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    *format=PIPE_FORMAT_B8G8R8A8_UNORM;return !single;
  case DXGI_FORMAT_R8G8B8A8_UNORM:
  case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    *format=PIPE_FORMAT_R8G8B8A8_UNORM;return !single;
  case DXGI_FORMAT_R10G10B10A2_UNORM: /* no 2x/4x levels reported */
    *format=PIPE_FORMAT_R10G10B10A2_UNORM;
    return single && presentation_formats_enabled();
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
    *format=PIPE_FORMAT_R16G16B16A16_FLOAT;return presentation_formats_enabled();
  default: return FALSE;
  }
}

/* Asahi compresses a render target and cannot write a compressed image: the
 * first dispatch into it would copy the whole texture into a new, writable one
 * (agx_decompress). With the image bind it is writable from the start, as every
 * other unordered-access texture of this frontend is. */
static unsigned presentation_private_bind(const D3D10DDIARG_CREATERESOURCE *r) {
  return PIPE_BIND_RENDER_TARGET|PIPE_BIND_SAMPLER_VIEW|
      ((r->BindFlags & D3D11_DDI_BIND_UNORDERED_ACCESS)?PIPE_BIND_SHADER_IMAGE:0u);
}

/* Presents show the resolved and converted image. */
static void presentation_resolve(struct pipe_context *context,
    const AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record) {
  struct pipe_blit_info info={};
  info.src.resource=record->Private;
  info.src.format=record->Private->format;
  info.dst.resource=record->RenderResource;
  info.dst.format=record->RenderResource->format;
  if(!presentation_convert(info.src.format,&info.dst.format)) return;
  info.src.box.width=info.dst.box.width=(int32_t)record->RenderResource->width0;
  info.src.box.height=info.dst.box.height=(int32_t)record->RenderResource->height0;
  info.src.box.depth=info.dst.box.depth=1;
  info.mask=PIPE_MASK_RGBA;
  info.filter=PIPE_TEX_FILTER_NEAREST;
  context->blit(context,&info);
}

static BOOL collect_presentations(AGX_D3D10_WINDOWS_DEVICE *device) {
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **link=&device->PendingPresentations;
  while(*link) {
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record=*link;
    (void)AgxWin32AsahiCollect(&device->Backend);
    if(AdmissionUmdScreenAllocationRegistered(&device->Runtime,
                                               record->Resource.KernelAllocation)) {
      link=&record->Next;continue;
    }
    D3D10DDI_HDEVICE deviceHandle={0};D3D10DDI_HRESOURCE resourceHandle={0};
    deviceHandle.pDrvPrivate=&device->Runtime;
    resourceHandle.pDrvPrivate=&record->Resource;
    AdmissionUmdDestroyResource(deviceHandle,resourceHandle);
    *link=record->Next;
    HeapFree(GetProcessHeap(),0,record);
  }
  return device->PendingPresentations==NULL;
}

static HRESULT attach_presentation_render_resource(
    AGX_D3D10_WINDOWS_DEVICE *device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record,BOOL contents) {
  const ADMISSION_ALLOCATION_DESCRIPTION *desc=&record->Resource.DirectFlip.Allocation;
  AGX_WIN32_ASAHI_LINEAR_FORMAT format;
  if(!presentation_linear_format((D3DDDIFORMAT)desc->Format,&format))
    return E_INVALIDARG;
  const APPLE_AGX_U32 access=AppleAgxWin32BufferCpuRead|
      AppleAgxWin32BufferCpuWrite|AppleAgxWin32BufferGpuRead|
      AppleAgxWin32BufferGpuWrite;
#ifdef APPLE_AGX_GPUVA_WINSYS
  const APPLE_AGX_U64 alignment=0x10000ULL;
#else
  const APPLE_AGX_U64 alignment=device->Runtime.Screen.Info.PageBytes;
#endif
  HRESULT result=AdmissionUmdScreenAdoptAllocation(&device->Runtime,
      record->Resource.KernelAllocation,desc->Size,alignment,
      AgxWin32BufferClassGeneral,access,
#ifdef APPLE_AGX_GPUVA_WINSYS
      record->Resource.WrittenPrimary,desc->CpuVisible==0u,
#endif
      &record->RenderBuffer);
  if(FAILED(result)) return result;
  record->RenderResource=AgxWin32AsahiImportLinearColor32(device->Screen,
      &record->RenderBuffer,desc->Width,desc->Height,desc->Pitch,desc->Size,format,contents);
  if(!record->RenderResource) {
    (void)AgxWin32ScreenDestroyBuffer(&device->Runtime.Screen,&record->RenderBuffer);
    ZeroMemory(&record->RenderBuffer,sizeof(record->RenderBuffer));
    return FAILED(device->Runtime.LastScreenError)?device->Runtime.LastScreenError:E_FAIL;
  }
  return S_OK;
}

/* The same for the two planes of a shared planar texture. */
static HRESULT attach_presentation_planes(
    AGX_D3D10_WINDOWS_DEVICE *device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record) {
  const ADMISSION_ALLOCATION_DESCRIPTION *desc=&record->Resource.DirectFlip.Allocation;
  const APPLE_AGX_U32 access=AppleAgxWin32BufferCpuRead|
      AppleAgxWin32BufferCpuWrite|AppleAgxWin32BufferGpuRead|
      AppleAgxWin32BufferGpuWrite;
#ifdef APPLE_AGX_GPUVA_WINSYS
  const APPLE_AGX_U64 alignment=0x10000ULL;
#else
  const APPLE_AGX_U64 alignment=device->Runtime.Screen.Info.PageBytes;
#endif
  HRESULT result=AdmissionUmdScreenAdoptAllocation(&device->Runtime,
      record->Resource.KernelAllocation,desc->Size,alignment,
      AgxWin32BufferClassGeneral,access,
#ifdef APPLE_AGX_GPUVA_WINSYS
      FALSE,TRUE,
#endif
      &record->RenderBuffer);
  if(FAILED(result)) return result;
  struct pipe_resource *planes[2];
  if(!AgxWin32AsahiImportLinearPlanes(device->Screen,&record->RenderBuffer,
         desc->Width,desc->Height,desc->Pitch,desc->Size,desc->BytesPerPixel,planes)) {
    (void)AgxWin32ScreenDestroyBuffer(&device->Runtime.Screen,&record->RenderBuffer);
    ZeroMemory(&record->RenderBuffer,sizeof(record->RenderBuffer));
    return FAILED(device->Runtime.LastScreenError)?device->Runtime.LastScreenError:E_FAIL;
  }
  record->RenderResource=planes[0];
  record->Chroma=planes[1];
  return S_OK;
}

static void unlink_owner(AGX_D3D10_WINDOWS_DEVICE *owner) {
  if(!owner || !owner->Adapter) return;
  AGX_D3D10_WINDOWS_ADAPTER *adapter=owner->Adapter;
  AcquireSRWLockExclusive(&adapter->Lock);
  AGX_D3D10_WINDOWS_DEVICE **link=&adapter->Owners;
  while(*link && *link!=owner) link=&(*link)->Next;
  if(*link==owner) *link=owner->Next;
  if(adapter->Devices) --adapter->Devices;
  ReleaseSRWLockExclusive(&adapter->Lock);
}

static void unlink_and_free(AGX_D3D10_WINDOWS_DEVICE **inout) {
  if(!inout || !*inout) return;
  AGX_D3D10_WINDOWS_DEVICE *owner=*inout;
  unlink_owner(owner);
  owner->Stage=AgxD3d10DeviceFreed;
  HeapFree(GetProcessHeap(),0,owner);
  *inout=NULL;
}

static HRESULT native_close_error(const AGX_D3D10_WINDOWS_DEVICE *owner) {
  return FAILED(owner->Runtime.LastScreenError) ? owner->Runtime.LastScreenError
                                                : HRESULT_FROM_WIN32(ERROR_BUSY);
}

static void begin_close(AGX_D3D10_WINDOWS_DEVICE *owner) {
  if(owner->Stage>=AgxD3d10DeviceClosing) return;
  owner->Stage=AgxD3d10DeviceClosing;
  agx_win32_pass_store_last();
}

static HRESULT close_device(AGX_D3D10_WINDOWS_DEVICE **inout) {
  AGX_D3D10_WINDOWS_DEVICE *owner=*inout;
  BOOL consumed=FALSE;
  HRESULT result;
  if(owner->Stage<AgxD3d10DeviceRuntimeReady) {
    unlink_and_free(inout);
    return S_OK;
  }
  begin_close(owner);
  owner->Backend.Closing=1;
  if(owner->Stage==AgxD3d10DeviceClosing) {
    if(owner->Backend.ContextCount>(owner->Context?1u:0u))
      return owner->CleanupStatus=HRESULT_FROM_WIN32(ERROR_BUSY);
    owner->Runtime.LastScreenError=S_OK;
    if(owner->Context && !AgxWin32AsahiContextDestroy(owner->Context))
      return owner->CleanupStatus=native_close_error(owner);
    owner->Context=NULL;
    if(!collect_presentations(owner))
      return owner->CleanupStatus=HRESULT_FROM_WIN32(ERROR_BUSY);
    owner->Stage=AgxD3d10DeviceNativeContextReleased;
  }
  if(owner->Stage==AgxD3d10DeviceNativeContextReleased) {
    owner->Runtime.LastScreenError=S_OK;
    if(owner->Screen && !AgxWin32AsahiScreenDestroy(owner->Screen))
      return owner->CleanupStatus=native_close_error(owner);
    owner->Screen=NULL;
    owner->Stage=AgxD3d10DeviceNativeScreenReleased;
  }
  if(owner->Stage==AgxD3d10DeviceNativeScreenReleased) {
    result=AdmissionUmdScreenBeginClose(&owner->Runtime);
    if(FAILED(result)) return owner->CleanupStatus=result;
    result=AdmissionUmdRuntimeDeviceFinalize(&owner->Runtime,&consumed);
    if(!consumed) return owner->CleanupStatus=FAILED(result)?result:E_FAIL;
    owner->Stage=AgxD3d10DeviceRuntimeReleased;
    owner->CleanupStatus=result;
  }
  if(owner->Stage==AgxD3d10DeviceRuntimeReleased) {
    result=owner->CleanupStatus;
    unlink_and_free(inout);
    return result;
  }
  return owner->CleanupStatus=E_FAIL;
}

HRESULT AgxD3d10WindowsOpenAdapter(const D3D10DDIARG_OPENADAPTER *Args,
                                  AGX_D3D10_WINDOWS_ADAPTER **Adapter) {
  AdmissionUmdDiagnostic("g4-open-adapter-enter",S_OK,NULL,0u);
  if (Args) {
    UINT values[2] = {Args->Interface, Args->Version};
    AdmissionUmdDiagnostic("g4-open-adapter-args",S_OK,values,2u);
  }
  if (Adapter == NULL || *Adapter != NULL) {
    AdmissionUmdDiagnostic("g4-open-adapter-exit",E_INVALIDARG,NULL,0u);
    return E_INVALIDARG;
  }
  AGX_D3D10_WINDOWS_ADAPTER *owner =
      (AGX_D3D10_WINDOWS_ADAPTER *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                           sizeof(*owner));
  if (owner == NULL) {
    AdmissionUmdDiagnostic("g4-open-adapter-exit",E_OUTOFMEMORY,NULL,0u);
    return E_OUTOFMEMORY;
  }
  HRESULT result = AdmissionUmdRuntimeAdapterInitialize(&owner->Runtime, Args);
  if (FAILED(result)) {
    AdmissionUmdDiagnostic("g4-open-adapter-exit",result,NULL,0u);
    HeapFree(GetProcessHeap(), 0, owner); return result;
  }
  InitializeSRWLock(&owner->Lock);
  *Adapter = owner;
  AdmissionUmdDiagnostic("g4-open-adapter-exit",S_OK,NULL,0u);
  return S_OK;
}

HRESULT AgxD3d10WindowsCloseAdapter(AGX_D3D10_WINDOWS_ADAPTER **Adapter) {
  if (Adapter == NULL || *Adapter == NULL) return E_INVALIDARG;
  AGX_D3D10_WINDOWS_ADAPTER *owner = *Adapter;
  AcquireSRWLockExclusive(&owner->Lock);
  if (owner->Devices != 0u || owner->Owners != NULL) {
    ReleaseSRWLockExclusive(&owner->Lock);
    return HRESULT_FROM_WIN32(ERROR_BUSY);
  }
  ReleaseSRWLockExclusive(&owner->Lock);
  while(owner->Terminal) {
    AGX_D3D10_WINDOWS_TERMINAL *record=owner->Terminal;
    owner->Terminal=record->Next;
    HeapFree(GetProcessHeap(),0,record);
  }
  /* As with the runtime adapter handle, the caller serializes CloseAdapter
   * against new calls using that handle. Device callbacks run outside Lock. */
  HeapFree(GetProcessHeap(), 0, owner);
  *Adapter = NULL;
  return S_OK;
}

HRESULT AgxD3d10WindowsCreateDevice(AGX_D3D10_WINDOWS_ADAPTER *Adapter,
                                   const D3D10DDIARG_CREATEDEVICE *Args,
                                   AGX_D3D10_WINDOWS_DEVICE **Device) {
  AgxWin32BoIdentityHook=AgxD3d10BoIdentity;
  AdmissionUmdDiagnostic("g4-create-device-enter",S_OK,NULL,0u);
  if (Args) {
    UINT values[2] = {Args->Interface, Args->Version};
    AdmissionUmdDiagnostic("g4-create-device-args",S_OK,values,2u);
  }
  if (Adapter == NULL || Device == NULL || *Device != NULL) {
    AdmissionUmdDiagnostic("g4-create-device-exit",E_INVALIDARG,NULL,0u);
    return E_INVALIDARG;
  }
  AGX_D3D10_WINDOWS_DEVICE *owner =
      (AGX_D3D10_WINDOWS_DEVICE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                          sizeof(*owner));
  if (owner == NULL) {
    AdmissionUmdDiagnostic("g4-create-device-exit",E_OUTOFMEMORY,NULL,0u);
    return E_OUTOFMEMORY;
  }
  owner->Adapter=Adapter;
  owner->Stage=AgxD3d10DeviceAllocated;
  owner->InitialFailure=S_OK;
  owner->CleanupStatus=S_OK;
  AcquireSRWLockExclusive(&Adapter->Lock);
  if (Adapter->Devices == ~(ULONG)0u) {
    ReleaseSRWLockExclusive(&Adapter->Lock);
    HeapFree(GetProcessHeap(), 0, owner);
    AdmissionUmdDiagnostic("g4-create-device-exit",E_OUTOFMEMORY,NULL,0u);
    return E_OUTOFMEMORY;
  }
  ++Adapter->Devices;
  owner->Next=Adapter->Owners;
  Adapter->Owners=owner;
  ReleaseSRWLockExclusive(&Adapter->Lock);
  HRESULT result = AdmissionUmdRuntimeDeviceInitialize(&owner->Runtime,
                                                       &Adapter->Runtime, Args);
  if(FAILED(result)) goto failed;
  owner->Stage=AgxD3d10DeviceRuntimeReady;
  owner->Owner.Device=&owner->Runtime;
  owner->Owner.Backend=&owner->Backend;
  AdmissionUmdAsahiOwnerOperations(&owner->OwnerOperations);
  /* D3D-G4: D3D depth-stencil views submit ZLS attachments through the same
   * winsys/KMD path the GL ICD validated (EXP1149). */
  owner->Backend.ZlsAttachments=1;
  /* D3D-H6: out-of-bounds constant-buffer, UAV and vertex reads return 0
   * and out-of-bounds UAV writes are dropped (D3D11.3 7.5, 8.19.2). */
  owner->Backend.D3dRobustness=1;
  /* The screen multisamples whenever the caps report 2x/4x. */
  owner->Backend.Multisample=(AgxD3d10WindowsMsaaProbe() & 0x30u) ||
      AgxD3d10WindowsDiagnosticSwitch("APPLE_AGX_D3D_SCREEN_MSAA") ? 1 : 0;
  owner->Screen=AgxWin32AsahiScreenCreateForWindows(&owner->Backend,&owner->Runtime.Screen,
      &owner->OwnerOperations,&owner->Owner,AdmissionUmdAsahiBatchOperations());
  {
    /* EXP1317: + the SGX core topology the KMD reported. */
    UINT values[6]={owner->Screen!=NULL ? 1u : 0u,
                    owner->Backend.Native!=NULL ? 1u : 0u,
                    owner->Backend.Failed ? 1u : 0u,
                    owner->Backend.GpuvaReady ? 1u : 0u,
                    owner->Runtime.Screen.Info.CoresPerCluster,
                    owner->Runtime.Screen.Info.CoreMask};
    AdmissionUmdDiagnostic("g4-native-screen-create",owner->Runtime.LastScreenError,
                           values,ARRAYSIZE(values));
  }
  if(!owner->Screen) {
    owner->Screen=AgxWin32AsahiScreenRecover(&owner->Backend);
    if(owner->Screen) owner->Stage=AgxD3d10DeviceNativeScreenReady;
    result=FAILED(owner->Runtime.LastScreenError)?owner->Runtime.LastScreenError:E_OUTOFMEMORY;
    goto failed;
  }
  owner->Stage=AgxD3d10DeviceNativeScreenReady;
  owner->Context=AgxWin32AsahiContextCreate(owner->Screen,&owner->Owner);
  if(!owner->Context) { result=E_OUTOFMEMORY;goto failed; }
  owner->Stage=AgxD3d10DeviceNativeContextReady;
  AgxWin32BatchRefusalHook=AgxD3d10BatchRefusal;
  AgxWin32BackendFailHook=AgxD3d10BackendFail;
  AgxWin32VdmTraceHook=AgxD3d10VdmTrace;
  AgxWin32RenderTraceHook=AgxD3d10RenderTrace;
  AgxWin32ScratchTraceHook=AgxD3d10ScratchTrace;
  AgxWin32FirstFaultHook=AgxD3d10FirstFault;
  AgxWin32PerfHook=AgxD3d10PerfNote;
  AgxWin32VariantCacheHook=AgxD3d10VariantCacheReceipt;
  AgxWin32PassStoreHook=AdmissionUmdPassStoreReceipt;
  owner->Stage=AgxD3d10DeviceReady;
  *Device = owner;
  AdmissionUmdDiagnostic("g4-create-device-exit",S_OK,NULL,0u);
  return S_OK;
failed:
  owner->InitialFailure=result;
  AdmissionUmdDiagnostic("g4-create-device-exit",result,NULL,0u);
  {
    AGX_D3D10_WINDOWS_DEVICE *cleanup=owner;
    HRESULT cleanupResult=close_device(&cleanup);
    if(cleanup) {
      cleanup->CleanupStatus=cleanupResult;
      *Device=cleanup;
    }
  }
  return result;
}

HRESULT AgxD3d10WindowsCloseDevice(AGX_D3D10_WINDOWS_DEVICE **Device) {
  if (Device == NULL || *Device == NULL) return E_INVALIDARG;
  return close_device(Device);
}

static HRESULT terminalize_device(AGX_D3D10_WINDOWS_DEVICE **inout,HRESULT error) {
  AGX_D3D10_WINDOWS_DEVICE *owner=*inout;
  AGX_D3D10_WINDOWS_ADAPTER *adapter=owner->Adapter;
  ULONG stage=owner->Stage,activeBuffers=0,queryMarkers=0;
  ULONG nativeContexts=owner->Backend.ContextCount,liveBos=owner->Backend.LiveBos;
  BOOL kernelQuiesced=owner->KernelQuiesced;
  static_assert(sizeof(*owner)>=sizeof(AGX_D3D10_WINDOWS_TERMINAL),
                "terminal record must fit the consumed owner allocation");
  if(SUCCEEDED(error)) error=E_FAIL;
  activeBuffers=owner->Runtime.ScreenBuffers.Live;
  for(UINT i=0;i<ADMISSION_UMD_SCREEN_FENCE_LIMIT;++i)
    if(owner->Runtime.ScreenFences[i].Active &&
       owner->Runtime.ScreenFences[i].Kind!=AdmissionUmdFenceDraw)
      ++queryMarkers;
  ULONG packedCounts=0;
  if(activeBuffers<=AgxD3d10TerminalCountMask &&
     queryMarkers<=AgxD3d10TerminalCountMask) {
    packedCounts=activeBuffers|
        (queryMarkers<<AgxD3d10TerminalQueryShift);
  } else {
    error=E_FAIL;
  }
  {
    /* EXP1132: app DestroyDevice still terminalizes (ApplicationFrameHost,
     * M365Copilot); name the close stage and state that refused it. */
    UINT values[9]={stage,(UINT)error,(UINT)owner->CleanupStatus,
        activeBuffers,queryMarkers,nativeContexts,liveBos,
        (UINT)kernelQuiesced,(UINT)owner->Runtime.LastScreenError};
    AdmissionUmdDiagnostic("device-terminal",error,values,ARRAYSIZE(values));
  }
  AdmissionUmdSetError(&owner->Runtime,error);
  unlink_owner(owner);
  ZeroMemory(owner,sizeof(*owner));
  AGX_D3D10_WINDOWS_TERMINAL *record=(AGX_D3D10_WINDOWS_TERMINAL *)owner;
  record->Error=error;record->Stage=stage;
  record->ActiveBuffersAndQueryMarkers=packedCounts;
  record->NativeContexts=nativeContexts;record->LiveBos=liveBos;
  record->KernelQuiesced=kernelQuiesced;
  AcquireSRWLockExclusive(&adapter->Lock);
  record->Next=adapter->Terminal;
  adapter->Terminal=record;
  ReleaseSRWLockExclusive(&adapter->Lock);
  *inout=NULL;
  return error;
}

HRESULT AgxD3d10WindowsDestroyDeviceDdi(AGX_D3D10_WINDOWS_DEVICE **Device,
                                       BOOL *Consumed) {
  AGX_D3D10_WINDOWS_DEVICE *owner;
  BOOL destroyed=FALSE;
  HRESULT result;
  if(Consumed) *Consumed=FALSE;
  if(!Device || !*Device || !Consumed) return E_INVALIDARG;
  owner=*Device;
  begin_close(owner);
  owner->Backend.Closing=1;
  if(owner->Backend.ContextCount>(owner->Context?1u:0u))
    return terminalize_device(Device,HRESULT_FROM_WIN32(ERROR_BUSY));
  /* EXP1133 device-terminal: apps destroyed devices with a batch still
   * active; once the kernel context was gone it could neither be submitted
   * nor retired and the close terminalized (48-63 BOs kept). Submit and wait
   * first, as Mesa's agx_destroy_context does (agx_sync_all). */
  if(owner->Context) {
    owner->Context->flush(owner->Context,NULL,0);
    if(!AgxWin32AsahiContextRetire(owner->Context,INFINITE))
      return terminalize_device(Device,E_FAIL);
  }
  result=AdmissionUmdRuntimeDeviceDestroyKernelContext(&owner->Runtime,&destroyed);
  if(FAILED(result) || !destroyed)
    return terminalize_device(Device,FAILED(result)?result:E_FAIL);
  owner->KernelQuiesced=TRUE;
  if(owner->Context && !AgxWin32AsahiContextRetire(owner->Context,INFINITE))
    return terminalize_device(Device,E_FAIL);
  result=close_device(Device);
  if(*Device) return terminalize_device(Device,FAILED(result)?result:E_FAIL);
  *Consumed=TRUE;
  return result;
}

struct pipe_context *AgxD3d10WindowsContext(AGX_D3D10_WINDOWS_DEVICE *Device) {
  return Device != NULL && Device->Stage==AgxD3d10DeviceReady ? Device->Context : NULL;
}

BOOL AgxD3d10WindowsDiagnosticSwitch(const char *Name) {
  char value[8];
  DWORD length = Name ? GetEnvironmentVariableA(Name, value, sizeof(value)) : 0;
  return length == 1 && value[0] == '1';
}

BOOL AgxD3d10WindowsX8ViewEnabled(VOID) {
  static volatile LONG cached = -1;
  LONG value = InterlockedCompareExchange(&cached, -1, -1);
  if (value < 0) {
    char text[2];
    value = GetEnvironmentVariableA("APPLE_AGX_D3D_X8_VIEW", text, sizeof(text)) == 1 &&
            text[0] == '0' ? 0 : 1;
    InterlockedExchange(&cached, value);
  }
  return value != 0;
}

UINT AgxD3d10WindowsMsaaProbe(VOID) {
  static volatile LONG cached = -1;
  LONG value = InterlockedCompareExchange(&cached, -1, -1);
  if (value < 0) {
    char text[16];
    DWORD length = GetEnvironmentVariableA("APPLE_AGX_D3D_MSAA_CAPS", text, sizeof(text));
    value = length ? 0 : (LONG)AGX_D3D10_MSAA_DEFAULT;
    for (DWORD i = 0; length && length < sizeof(text) && i < length; ++i) {
      char c = text[i];
      int digit = c >= '0' && c <= '9' ? c - '0' :
                  c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                  c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      if (digit < 0) { value = 0; break; }
      value = ((value << 4) | digit) & 0xff;
    }
    if (length && value) value |= (LONG)AGX_D3D10_MSAA_TRACE;
    InterlockedExchange(&cached, value);
  }
  return (UINT)value;
}

/* EXP1288 measured the runtime's rule for multisample reporting (it is not
 * documented): it walks every cast family, typeless parent first, asks
 * sample counts 2..31, and refuses the device when a member answers levels
 * its typeless parent does not, or when a read-only member (one that can be
 * neither a render nor a depth target) answers MULTISAMPLE_RENDERTARGET.
 * The families below are the DXGI cast families (the runtime walked all
 * but the BC ones, which have no render member); Role says what a member
 * can be bound as. D3D-G10a: the same table decides which views a typeless
 * resource admits (AgxD3d10WindowsCastParent). */
enum AgxD3d10CastRole { AgxCastNone, AgxCastParent, AgxCastTarget,
                        AgxCastDepth, AgxCastReadOnly };
static DXGI_FORMAT AgxD3d10CastParent(DXGI_FORMAT Format, enum AgxD3d10CastRole *Role) {
  struct member { DXGI_FORMAT Format, Parent; enum AgxD3d10CastRole Role; };
  static const struct member members[] = {
#define P(f) {DXGI_FORMAT_##f, DXGI_FORMAT_##f, AgxCastParent}
#define T(f,p) {DXGI_FORMAT_##f, DXGI_FORMAT_##p, AgxCastTarget}
#define D(f,p) {DXGI_FORMAT_##f, DXGI_FORMAT_##p, AgxCastDepth}
#define R(f,p) {DXGI_FORMAT_##f, DXGI_FORMAT_##p, AgxCastReadOnly}
    P(R32G32B32A32_TYPELESS), T(R32G32B32A32_FLOAT,R32G32B32A32_TYPELESS),
    T(R32G32B32A32_UINT,R32G32B32A32_TYPELESS), T(R32G32B32A32_SINT,R32G32B32A32_TYPELESS),
    P(R32G32B32_TYPELESS), T(R32G32B32_FLOAT,R32G32B32_TYPELESS),
    T(R32G32B32_UINT,R32G32B32_TYPELESS), T(R32G32B32_SINT,R32G32B32_TYPELESS),
    P(R16G16B16A16_TYPELESS), T(R16G16B16A16_FLOAT,R16G16B16A16_TYPELESS),
    T(R16G16B16A16_UNORM,R16G16B16A16_TYPELESS), T(R16G16B16A16_UINT,R16G16B16A16_TYPELESS),
    T(R16G16B16A16_SNORM,R16G16B16A16_TYPELESS), T(R16G16B16A16_SINT,R16G16B16A16_TYPELESS),
    P(R32G32_TYPELESS), T(R32G32_FLOAT,R32G32_TYPELESS), T(R32G32_UINT,R32G32_TYPELESS),
    T(R32G32_SINT,R32G32_TYPELESS),
    P(R32G8X24_TYPELESS), D(D32_FLOAT_S8X24_UINT,R32G8X24_TYPELESS),
    R(R32_FLOAT_X8X24_TYPELESS,R32G8X24_TYPELESS), R(X32_TYPELESS_G8X24_UINT,R32G8X24_TYPELESS),
    P(R10G10B10A2_TYPELESS), T(R10G10B10A2_UNORM,R10G10B10A2_TYPELESS),
    T(R10G10B10A2_UINT,R10G10B10A2_TYPELESS),
    P(R8G8B8A8_TYPELESS), T(R8G8B8A8_UNORM,R8G8B8A8_TYPELESS),
    T(R8G8B8A8_UNORM_SRGB,R8G8B8A8_TYPELESS), T(R8G8B8A8_UINT,R8G8B8A8_TYPELESS),
    T(R8G8B8A8_SNORM,R8G8B8A8_TYPELESS), T(R8G8B8A8_SINT,R8G8B8A8_TYPELESS),
    P(R16G16_TYPELESS), T(R16G16_FLOAT,R16G16_TYPELESS), T(R16G16_UNORM,R16G16_TYPELESS),
    T(R16G16_UINT,R16G16_TYPELESS), T(R16G16_SNORM,R16G16_TYPELESS), T(R16G16_SINT,R16G16_TYPELESS),
    P(R32_TYPELESS), D(D32_FLOAT,R32_TYPELESS), T(R32_FLOAT,R32_TYPELESS),
    T(R32_UINT,R32_TYPELESS), T(R32_SINT,R32_TYPELESS),
    P(R24G8_TYPELESS), D(D24_UNORM_S8_UINT,R24G8_TYPELESS),
    R(R24_UNORM_X8_TYPELESS,R24G8_TYPELESS), R(X24_TYPELESS_G8_UINT,R24G8_TYPELESS),
    P(R8G8_TYPELESS), T(R8G8_UNORM,R8G8_TYPELESS), T(R8G8_UINT,R8G8_TYPELESS),
    T(R8G8_SNORM,R8G8_TYPELESS), T(R8G8_SINT,R8G8_TYPELESS),
    P(R16_TYPELESS), T(R16_FLOAT,R16_TYPELESS), D(D16_UNORM,R16_TYPELESS),
    T(R16_UNORM,R16_TYPELESS), T(R16_UINT,R16_TYPELESS), T(R16_SNORM,R16_TYPELESS),
    T(R16_SINT,R16_TYPELESS),
    P(R8_TYPELESS), T(R8_UNORM,R8_TYPELESS), T(R8_UINT,R8_TYPELESS), T(R8_SNORM,R8_TYPELESS),
    T(R8_SINT,R8_TYPELESS),
    P(BC1_TYPELESS), R(BC1_UNORM,BC1_TYPELESS), R(BC1_UNORM_SRGB,BC1_TYPELESS),
    P(BC2_TYPELESS), R(BC2_UNORM,BC2_TYPELESS), R(BC2_UNORM_SRGB,BC2_TYPELESS),
    P(BC3_TYPELESS), R(BC3_UNORM,BC3_TYPELESS), R(BC3_UNORM_SRGB,BC3_TYPELESS),
    P(BC4_TYPELESS), R(BC4_UNORM,BC4_TYPELESS), R(BC4_SNORM,BC4_TYPELESS),
    P(BC5_TYPELESS), R(BC5_UNORM,BC5_TYPELESS), R(BC5_SNORM,BC5_TYPELESS),
    /* D3D-H5: BC6H/BC7 (FL 11_0; AGX samples BPTC natively) */
    P(BC6H_TYPELESS), R(BC6H_UF16,BC6H_TYPELESS), R(BC6H_SF16,BC6H_TYPELESS),
    P(BC7_TYPELESS), R(BC7_UNORM,BC7_TYPELESS), R(BC7_UNORM_SRGB,BC7_TYPELESS),
    P(B8G8R8A8_TYPELESS), T(B8G8R8A8_UNORM,B8G8R8A8_TYPELESS),
    T(B8G8R8A8_UNORM_SRGB,B8G8R8A8_TYPELESS),
    P(B8G8R8X8_TYPELESS), T(B8G8R8X8_UNORM,B8G8R8X8_TYPELESS),
    T(B8G8R8X8_UNORM_SRGB,B8G8R8X8_TYPELESS),
#undef P
#undef T
#undef D
#undef R
  };
  for (UINT i = 0; i < sizeof(members) / sizeof(members[0]); ++i)
    if (members[i].Format == Format) { *Role = members[i].Role; return members[i].Parent; }
  *Role = AgxCastNone;
  return DXGI_FORMAT_UNKNOWN;
}

DXGI_FORMAT AgxD3d10WindowsCastParent(DXGI_FORMAT Format, UINT *ReadOnly) {
  enum AgxD3d10CastRole role;
  DXGI_FORMAT parent = AgxD3d10CastParent(Format, &role);
  if (ReadOnly) *ReadOnly = role == AgxCastReadOnly;
  return parent;
}

/* EXP1289 probe policies (APPLE_AGX_D3D_MSAA_CAPS; 0 = the EXP1284 answers):
 * 0x10 the BGRA8, BGRX8, D24S8 and D32S8 families; 0x20 also the RGBA8,
 * RGBA16, R32/D32 and R16/D16 families. A family answers 2x/4x for its
 * parent and every member. */
static BOOL AgxD3d10MsaaFamily(DXGI_FORMAT Parent, UINT Probe) {
  if (Probe & 0x30u) {
    if (Parent == DXGI_FORMAT_B8G8R8A8_TYPELESS || Parent == DXGI_FORMAT_B8G8R8X8_TYPELESS ||
        Parent == DXGI_FORMAT_R24G8_TYPELESS || Parent == DXGI_FORMAT_R32G8X24_TYPELESS)
      return TRUE;
  }
  if (Probe & 0x20u) {
    if (Parent == DXGI_FORMAT_R8G8B8A8_TYPELESS || Parent == DXGI_FORMAT_R16G16B16A16_TYPELESS ||
        Parent == DXGI_FORMAT_R32_TYPELESS || Parent == DXGI_FORMAT_R16_TYPELESS)
      return TRUE;
  }
  return FALSE;
}

/* EXP1289: a read-only member answering levels was refused as well (its
 * caps had no MULTISAMPLE_RENDERTARGET), so read-only members answer none;
 * the parent, render and depth members answer the family's levels. The
 * rule the six EXP1285-EXP1289 refusals agree with: levels need
 * MULTISAMPLE_RENDERTARGET on a typed format, which a read-only member may
 * not answer, and a member may not answer more than its typeless parent. */
BOOL AgxD3d10WindowsMsaaFormat(DXGI_FORMAT Format, UINT Probe) {
  enum AgxD3d10CastRole role;
  DXGI_FORMAT parent = AgxD3d10CastParent(Format, &role);
  return role != AgxCastNone && role != AgxCastReadOnly &&
         AgxD3d10MsaaFamily(parent, Probe);
}

BOOL AgxD3d10WindowsMsaaRenderTarget(DXGI_FORMAT Format, UINT Probe) {
  enum AgxD3d10CastRole role;
  DXGI_FORMAT parent = AgxD3d10CastParent(Format, &role);
  /* EXP1288: typeless parents with the bit passed (R16G16B16A16, R32G8X24);
   * a read-only member with it was refused. */
  return role != AgxCastNone && role != AgxCastReadOnly &&
         AgxD3d10MsaaFamily(parent, Probe);
}

/* A colour member that answers 2x/4x can also be read per sample (ld2dms on
 * a Texture2DMS view), so it answers MULTISAMPLE_LOAD: an engine with its own
 * resolve shader asks for it. Not the typeless parents (BGRA8, which always
 * had the bit on its members only, passes the runtime's walk) and not the
 * depth and read-only members: how the runtime takes the bit there is not
 * measured. */
BOOL AgxD3d10WindowsMsaaLoad(DXGI_FORMAT Format, UINT Probe) {
  enum AgxD3d10CastRole role;
  DXGI_FORMAT parent = AgxD3d10CastParent(Format, &role);
  return !(Probe & AGX_D3D10_MSAA_NO_LOAD) && role == AgxCastTarget &&
         AgxD3d10MsaaFamily(parent, Probe);
}

VOID AgxD3d10WindowsMsaaReceipt(UINT Kind, UINT Format, UINT SampleCount,
                                UINT Answer) {
  UINT values[4]={Kind,Format,SampleCount,Answer};
  AgxD3d10WindowsDiagnostic("measure-msaa-check",S_OK,values,4u);
}

BOOL AgxD3d10WindowsIdentity(AGX_D3D10_WINDOWS_DEVICE *Device,
                             ULONGLONG *OwnerCookie,
                             ULONG *DeviceGeneration) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady ||
     !OwnerCookie || !DeviceGeneration || !Device->Runtime.OwnerCookie ||
     !Device->Runtime.Win32Generation) return FALSE;
  *OwnerCookie=Device->Runtime.OwnerCookie;
  *DeviceGeneration=Device->Runtime.Win32Generation;
  return TRUE;
}

HRESULT AgxD3d10WindowsFlushStatus(AGX_D3D10_WINDOWS_DEVICE *Device) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady) return E_INVALIDARG;
  AgxD3d10WindowsDiagnosticState(Device,"flush-state");
  ADMISSION_UMD_ASAHI_BATCH *batch=
      (ADMISSION_UMD_ASAHI_BATCH *)Device->Runtime.NativeBatchTransaction;
  if(batch && (FAILED(batch->Submission.RenderStatus) ||
               FAILED(batch->Submission.PostStatus)))
    return FAILED(batch->Submission.PostStatus)?batch->Submission.PostStatus:
        batch->Submission.RenderStatus;
  if(!Device->Backend.Failed && !Device->Runtime.DrawTerminal) return S_OK;
  if (FAILED(Device->Runtime.GpuvaFailure) &&
      !(Device->Runtime.DrawTerminal && Device->Runtime.GpuvaFailure == E_OUTOFMEMORY))
    return Device->Runtime.GpuvaFailure;
  if (Device->Runtime.DrawTerminal && Device->Runtime.LastScreenError == E_OUTOFMEMORY)
    return E_FAIL;
  return FAILED(Device->Runtime.LastScreenError)?
      Device->Runtime.LastScreenError:E_FAIL;
}

HRESULT AgxD3d10WindowsFlushDeferredResources(AGX_D3D10_WINDOWS_DEVICE *Device) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady) return E_INVALIDARG;
  /* Flush must release eligible shared resources even with no new commands.
   * A registered native BO still owns source/submission references: collection
   * leaves it pending, and only fully retired resources reach this queue. */
  (void)collect_presentations(Device);
#ifdef APPLE_AGX_GPUVA_WINSYS
  AdmissionUmdGpuvaRetryUploads(&Device->Runtime);
#endif
  if(!AdmissionUmdRetirementDrain(&Device->Runtime.Retirement))
    return FAILED(Device->Runtime.LastRetirementError) ?
        Device->Runtime.LastRetirementError : E_FAIL;
  return S_OK;
}

/* EXP1083 receipt-only: why a flush-retire failed (EXP1082: DWM ResourceMap
 * returned ERROR_BUSY): step 1 context retirement, 2 presentation collection;
 * timeout, result, screen error, draw terminal, pending presentations, then
 * AgxWin32AsahiContextRetireDiagnostic. The first 16 per process. */
static void flush_retire_receipt(AGX_D3D10_WINDOWS_DEVICE *Device,UINT step,
                                 DWORD timeout,HRESULT result) {
  static volatile LONG reported;
  if(InterlockedIncrement(&reported)>16) return;
  APPLE_AGX_U32 state[12];
  AgxWin32AsahiContextRetireDiagnostic(Device->Context,state);
  UINT values[18]={step,(UINT)timeout,(UINT)result,
      (UINT)Device->Runtime.LastScreenError,(UINT)Device->Runtime.DrawTerminal,
      (UINT)(Device->PendingPresentations!=NULL)};
  for(UINT i=0;i<12u;++i) values[6u+i]=state[i];
  AdmissionUmdDiagnostic("reject-flush-retire",result,values,ARRAYSIZE(values));
}

static HRESULT flush_retire(AGX_D3D10_WINDOWS_DEVICE *Device,DWORD timeout) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Device->Context)
    return E_INVALIDARG;
  Device->Context->flush(Device->Context,NULL,0);
  HRESULT result=AgxD3d10WindowsFlushStatus(Device);
  if(FAILED(result)) return result;
  if(!AgxWin32AsahiContextRetire(Device->Context,timeout)) {
    result=FAILED(Device->Runtime.LastScreenError)?
        Device->Runtime.LastScreenError:HRESULT_FROM_WIN32(ERROR_BUSY);
    flush_retire_receipt(Device,1u,timeout,result);
    /* Only an unsignalled fence in a zero-time poll is a nonblocking retry.
     * Preserve real errors and keep all submission holds until completion. */
    if(timeout==0 && result==HRESULT_FROM_WIN32(ERROR_TIMEOUT))
      return DXGI_DDI_ERR_WASSTILLDRAWING;
    return result;
  }
  if(!collect_presentations(Device)) {
    flush_retire_receipt(Device,2u,timeout,HRESULT_FROM_WIN32(ERROR_BUSY));
    return timeout==0 ? DXGI_DDI_ERR_WASSTILLDRAWING : HRESULT_FROM_WIN32(ERROR_BUSY);
  }
  return S_OK;
}
HRESULT AgxD3d10WindowsFlushRetire(AGX_D3D10_WINDOWS_DEVICE *Device) {
  return flush_retire(Device,INFINITE);
}
HRESULT AgxD3d10WindowsTryFlushRetire(AGX_D3D10_WINDOWS_DEVICE *Device) {
  return flush_retire(Device,0);
}
HRESULT AgxD3d10WindowsTryMapReady(AGX_D3D10_WINDOWS_DEVICE *Device,
    struct pipe_resource *Resource) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Resource) return E_INVALIDARG;
#ifdef APPLE_AGX_GPUVA_WINSYS
  const unsigned token=AgxWin32AsahiResourceBoHandle(Resource);
  Device->Runtime.CopyBusy=FALSE;
  Device->Runtime.CopyNoWait=TRUE;
  const int ready=!token || AdmissionUmdGpuvaPrepareCpuMap(&Device->Runtime,token);
  Device->Runtime.CopyNoWait=FALSE;
  if(ready || !Device->Runtime.CopyBusy || Device->Runtime.DrawTerminal) return S_OK;
  /* The slot keeps its pending result; the application asks again. */
  Device->Runtime.CopyBusy=FALSE;
  Device->Runtime.GpuvaFailure=S_OK;
  return DXGI_DDI_ERR_WASSTILLDRAWING;
#else
  return S_OK;
#endif
}

HRESULT AgxD3d10WindowsQuerySignal(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG *Fence) {
  APPLE_AGX_U32 token=0;
  if(Fence) *Fence=0;
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Fence) return E_INVALIDARG;
  HRESULT result=AdmissionUmdScreenSignalQueryFence(&Device->Runtime,OwnerCookie,
      DeviceGeneration,Issue,&token);
  if(SUCCEEDED(result)) *Fence=token;
  return result;
}
HRESULT AgxD3d10WindowsQueryPoll(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG Fence,
    BOOL *Completed) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady) return E_INVALIDARG;
  return AdmissionUmdScreenPollQueryFence(&Device->Runtime,OwnerCookie,
      DeviceGeneration,Issue,Fence,Completed);
}
HRESULT AgxD3d10WindowsQueryConsume(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG Fence) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady) return E_INVALIDARG;
  return AdmissionUmdScreenConsumeQueryFence(&Device->Runtime,OwnerCookie,
      DeviceGeneration,Issue,Fence);
}
HRESULT AgxD3d10WindowsQueryDetach(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG Fence) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady) return E_INVALIDARG;
  return AdmissionUmdScreenDetachQueryFence(&Device->Runtime,OwnerCookie,
      DeviceGeneration,Issue,Fence);
}
HRESULT AgxD3d10WindowsQueryCollect(AGX_D3D10_WINDOWS_DEVICE *Device) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady) return E_INVALIDARG;
  return AdmissionUmdScreenCollectDetachedQueryFences(&Device->Runtime);
}

BOOL AgxD3d10WindowsPlanarFormat(DXGI_FORMAT Format) {
  UINT fourCc;
  return AdmissionUmdPlanarStorage((UINT)Format,&fourCc)!=0u;
}

BOOL AgxD3d10WindowsPlanarShareable(AGX_D3D10_WINDOWS_DEVICE *Device,
    DXGI_FORMAT Format,UINT Width,UINT Height) {
  /* the two size rules of AdmissionUmdCreateResource and AdmissionUmdOpenResource */
  ADMISSION_ALLOCATION_DESCRIPTION description;
  return Device && AdmissionUmdPlanarDescribe((UINT)Format,Width,Height,&description) &&
      AdmissionPresentationSizeCheck(description.Width,description.Height,description.Size,
          AdmissionUmdPresentationClassMaximumBytes(&Device->Runtime))==
          ADMISSION_PRESENTATION_SIZE_OK;
}

DXGI_FORMAT AgxD3d10WindowsPlanarOpened(const D3D10DDIARG_OPENRESOURCE *OpenResource) {
  if(!OpenResource || !OpenResource->pPrivateDriverData ||
     OpenResource->PrivateDriverDataSize!=sizeof(ADMISSION_PRESENT_RESOURCE_DATA))
    return DXGI_FORMAT_UNKNOWN;
  const DXGI_FORMAT format=(DXGI_FORMAT)((const ADMISSION_PRESENT_RESOURCE_DATA *)
      OpenResource->pPrivateDriverData)->Format;
  return AgxD3d10WindowsPlanarFormat(format)?format:DXGI_FORMAT_UNKNOWN;
}

static HRESULT presentation_open(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,BOOL planar,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource) {
  if((AgxD3d10WindowsPlanarOpened(OpenResource)!=DXGI_FORMAT_UNKNOWN)!=(planar!=FALSE))
    return E_INVALIDARG;
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !OpenResource ||
     !Resource || *Resource || !RuntimeResource.handle) return E_INVALIDARG;
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record=
      (AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *)HeapAlloc(
          GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*record));
  if(!record) return E_OUTOFMEMORY;
  D3D10DDI_HDEVICE deviceHandle={0};
  D3D10DDI_HRESOURCE resourceHandle={0};
  deviceHandle.pDrvPrivate=&Device->Runtime;
  resourceHandle.pDrvPrivate=&record->Resource;
  AdmissionUmdOpenResource(deviceHandle,OpenResource,resourceHandle,RuntimeResource);
  if(record->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
     !record->Resource.Retirement) {
    HeapFree(GetProcessHeap(),0,record);
    return FAILED(Device->Runtime.LastScreenError)?
        Device->Runtime.LastScreenError:E_INVALIDARG;
  }
  HRESULT result=planar?attach_presentation_planes(Device,record):
      attach_presentation_render_resource(Device,record,TRUE);
  AdmissionUmdDiagnostic("presentation-import",result,NULL,0u);
  if(FAILED(result)) {
    AdmissionUmdDestroyResource(deviceHandle,resourceHandle);
    HeapFree(GetProcessHeap(),0,record);return result;
  }
  record->Device=Device;*Resource=record;return S_OK;
}

HRESULT AgxD3d10WindowsPresentationOpen(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource) {
  return presentation_open(Device,OpenResource,RuntimeResource,FALSE,Resource);
}

HRESULT AgxD3d10WindowsPlanarOpen(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource) {
  return presentation_open(Device,OpenResource,RuntimeResource,TRUE,Resource);
}

HRESULT AgxD3d10WindowsPlanarCreate(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !CreateResource ||
     !Resource || *Resource || !RuntimeResource.handle ||
     !AgxD3d10WindowsPlanarFormat(CreateResource->Format)) return E_INVALIDARG;
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record=
      (AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *)HeapAlloc(
          GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*record));
  if(!record) return E_OUTOFMEMORY;
  D3D10DDI_HDEVICE deviceHandle={0};D3D10DDI_HRESOURCE resourceHandle={0};
  deviceHandle.pDrvPrivate=&Device->Runtime;resourceHandle.pDrvPrivate=&record->Resource;
  /* never scanned out: it leaves the reserve for flips alone (D1) */
  AdmissionUmdCreateResourceWithMetadata(deviceHandle,CreateResource,resourceHandle,
      RuntimeResource,ADMISSION_PRESENT_RESOURCE_POOL,0u);
  if(record->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
     !record->Resource.Retirement) {
    HeapFree(GetProcessHeap(),0,record);
    return FAILED(Device->Runtime.LastScreenError)?
        Device->Runtime.LastScreenError:E_INVALIDARG;
  }
  HRESULT result=attach_presentation_planes(Device,record);
  AdmissionUmdDiagnostic("presentation-import",result,NULL,0u);
  if(FAILED(result)) {
    AdmissionUmdDestroyResource(deviceHandle,resourceHandle);
    HeapFree(GetProcessHeap(),0,record);return result;
  }
  record->Device=Device;*Resource=record;return S_OK;
}

struct pipe_resource *AgxD3d10WindowsPlanarPlane(
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource,UINT Plane) {
  if(!Resource || !Resource->Chroma || Plane>1u) return NULL;
  return Plane?Resource->Chroma:Resource->RenderResource;
}

HRESULT AgxD3d10WindowsPresentationCreate(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource) {
  AdmissionUmdDiagnostic("g4-create-resource-enter",S_OK,NULL,0u);
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !CreateResource ||
     !Resource || *Resource || !RuntimeResource.handle ||
     AgxD3d10WindowsPlanarFormat(CreateResource->Format)) {
    AdmissionUmdDiagnostic("g4-create-resource-exit",E_INVALIDARG,NULL,0u);
    return E_INVALIDARG;
  }
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record=
      (AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *)HeapAlloc(
          GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*record));
  if(!record) {
    AdmissionUmdDiagnostic("g4-create-resource-exit",E_OUTOFMEMORY,NULL,0u);
    return E_OUTOFMEMORY;
  }
  D3D11DDIARG_CREATERESOURCE create={0};
  create.pMipInfoList=CreateResource->pMipInfoList;
  create.pInitialDataUP=CreateResource->pInitialDataUP;
  create.ResourceDimension=CreateResource->ResourceDimension;
  create.Usage=CreateResource->Usage;create.BindFlags=CreateResource->BindFlags;
  create.MapFlags=CreateResource->MapFlags;create.MiscFlags=CreateResource->MiscFlags;
  create.Format=presentation_storage_format(CreateResource);create.SampleDesc=CreateResource->SampleDesc;
  create.MipLevels=CreateResource->MipLevels;create.ArraySize=CreateResource->ArraySize;
  create.pPrimaryDesc=CreateResource->pPrimaryDesc;
  /* A multisampled, 10-bit or half-float back buffer gets its own texture and a
   * single-sampled 8-bit presentation allocation (D3D12's C66 and C40). A
   * refused one is refused with the reject-primary receipt as before. */
  enum pipe_format privateFormat=PIPE_FORMAT_NONE;
  if(CreateResource->pMipInfoList &&
     presentation_private_format(CreateResource,&privateFormat)) {
    struct pipe_resource templ={};
    const UINT width=CreateResource->pMipInfoList[0].TexelWidth;
    const UINT height=CreateResource->pMipInfoList[0].TexelHeight;
    templ.target=PIPE_TEXTURE_2D;templ.format=privateFormat;
    templ.width0=width;templ.height0=(uint16_t)height;
    templ.depth0=1;templ.array_size=1;
    templ.nr_samples=templ.nr_storage_samples=
        (uint8_t)CreateResource->SampleDesc.Count;
    templ.usage=PIPE_USAGE_DEFAULT;
    templ.bind=presentation_private_bind(CreateResource);
    if(width && height && width<=ADMISSION_PRESENTATION_MAX_EXTENT &&
       height<=ADMISSION_PRESENTATION_MAX_EXTENT)
      record->Private=Device->Screen->resource_create(Device->Screen,&templ);
    UINT values[7]={(UINT)CreateResource->Format,CreateResource->SampleDesc.Count,
        width,height,CreateResource->BindFlags,CreateResource->MiscFlags,
        CreateResource->pPrimaryDesc?1u:0u};
    const HRESULT made=record->Private?S_OK:E_OUTOFMEMORY;
    AdmissionUmdDiagnostic(CreateResource->SampleDesc.Count>1u?
        "measure-msaa-presentation":"measure-wide-presentation",made,values,ARRAYSIZE(values));
    if(FAILED(made)) { HeapFree(GetProcessHeap(),0,record);return made; }
    create.SampleDesc.Count=1u;
    /* BGRA8: the storage the display scans out in every mode, so that a
     * primary is also visible when it is flipped to directly. */
    create.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  }
  create.BindFlags=presentation_bind_flags(CreateResource);
  D3D10DDI_HDEVICE deviceHandle={0};D3D10DDI_HRESOURCE resourceHandle={0};
  deviceHandle.pDrvPrivate=&Device->Runtime;resourceHandle.pDrvPrivate=&record->Resource;
  AdmissionUmdCreateResourceWithMetadata(deviceHandle,&create,resourceHandle,RuntimeResource,
      (record->Private?ADMISSION_PRESENT_RESOURCE_CONVERTED:0u)|
      (record->Private && record->Private->format==PIPE_FORMAT_R16G16B16A16_FLOAT?
          ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED:0u),0u);
  if(record->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
     !record->Resource.Retirement) {
    if(record->Private) AgxWin32AsahiResourceRelease(&record->Private);
    HeapFree(GetProcessHeap(),0,record);
    AdmissionUmdDiagnostic("g4-create-resource-exit",E_INVALIDARG,NULL,0u);
    return E_INVALIDARG;
  }
  /* A shared texture may be drawn by another device before this one draws it.
   * A back buffer is drawn by its own device only: nothing to load. */
  HRESULT result=attach_presentation_render_resource(Device,record,
      !(create.BindFlags & D3D10_DDI_BIND_PRESENT) && !create.pPrimaryDesc);
  AdmissionUmdDiagnostic("presentation-import",result,NULL,0u);
  if(FAILED(result)) {
    AdmissionUmdDiagnostic("g4-create-resource-exit",result,NULL,0u);
    if(record->Private) AgxWin32AsahiResourceRelease(&record->Private);
    AdmissionUmdDestroyResource(deviceHandle,resourceHandle);
    HeapFree(GetProcessHeap(),0,record);return result;
  }
  record->Device=Device;*Resource=record;
  AdmissionUmdDiagnostic("g4-create-resource-exit",S_OK,NULL,0u);
  return S_OK;
}

HRESULT AgxD3d10WindowsPresentationDestroy(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource) {
  if(!Device || !Resource || !*Resource || (*Resource)->Device!=Device ||
     Device->Stage<AgxD3d10DeviceRuntimeReady ||
     Device->Stage>=AgxD3d10DeviceRuntimeReleased) return E_INVALIDARG;
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *record=*Resource;
#ifdef APPLE_AGX_GPUVA_WINSYS
  /* GDI-2: any of them can be a side of a queued copy (their identities
   * rotate); after the wait none is. */
  if(Device->BltPresented) {
    (void)AdmissionUmdPresentsEnd(&Device->Runtime,Device->Runtime.KernelContext);
    Device->BltPresented=FALSE;
  }
#endif
  {
    /* EXP2360: the runtime's DestroyResource of a presentation resource
     * (the moment it is released, before the deferred native collection):
     * {kernel allocation, UMD device pointer low/high, hRTDevice low,
     * KernelContext low}. */
    UINT values[5]={(UINT)record->Resource.KernelAllocation,
        (UINT)(ULONG_PTR)&Device->Runtime,
        (UINT)(((ULONG_PTR)&Device->Runtime>>16)>>16),
        (UINT)(ULONG_PTR)Device->Runtime.RuntimeDevice.handle,
        (UINT)(ULONG_PTR)Device->Runtime.KernelContext};
    AdmissionUmdDiagnostic("measure-presentation-destroy",S_OK,values,5u);
  }
  if(record->Private)
    AgxWin32AsahiResourceRelease(&record->Private);
  if(record->Chroma)
    AgxWin32AsahiResourceRelease(&record->Chroma);
  if(record->RenderResource) {
    AgxWin32AsahiResourceRelease(&record->RenderResource);
  }
  /* EXP975: hRTResource is freed when the runtime's DestroyResource returns.
   * Submit immediate-context work that may still name the resource, then
   * release the runtime-owned KM resource now; only the native slot
   * bookkeeping below may stay deferred. */
  if(Device->Stage==AgxD3d10DeviceReady && Device->Context)
    Device->Context->flush(Device->Context,NULL,0);
  {
    D3D10DDI_HDEVICE deviceHandle={0};D3D10DDI_HRESOURCE resourceHandle={0};
    deviceHandle.pDrvPrivate=&Device->Runtime;
    resourceHandle.pDrvPrivate=&record->Resource;
    HRESULT released=AdmissionUmdReleaseRuntimeResource(deviceHandle,resourceHandle);
    if(FAILED(released)) AdmissionUmdSetError(&Device->Runtime,released);
  }
  record->Next=Device->PendingPresentations;
  Device->PendingPresentations=record;*Resource=NULL;
  (void)collect_presentations(Device);
  return S_OK;
}

HRESULT AgxD3d10WindowsPresentationSubmit(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource,
    PVOID DxgiContext) {
  return AgxD3d10WindowsPresentationSubmitSurfaces(Device,&Resource,1u,DxgiContext);
}

/* The flush every native present performs before its present callback: one
 * flush covers the rendering of all Resources, then each surface's pending
 * direct map is published. Receipts are the present path's (EXP898/EXP899);
 * on a failed context flush the caller ends with E_FAIL. */
static HRESULT flush_for_present(AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *const *Resources,UINT Count) {
  InterlockedIncrement(&AgxD3d10Presents);
  InterlockedIncrement(&AgxD3d10DdiWindowPresents);
  for(UINT i=0;i<Count;++i)
    if(Resources[i]->Private) presentation_resolve(Device->Context,Resources[i]);
  APPLE_AGX_U32 before[16],after[16],bindings[16];
  AgxWin32AsahiContextDiagnostic(Device->Context,before,bindings);
  int flushed=AgxWin32AsahiContextFlushForPresent(Device->Context);
  AgxWin32AsahiContextDiagnostic(Device->Context,after,bindings);
  UINT contextState[12]={before[0],before[1],before[2],before[3],
      after[0],after[1],after[2],after[3],
      (UINT)Device->Runtime.LastScreenError,(UINT)Device->Runtime.DrawTerminal,
      (UINT)(uintptr_t)Device->Context,
      (UINT)((uint64_t)(uintptr_t)Device->Context>>32)};
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeContextFlush,
      flushed?S_OK:E_FAIL,contextState,ARRAYSIZE(contextState));
  if(!flushed) return E_FAIL;
  HRESULT result=AgxD3d10WindowsFlushStatus(Device);
  ADMISSION_UMD_ASAHI_BATCH *activeBatch=
      (ADMISSION_UMD_ASAHI_BATCH *)Device->Runtime.NativeBatchTransaction;
  UINT flushState[6]={after[0],after[1],after[2],after[3],
      activeBatch?(UINT)activeBatch->Submission.RenderStatus:0u,
      activeBatch?(UINT)activeBatch->Submission.PostStatus:0u};
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeFlushStatus,
      result,flushState,ARRAYSIZE(flushState));
#ifdef APPLE_AGX_GPUVA_WINSYS
  for(UINT i=0;SUCCEEDED(result) && i<Count;++i)
    if(Resources[i]->RenderBuffer.Transport.Token &&
       !AdmissionUmdGpuvaPublishDirectMap(&Device->Runtime,
                                          Resources[i]->RenderBuffer.Transport.Token))
      result=E_FAIL;
#else
  (void)Resources;(void)Count;
#endif
  return result;
}

/* DXGI_DDI_ARG_PRESENT1: with several surfaces (no destination) every one
 * becomes visible, and only the last source is passed to pfnPresentCb. One
 * flush covers their rendering; each surface's pending CPU writes are
 * published before the present. */
HRESULT AgxD3d10WindowsPresentationSubmitSurfaces(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *const *Resources,
    UINT Count, PVOID DxgiContext) {
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeSubmitEntry,S_OK,NULL,0u);
  AdmissionUmdDiagnostic("g4-present-enter",S_OK,NULL,0u);
  BOOL valid=Device && Device->Stage==AgxD3d10DeviceReady && Resources && Count;
  for(UINT i=0;valid && i<Count;++i)
    valid=Resources[i] && Resources[i]->Device==Device &&
          Resources[i]->Resource.Magic==ADMISSION_UMD_RESOURCE_MAGIC;
  if(!valid) {
    AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeSubmitReturn,E_INVALIDARG,NULL,0u);
    AdmissionUmdDiagnostic("g4-present-exit",E_INVALIDARG,NULL,0u);
    return E_INVALIDARG;
  }
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource=Resources[Count-1u];
  HRESULT result=flush_for_present(Device,Resources,Count);
  if(SUCCEEDED(result))
    result=AdmissionUmdSubmitPresent(&Device->Runtime,&Resource->Resource,NULL,DxgiContext);
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeSubmitReturn,result,NULL,0u);
  AdmissionUmdDiagnostic("g4-present-exit",result,NULL,0u);
  return result;
}

BOOL AgxD3d10WindowsKernelGdiAccel(AGX_D3D10_WINDOWS_DEVICE *Device) {
  return Device && Device->Stage==AgxD3d10DeviceReady && Device->Adapter &&
      (Device->Adapter->Runtime.DeviceInfo.Features & AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL)!=0u;
}

/* GDI-2 (DXGI_DDI_ARG_PRESENT.hDstResource): the driver submits what is
 * rendered and names both kernel handles; dxgkrnl clips, copies on this
 * context behind the rendering and tells the compositor. */
HRESULT AgxD3d10WindowsPresentationSubmitTo(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Destination,
    PVOID DxgiContext) {
  HRESULT result=E_INVALIDARG;
  if(AgxD3d10WindowsKernelGdiAccel(Device) && Resource && Destination &&
     Resource!=Destination && Resource->Device==Device && Destination->Device==Device &&
     Resource->Resource.Magic==ADMISSION_UMD_RESOURCE_MAGIC &&
     Destination->Resource.Magic==ADMISSION_UMD_RESOURCE_MAGIC &&
     Destination->Resource.KernelAllocation) {
    result=flush_for_present(Device,&Resource,1u);
#ifdef APPLE_AGX_GPUVA_WINSYS
    if(SUCCEEDED(result) &&
       !AdmissionUmdGpuvaPresentDestination(&Device->Runtime,
                                            Destination->RenderBuffer.Transport.Token))
      result=E_FAIL;
#endif
    if(SUCCEEDED(result)) {
      Device->BltPresented=TRUE;
      result=AdmissionUmdSubmitPresent(&Device->Runtime,&Resource->Resource,
                                       &Destination->Resource,DxgiContext);
    }
  }
  UINT values[2]={Resource?(UINT)Resource->Resource.KernelAllocation:0u,
      Destination?(UINT)Destination->Resource.KernelAllocation:0u};
  AdmissionUmdDiagnostic("measure-present-destination",result,values,ARRAYSIZE(values));
  return result;
}
/* S2: the kernel's answer to "two overlay planes" is
 * AGX_WIN32_DEVICE_FEATURE_MPO_TWO_PLANES in the adapter private data
 * (DXGKQAITYPE_UMDRIVERPRIVATE, read at OpenAdapter): the KMD sets it only
 * while Wom1MpoTwoPlanes is effective (lifecycle.c,
 * AdmissionScanoutMpoEffective). Two planes only on VidPnSource 0, the only
 * source the KMD accepts. The bit is receipted once per adapter. */
BOOL AgxD3d10WindowsKernelMpoTwoPlanes(AGX_D3D10_WINDOWS_DEVICE *Device,
                                       UINT VidPnSourceId) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Device->Adapter) return FALSE;
  AGX_D3D10_WINDOWS_ADAPTER *adapter=Device->Adapter;
  const UINT features=adapter->Runtime.DeviceInfo.Features;
  const BOOL two=AgxDxgiMpoFeatureTwoPlanes(features,VidPnSourceId) ? TRUE : FALSE;
  /* S2-1b: once per adapter whatever the bit {Features, two-plane answer,
   * VidPnSourceId}, so "never asked" and "bit clear" are told apart. */
  if(InterlockedCompareExchange(&adapter->MpoReceipt,1,0)==0) {
    UINT values[3]={features,(UINT)two,VidPnSourceId};
    AdmissionUmdDiagnostic("measure-dxgi-mpo-feature",S_OK,values,ARRAYSIZE(values));
  }
  return two;
}
/* STRETCH-1: AGX_WIN32_DEVICE_FEATURE_MPO_STRETCH from the same adapter
 * private data; meaningful only with the two-plane bit (VidPnSource 0). */
BOOL AgxD3d10WindowsKernelMpoStretch(AGX_D3D10_WINDOWS_DEVICE *Device,
                                     UINT VidPnSourceId) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Device->Adapter) return FALSE;
  return AgxDxgiMpoFeatureStretch(Device->Adapter->Runtime.DeviceInfo.Features,
                                  VidPnSourceId) ? TRUE : FALSE;
}

/* S2: PresentMultiplaneOverlay(1) after AgxDxgiMpoCheckPlanes: the flush of
 * every native present, then one pfnPresentMultiplaneOverlayCb (the
 * callback of IS_DXGI_MULTIPLANE_OVERLAY_FUNCTIONS interfaces, which
 * includes D3DWDDM2_0; pfnPresentMultiplaneOverlay1Cb needs
 * IS_DXGI1_6_BASE_FUNCTIONS, WDDM 2.2) with one allocation per plane in the
 * DDI's plane order. */
HRESULT AgxD3d10WindowsPresentationSubmitPlanes(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *const *Resources,
    const AGX_DXGI_MPO_PLANE *Planes, UINT Count, PVOID DxgiContext) {
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeSubmitEntry,S_OK,NULL,0u);
  BOOL valid=Device && Device->Stage==AgxD3d10DeviceReady && Resources && Planes &&
      AgxDxgiMpoCheckPlanes(Planes,Count)==AgxDxgiMpoPlanesOk;
  /* DP-1: an enabled plane needs this device's presentation resource; a
   * disabled plane has none (NULL) and is passed with allocation 0. */
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *shown[AGX_DXGI_MPO_PLANES]={NULL,NULL};
  UINT shownCount=0u;
  for(UINT i=0;valid && i<Count;++i) {
    if(!Planes[i].Enabled) { valid=Resources[i]==NULL; continue; }
    valid=Resources[i] && Resources[i]->Device==Device &&
          Resources[i]->Resource.Magic==ADMISSION_UMD_RESOURCE_MAGIC &&
          Resources[i]->Resource.KernelAllocation!=0u;
    if(valid) shown[shownCount++]=Resources[i];
  }
  if(valid)
    valid=Device->Runtime.DxgiCallbacks &&
          Device->Runtime.DxgiCallbacks->pfnPresentMultiplaneOverlayCb &&
          Device->Runtime.KernelContext;
  if(!valid) {
    AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeSubmitReturn,E_INVALIDARG,NULL,0u);
    AdmissionUmdDiagnostic("reject-dxgi-mpo-submit",E_INVALIDARG,&Count,1u);
    return E_INVALIDARG;
  }
  HRESULT result=flush_for_present(Device,shown,shownCount);
  D3DKMT_HANDLE allocations[AGX_DXGI_MPO_PLANES]={0u,0u};
  for(UINT i=0;i<Count;++i)
    allocations[i]=Planes[i].Enabled?Resources[i]->Resource.KernelAllocation:0u;
  UINT values[4]={Count,(UINT)allocations[0],Count>1u?(UINT)allocations[1]:0u,0u};
  if(SUCCEEDED(result)) {
    DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY *present=
        (DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY *)HeapAlloc(GetProcessHeap(),0,
            sizeof(DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY));
    if(!present) {
      result=E_OUTOFMEMORY;
    } else {
      AgxDxgiMpoFillPresentCb(present,DxgiContext,Device->Runtime.KernelContext,
                              allocations,Planes,Count);
      AdmissionUmdPresentMeasure(AdmissionUmdMeasurePresentCallbackEnter,S_OK,NULL,0u);
      result=Device->Runtime.DxgiCallbacks->pfnPresentMultiplaneOverlayCb(
          Device->Runtime.RuntimeDevice.handle,present);
      AdmissionUmdPresentMeasure(AdmissionUmdMeasurePresentCallbackReturn,result,
                                 values,ARRAYSIZE(values));
      HeapFree(GetProcessHeap(),0,present);
    }
  }
  values[3]=(UINT)result;
  /* EXP2360: + the presenting UMD device {pointer low/high, hRTDevice low,
   * KernelContext low}, compared with the SetDisplayMode row's device. */
  UINT rowValues[8]={values[0],values[1],values[2],values[3],
      (UINT)(ULONG_PTR)&Device->Runtime,
      (UINT)(((ULONG_PTR)&Device->Runtime>>16)>>16),
      (UINT)(ULONG_PTR)Device->Runtime.RuntimeDevice.handle,
      (UINT)(ULONG_PTR)Device->Runtime.KernelContext};
  /* EXP2356: "measure-" so DWM's refusals-only session trace keeps it. */
  AdmissionUmdDiagnostic("measure-mpo-present-callback",result,rowValues,ARRAYSIZE(rowValues));
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureNativeSubmitReturn,result,NULL,0u);
  return result;
}

HRESULT AgxD3d10WindowsPresentationSetDisplayMode(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource) {
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Resource ||
     Resource->Device!=Device ||
     Resource->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC)
    return E_INVALIDARG;
  DXGI_DDI_ARG_SETDISPLAYMODE args={0};
  args.hDevice=(DXGI_DDI_HDEVICE)(UINT_PTR)&Device->Runtime;
  args.hResource=(DXGI_DDI_HRESOURCE)(UINT_PTR)&Resource->Resource;
  return AdmissionUmdSetDisplayMode(&args);
}

struct pipe_resource *AgxD3d10WindowsPresentationPipeResource(
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource) {
  return Resource ? presentation_rendered(Resource) : NULL;
}

BOOL AgxD3d10WindowsPresentationMultisampled(
    const AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource) {
  return Resource && Resource->Private && Resource->Private->nr_samples>1;
}

int AgxD3d10WindowsClearRenderTargetRect(
    struct pipe_context *Pipe, struct pipe_surface *Surface,
    const union pipe_color_union *Color, UINT X, UINT Y, UINT Width,
    UINT Height) {
  return AgxWin32AsahiClearRenderTargetRect(Pipe,Surface,Color,X,Y,Width,Height);
}

int AgxD3d10WindowsClearDepthRect(
    struct pipe_context *Pipe, struct pipe_surface *Surface, double Depth,
    UINT X, UINT Y, UINT Width, UINT Height) {
  return AgxWin32AsahiClearDepthStencilRect(Pipe,Surface,PIPE_CLEAR_DEPTH,Depth,0,X,Y,Width,Height);
}

UINT AgxD3d10WindowsPresentationFormat(
    const AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource) {
  return Resource ? Resource->Resource.DxgiFormat : 0u;
}

/* What each resource shows AFTER the rotation: {count, mixed (window and
 * full-screen buffers in one rotation) | reasons, device low/high, then for the
 * first eight resources allocation, release class (AdmissionUmdRetirementClass),
 * hRTResource low}; the status is what the runtime gets.  An exclusive DISCARD
 * chain rotates at every present, so the first 8 plain rotations of a process
 * are written and the first 64 which are mixed or have a reason. */
enum {
  ROTATE_FLUSH=0x100u,  /* the wait for the GPU failed: a lost device */
  ROTATE_RECORD=0x200u, /* a resource without a release record: nothing moved */
  ROTATE_FORMAT=0x400u, /* the buffers differ in format */
  ROTATE_SLOT=0x800u,   /* a buffer's slot is gone or names another allocation */
  ROTATE_HELD=0x1000u   /* a slot is still held; no reason to refuse */
};
static void rotation_receipt(const AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *const *Resources,UINT Count,
    UINT Notes,HRESULT Status) {
  static volatile LONG uniform,noted;
  if(Notes ? InterlockedIncrement(&noted)>64 : InterlockedIncrement(&uniform)>8)
    return;
  UINT values[28]={Count,Notes,(UINT)(ULONG_PTR)&Device->Runtime,
      (UINT)(((ULONG_PTR)&Device->Runtime>>16)>>16)};
  const UINT shown=(Notes & ROTATE_RECORD) ? 0u : Count<8u?Count:8u;
  for(UINT i=0;i<shown;++i) {
    const ADMISSION_UMD_RETIREMENT *record=Resources[i]->Resource.Retirement;
    values[4u+3u*i]=(UINT)record->KernelAllocation;
    values[5u+3u*i]=(UINT)AdmissionUmdRetirementClass(record);
    values[6u+3u*i]=(UINT)(ULONG_PTR)record->RuntimeResource;
  }
  AdmissionUmdDiagnostic("measure-rotate-identities",Status,values,4u+3u*shown);
}

/* The runtime exchanges the KM resources before it calls the driver.  On any
 * failure it marks the device as removed and does not exchange them back
 * (d3d11.dll 26100), and the application then destroys these resources.  So
 * whatever else is wrong, everything that names an allocation moves here too,
 * and the failure is reported after that.  The exchange touches no slot: held
 * or queued work names its slot by token and stays with its allocation. */
HRESULT AgxD3d10WindowsPresentationRotate(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resources,UINT Count,
    BOOL *Moved) {
  if(Moved) *Moved=FALSE;
  if(!Device || Device->Stage!=AgxD3d10DeviceReady || !Resources || Count<2u ||
     !Moved)
    return E_INVALIDARG;
  UINT notes=0;
  HRESULT result=AgxD3d10WindowsFlushRetire(Device);
  if(FAILED(result)) notes|=ROTATE_FLUSH;
  enum pipe_format rotationFormat=PIPE_FORMAT_NONE;
  AcquireSRWLockExclusive(&Device->Runtime.ScreenBufferLock);
  for(UINT i=0;i<Count;++i) {
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *r=Resources[i];
    ADMISSION_UMD_SCREEN_BUFFER *slot=NULL;
    enum pipe_format format;
    if(!r || r->Device!=Device ||
       r->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
       !r->Resource.Retirement) {
      ReleaseSRWLockExclusive(&Device->Runtime.ScreenBufferLock);
      rotation_receipt(Device,Resources,Count,notes|ROTATE_RECORD,E_INVALIDARG);
      return E_INVALIDARG;
    }
    if(!presentation_pipe_format(r->RenderResource,&format) ||
       (i && format!=rotationFormat)) notes|=ROTATE_FORMAT;
    else if(!i) rotationFormat=format;
    slot=AdmissionUmdSlotFind(&Device->Runtime.ScreenBuffers,r->RenderBuffer.Transport.Token);
    if(!slot || !slot->Borrowed ||
#ifdef APPLE_AGX_GPUVA_WINSYS
       (slot->Direct ? slot->KernelAllocation : slot->StagingAllocation)!=
           r->Resource.KernelAllocation
#else
       slot->KernelAllocation!=r->Resource.KernelAllocation
#endif
       ) notes|=ROTATE_SLOT;
    else if(slot->Transition || slot->SubmissionHolds || slot->SourceHolds)
      notes|=ROTATE_HELD;
  }
  if(SUCCEEDED(result) && (notes & (ROTATE_FORMAT|ROTATE_SLOT))) result=E_INVALIDARG;
  /* X,Y,Z -> Y,Z,X as exchanges of neighbours, the runtime's own order. */
  for(UINT i=0;i+1u<Count;++i) {
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *a=Resources[i],*b=Resources[i+1u];
    if(AdmissionUmdRetirementClass(a->Resource.Retirement)!=
       AdmissionUmdRetirementClass(b->Resource.Retirement)) notes|=1u;
    AdmissionUmdResourceExchangeIdentity(&a->Resource,&b->Resource);
    const AGX_WIN32_SCREEN_BUFFER buffer=a->RenderBuffer;
    a->RenderBuffer=b->RenderBuffer;b->RenderBuffer=buffer;
    struct pipe_resource *target=a->RenderResource;
    a->RenderResource=b->RenderResource;b->RenderResource=target;
    target=a->Private;a->Private=b->Private;b->Private=target;
  }
  *Moved=TRUE;
  ReleaseSRWLockExclusive(&Device->Runtime.ScreenBufferLock);
  rotation_receipt(Device,Resources,Count,notes,result);
  return result;
}

static HRESULT resource_allocation(
    AGX_D3D10_WINDOWS_DEVICE *device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *presentation,
    struct pipe_resource *resource,D3DKMT_HANDLE *allocation) {
  if(allocation) *allocation=0;
  if(!device || device->Stage!=AgxD3d10DeviceReady || !allocation)
    return E_INVALIDARG;
  if(presentation) {
    if(presentation->Device!=device ||
       presentation->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
       !presentation->Resource.KernelAllocation) return E_INVALIDARG;
    *allocation=presentation->Resource.KernelAllocation;return S_OK;
  }
  AGX_WIN32_RELOC_ALLOCATION identity={0};
  if(!resource || !AgxWin32AsahiResourceIdentity(resource,&identity))
    return E_INVALIDARG;
  AcquireSRWLockShared(&device->Runtime.ScreenBufferLock);
  const ADMISSION_UMD_SCREEN_BUFFER *slot=
      AdmissionUmdSlotFind(&device->Runtime.ScreenBuffers,identity.Token);
  if(slot && !slot->Transition && slot->Serial==identity.Serial &&
     slot->Bytes==identity.Bytes) *allocation=slot->KernelAllocation;
  ReleaseSRWLockShared(&device->Runtime.ScreenBufferLock);
  return *allocation ? S_OK : E_INVALIDARG;
}

HRESULT AgxD3d10WindowsSetResourcePriority(
    AGX_D3D10_WINDOWS_DEVICE *device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *presentation,
    struct pipe_resource *resource,UINT priority) {
  D3DKMT_HANDLE allocation=0;D3DDDICB_SETPRIORITY args={0};
  HRESULT result=resource_allocation(device,presentation,resource,&allocation);
  if(FAILED(result) || !device->Runtime.KernelCallbacks ||
     !device->Runtime.KernelCallbacks->pfnSetPriorityCb) return E_INVALIDARG;
  args.NumAllocations=1;args.HandleList=&allocation;args.pPriorities=&priority;
  return device->Runtime.KernelCallbacks->pfnSetPriorityCb(
      device->Runtime.RuntimeDevice.handle,&args);
}

HRESULT AgxD3d10WindowsQueryResourceResidency(
    AGX_D3D10_WINDOWS_DEVICE *device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *presentation,
    struct pipe_resource *resource,DXGI_DDI_RESIDENCY *status) {
  D3DKMT_HANDLE allocation=0;D3DDDI_RESIDENCYSTATUS kernelStatus;
  D3DDDICB_QUERYRESIDENCY args={0};
  if(status) *status=(DXGI_DDI_RESIDENCY)0;
  HRESULT result=resource_allocation(device,presentation,resource,&allocation);
  if(FAILED(result) || !status || !device->Runtime.KernelCallbacks ||
     !device->Runtime.KernelCallbacks->pfnQueryResidencyCb) return E_INVALIDARG;
  args.NumAllocations=1;args.HandleList=&allocation;
  args.pResidencyStatus=&kernelStatus;
  result=device->Runtime.KernelCallbacks->pfnQueryResidencyCb(
      device->Runtime.RuntimeDevice.handle,&args);
  if(FAILED(result)) return result;
  switch(kernelStatus) {
  case D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY:
    *status=DXGI_DDI_RESIDENCY_FULLY_RESIDENT;return S_OK;
  case D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY:
    *status=DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY;
    return AGX_DXGI_STATUS_RESIDENT_IN_SHARED_MEMORY;
  case D3DDDI_RESIDENCYSTATUS_NOTRESIDENT:
    *status=DXGI_DDI_RESIDENCY_EVICTED_TO_DISK;
    return AGX_DXGI_STATUS_NOT_RESIDENT;
  default: return E_FAIL;
  }
}

/* FS-F1: derives the blit box of one DXGI Blt rectangle on a level-0 surface
 * of width x height texels. NULL selects the whole surface (BltDXGI always
 * reads the whole source subresource). An empty, inverted or out-of-bounds
 * rectangle is rejected; nothing is clamped, so an accepted box is exactly
 * the rectangle the runtime passed. pipe_box stores int32_t coordinates. */
static BOOL presentation_blt_box(UINT width,UINT height,
                                 const AGX_D3D10_WINDOWS_BLT_RECT *rect,
                                 UINT *x,UINT *y,UINT *boxWidth,UINT *boxHeight) {
  if(!x || !y || !boxWidth || !boxHeight || !width || !height ||
     width>0x7fffffffu || height>0x7fffffffu)
    return FALSE;
  if(!rect) {
    *x=0u;*y=0u;*boxWidth=width;*boxHeight=height;return TRUE;
  }
  if(rect->Left>=rect->Right || rect->Top>=rect->Bottom ||
     rect->Right>width || rect->Bottom>height)
    return FALSE;
  *x=rect->Left;*y=rect->Top;
  *boxWidth=rect->Right-rect->Left;*boxHeight=rect->Bottom-rect->Top;
  return TRUE;
}

HRESULT AgxD3d10WindowsPresentationBlt(
    AGX_D3D10_WINDOWS_DEVICE *device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *destination,
    const AGX_D3D10_WINDOWS_BLT_RECT *destinationRect,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *source,
    const AGX_D3D10_WINDOWS_BLT_RECT *sourceRect) {
  if(!device || device->Stage!=AgxD3d10DeviceReady || !destination || !source ||
     destination==source || destination->Device!=device || source->Device!=device ||
     !destination->RenderResource || !source->RenderResource ||
     destination->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
     source->Resource.Magic!=ADMISSION_UMD_RESOURCE_MAGIC ||
     !device->Context || !device->Context->blit)
    return E_INVALIDARG;
  /* A private source resolves, converts and stretches in this one blit
   * (BltDXGI: no multi-pass approach for a present). Equal sample counts are
   * copied sample by sample; a single-sampled source fills every sample. */
  struct pipe_resource *target=presentation_rendered(destination);
  struct pipe_resource *rendered=presentation_rendered(source);
  enum pipe_format destinationFormat,sourceFormat;
  if(!presentation_pipe_format(target,&destinationFormat) ||
     !presentation_pipe_format(rendered,&sourceFormat) ||
     !presentation_convert(sourceFormat,&destinationFormat) ||
     (target->nr_samples>1 && rendered->nr_samples>1 &&
      target->nr_samples!=rendered->nr_samples))
    return E_INVALIDARG;
  UINT dstX,dstY,dstWidth,dstHeight,srcX,srcY,srcWidth,srcHeight;
  if(!presentation_blt_box(destination->RenderResource->width0,
                           destination->RenderResource->height0,destinationRect,
                           &dstX,&dstY,&dstWidth,&dstHeight) ||
     !presentation_blt_box(source->RenderResource->width0,
                           source->RenderResource->height0,sourceRect,
                           &srcX,&srcY,&srcWidth,&srcHeight))
    return E_INVALIDARG;
  struct pipe_blit_info info={0};
  info.dst.resource=target;info.dst.level=0;
  info.dst.box.x=(int32_t)dstX;info.dst.box.y=(int32_t)dstY;info.dst.box.z=0;
  info.dst.box.width=(int32_t)dstWidth;info.dst.box.height=(int32_t)dstHeight;
  info.dst.box.depth=1;
  info.dst.format=destinationFormat;
  info.src.resource=rendered;info.src.level=0;
  info.src.box.x=(int32_t)srcX;info.src.box.y=(int32_t)srcY;info.src.box.z=0;
  info.src.box.width=(int32_t)srcWidth;info.src.box.height=(int32_t)srcHeight;
  info.src.box.depth=1;
  info.src.format=sourceFormat;
  info.mask=PIPE_MASK_RGBA;
  /* DXGI: a stretch or shrink must be at least as good as a bilinear
   * filter; a 1:1 copy keeps the stored texels. */
  info.filter=(srcWidth!=dstWidth || srcHeight!=dstHeight)?
      PIPE_TEX_FILTER_LINEAR:PIPE_TEX_FILTER_NEAREST;
  device->Context->blit(device->Context,&info);
  return AgxD3d10WindowsFlushStatus(device);
}

#if defined(ADMISSION_UMD_PIPE_FACTORY_TEST)
ADMISSION_UMD_DEVICE *AgxD3d10WindowsRuntimeForTest(AGX_D3D10_WINDOWS_DEVICE *Device) {
  return Device && Device->Stage>=AgxD3d10DeviceRuntimeReady &&
      Device->Stage<AgxD3d10DeviceRuntimeReleased ? &Device->Runtime : NULL;
}
void *AgxD3d10WindowsOwnerForTest(AGX_D3D10_WINDOWS_DEVICE *Device) {
  return Device && Device->Stage>=AgxD3d10DeviceNativeScreenReady &&
      Device->Stage<AgxD3d10DeviceNativeScreenReleased ? &Device->Owner : NULL;
}
BOOL AgxD3d10WindowsTerminalReceiptForTest(AGX_D3D10_WINDOWS_ADAPTER *Adapter,
    AGX_D3D10_WINDOWS_TERMINAL_RECEIPT *Receipt) {
  if(!Adapter || !Receipt) return FALSE;
  ZeroMemory(Receipt,sizeof(*Receipt));
  Receipt->CallbacksCleared=TRUE;
  AcquireSRWLockShared(&Adapter->Lock);
  for(AGX_D3D10_WINDOWS_TERMINAL *record=Adapter->Terminal;record;record=record->Next) {
    AGX_D3D10_WINDOWS_DEVICE *former=(AGX_D3D10_WINDOWS_DEVICE *)record;
    ++Receipt->Count;Receipt->ActiveBuffers+=
        record->ActiveBuffersAndQueryMarkers&AgxD3d10TerminalCountMask;
    Receipt->NativeContexts+=record->NativeContexts;Receipt->LiveBos+=record->LiveBos;
    Receipt->QueryMarkers+=(record->ActiveBuffersAndQueryMarkers>>
        AgxD3d10TerminalQueryShift)&AgxD3d10TerminalCountMask;
    Receipt->Quiesced+=record->KernelQuiesced?1u:0u;
    if(SUCCEEDED(record->Error) || former->Runtime.KernelCallbacks ||
       former->Runtime.SetErrorCallback || former->Owner.Device ||
       former->Owner.Backend || former->Backend.Ops.Enter ||
       former->Backend.Ops.Leave || former->Backend.Ops.Associate ||
       former->Backend.Ops.Detach || former->Backend.Ops.Identity ||
       former->Backend.Ops.NextBo || former->Backend.ContextCreate ||
       former->Backend.ContextDestroy || former->Backend.BatchOps ||
       former->Backend.BatchOwner)
      Receipt->CallbacksCleared=FALSE;
  }
  ReleaseSRWLockShared(&Adapter->Lock);
  return TRUE;
}
#endif
