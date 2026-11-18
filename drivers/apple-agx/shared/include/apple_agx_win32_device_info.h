#ifndef APPLE_AGX_WIN32_DEVICE_INFO_H
#define APPLE_AGX_WIN32_DEVICE_INFO_H

#include "apple_agx_win32_abi.h"

#define AGX_WIN32_DEVICE_INFO_MAGIC 0x49445741u /* AWDI */
/* Version 2 (EXP1317): the SGX core topology (apple_agx_core_topology.h).
 * Version 3 (rc82): Features. */
#define AGX_WIN32_DEVICE_INFO_VERSION 3u
#define AGX_WIN32_BUFFER_CLASS_COUNT 3u

typedef enum _AGX_WIN32_GPU_VARIANT {
  AgxWin32GpuG13G = 1u,
} AGX_WIN32_GPU_VARIANT;

typedef enum _AGX_WIN32_BUFFER_CLASS {
  AgxWin32BufferClassGeneral = 1u,
  AgxWin32BufferClassShader = 2u,
  AgxWin32BufferClassEncoder = 3u,
} AGX_WIN32_BUFFER_CLASS;

typedef enum _AGX_WIN32_BUFFER_FLAGS {
  AppleAgxWin32BufferCpuRead = 0x1u,
  AppleAgxWin32BufferCpuWrite = 0x2u,
  AppleAgxWin32BufferGpuRead = 0x4u,
  AppleAgxWin32BufferGpuWrite = 0x8u,
  AppleAgxWin32BufferShareable = 0x10u,
  /* T7h: General GPU-only backing; incompatible with CPU/shareable access. */
  AppleAgxWin32BufferGpuOnly = 0x20u,
} AGX_WIN32_BUFFER_FLAGS;

/* rc82: AGX_WIN32_DEVICE_INFO.Features.
 * SOFT_FAULTS: the firmware runs with Asahi's soft-fault mode (RegionC
 * fault_control 0xb, Asahi file.rs:333-335 sets DRM_ASAHI_FEATURE_SOFT_FAULTS
 * for exactly that value): shader loads of unmapped memory return zero and
 * shader stores to it are dropped (asahi_drm.h:204-215; texture sampling
 * and the other units still fault).  The KMD sets it only with the device
 * value Wom1SoftFaults = 1 and the published RegionC word 0xb; the UMD then
 * lets the compiler speculate shader memory loads. */
#define AGX_WIN32_DEVICE_FEATURE_SOFT_FAULTS 0x1u
/* OV2 (investigation/analysis/OV1-render-compute-overlap.md): a compute
 * envelope may name no render-subqueue wait (VdmBarrier =
 * APPLE_AGX_G4_BARRIER_NONE, Asahi DRM_ASAHI_BARRIER_NONE) when the D3D12
 * UMD proved it independent of the render job submitted just before it; the
 * KMD then waives the depth-two lead Barrier's wait on that render's 3D end.
 * Set only with REG_DWORD Wom1Ov2NoHazardLead = 1 and Q2c
 * (Wom1ComputeOwnQueue, compute on its own Asahi Queue); the KMD parser
 * refuses NONE without it. */
#define AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE 0x2u
/* OV5 (investigation/analysis/OV1-render-compute-overlap.md): a render
 * packet without a compute prelude command may carry render-header
 * CdmBarrier = APPLE_AGX_G4_BARRIER_NONE when the D3D12 UMD proved its
 * vertex/TA work independent of the compute job submitted just before it;
 * the KMD then drops the TA-ring compute-stamp Barrier and puts it at the
 * head of the render's 3D ring entry (the 3D still waits). Published only
 * behind its own KMD switch; the parser refuses the flag without it. */
#define AGX_WIN32_DEVICE_FEATURE_RENDER_TA_INDEPENDENT 0x4u
/* C2a (investigation/analysis/DWM-COMPOSITION-LEVER.md): a compute envelope
 * may carry APPLE_AGX_G4_COMPUTE_PRIVATE_ONLY in its header when every
 * allocation the job references is a BO this device allocated itself (no
 * runtime resource, never opened): no other process can reach its memory,
 * so the KMD may waive the depth-two lead Barrier's wait on another
 * process's render. Set only with REG_DWORD Wom1CrossProcessPrivateLead = 1
 * on top of Wom1CrossProcessPairs and Q2c; the KMD parser refuses the flag
 * without it. */
#define AGX_WIN32_DEVICE_FEATURE_PRIVATE_ONLY_COMPUTE 0x8u
/* N4c-v2 (investigation/analysis/OV1-render-compute-overlap.md): the OV2
 * envelope and KMD waiver, published alone. The D3D12 UMD then proves a
 * compute batch independent only of the render the previous
 * ExecuteCommandLists left running (cross-execution shadow / apply, with
 * the ranges of the copies recorded before the batch); it neither defers
 * resolves, splits compute, nor uses the same-execution verdict. Set only
 * with REG_DWORD Wom1Ov2CrossLead = 1 and Q2c. */
#define AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD 0x10u
/* S2 (second display plane, OV-ARCHITECT-HANDOFF specification v1): the
 * KMD drives two display planes. Set only while REG_DWORD
 * Wom1MpoTwoPlanes (absent = on, 0 = off) is effective: the scanout broker advertised
 * capability bit 9 (two layers) and the V3 negotiation was read back at
 * StartDevice (AdmissionScanoutMpoEffective). The D3D11 UMD then answers
 * the DXGI multiplane-overlay entries for two RGB planes on VidPnSource 0
 * (agx_dxgi_mpo.h); without it every answer is the one-plane answer. */
#define AGX_WIN32_DEVICE_FEATURE_MPO_TWO_PLANES 0x20u
/* STRETCH-1: with MPO_TWO_PLANES, the display planes scale (the scanout
 * broker advertised CAP_SCALED_SOURCE, bit 8; AdmissionScanoutMpoScaledSource).
 * The D3D11 UMD then reports the kernel's factors in the DXGI group caps:
 * MaxStretchFactor 2.0, MaxShrinkFactor 0.5 (agx_dxgi_mpo.h). */
#define AGX_WIN32_DEVICE_FEATURE_MPO_STRETCH 0x40u
/* R1 (EXP2719): the KMD's segment-3 pool runs with the emergency reserve
 * (render_pool_slab.h) and its allocation parser accepts
 * ADMISSION_WIN32_ALLOCATION_INTENT_MUST_COMPLETE in the class-buffer private
 * data (render_win32_transport.h). Only then does a UMD send that bit: a KMD
 * without this feature requires the word to be 0 and would refuse the
 * creation. Published while the demand pool runs and REG_DWORD
 * Wom1PoolMustCompleteReserve is not 0. As for every bit here, a UMD that
 * does not know it refuses the device info (AgxWin32DeviceInfoValid). */
#define AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE 0x80u
#define AGX_WIN32_DEVICE_FEATURES_KNOWN \
  (AGX_WIN32_DEVICE_FEATURE_SOFT_FAULTS | AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE | \
   AGX_WIN32_DEVICE_FEATURE_RENDER_TA_INDEPENDENT | \
   AGX_WIN32_DEVICE_FEATURE_PRIVATE_ONLY_COMPUTE | AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD | \
   AGX_WIN32_DEVICE_FEATURE_MPO_TWO_PLANES | AGX_WIN32_DEVICE_FEATURE_MPO_STRETCH | \
   AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE)

typedef struct _AGX_WIN32_BUFFER_CLASS_INFO {
  APPLE_AGX_U32 ClassId;
  APPLE_AGX_U32 MinimumAlignment;
  APPLE_AGX_U64 MaximumBytes;
  APPLE_AGX_U32 Flags;
} AGX_WIN32_BUFFER_CLASS_INFO;

typedef struct _AGX_WIN32_DEVICE_INFO {
  APPLE_AGX_U32 Magic, Version, Bytes, BootGeneration;
  APPLE_AGX_U32 GpuGeneration, GpuVariant, PageBytes, ClassCount;
  AGX_WIN32_BUFFER_CLASS_INFO Classes[AGX_WIN32_BUFFER_CLASS_COUNT];
  /* Cores per cluster and the present-core mask of the one G13G cluster as
   * the SGX reports them, or both 0 while the KMD has not read them. */
  APPLE_AGX_U32 CoresPerCluster, CoreMask;
  /* AGX_WIN32_DEVICE_FEATURE_* (version 3); Reserved is 0. */
  APPLE_AGX_U32 Features, Reserved;
} AGX_WIN32_DEVICE_INFO;

#endif
