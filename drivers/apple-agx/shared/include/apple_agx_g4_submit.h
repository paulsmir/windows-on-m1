/* SPDX-License-Identifier: MIT
 * Native command framing follows the Asahi DRM UAPI:
 * Copyright (C) The Asahi Linux Contributors
 * Copyright (C) 2018-2023 Collabora Ltd.
 * Copyright (C) 2014-2018 Broadcom
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software. THE SOFTWARE IS
 * PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef APPLE_AGX_G4_SUBMIT_H
#define APPLE_AGX_G4_SUBMIT_H

#define APPLE_AGX_G4_PRIVATE_MAGIC 0x34584741u /* "AGX4" */
#define APPLE_AGX_G4_PRIVATE_VERSION 1u
#define APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA 2u
#define APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA 3u
/* G2: a compute command (Asahi drm_asahi_cmd_compute) with its
 * process-mapped compute preemption buffer. */
#define APPLE_AGX_G4_PRIVATE_VERSION_COMPUTE 4u
/* D3D-G1: a render whose submission starts with a compute command it waits
 * on (Asahi agx_batch_submit: COMPUTE {vdm 0, cdm 0}, optional attachments,
 * RENDER {vdm NONE, cdm 1}); the v3 header plus the compute preemption
 * buffer of v4. */
#define APPLE_AGX_G4_PRIVATE_VERSION_RENDER_COMPUTE 5u
#define APPLE_AGX_G4_PROCESS_RANGE_COUNT 9u
#define APPLE_AGX_G4_NATIVE_MAX_BYTES 4096u
#define APPLE_AGX_G4_RENDER 0u
#define APPLE_AGX_G4_COMPUTE 1u
#define APPLE_AGX_G4_FRAGMENT_ATTACHMENTS 3u
#define APPLE_AGX_G4_COLOR_BGRA8 1u
/* EXP1035: colour classes by bytes per pixel. BGRA8 also names the existing
 * 4-byte (and wider) class; R8/A8 upload blits render 1- or 2-byte targets. */
#define APPLE_AGX_G4_COLOR_1BYTE 2u
#define APPLE_AGX_G4_COLOR_2BYTE 3u
/* D3D-G10a: 8- and 16-byte colour targets (RGBA16, RG32, RGBA32). Class 4
 * is APPLE_AGX_G4_COLOR_NONE (D3D-G7). */
#define APPLE_AGX_G4_COLOR_8BYTE 5u
#define APPLE_AGX_G4_COLOR_16BYTE 6u
static inline unsigned int AppleAgxG4ColorBytes(unsigned int color_format) {
  return color_format == APPLE_AGX_G4_COLOR_BGRA8 ? 4u :
      color_format == APPLE_AGX_G4_COLOR_1BYTE ? 1u :
      color_format == APPLE_AGX_G4_COLOR_2BYTE ? 2u :
      color_format == APPLE_AGX_G4_COLOR_8BYTE ? 8u :
      color_format == APPLE_AGX_G4_COLOR_16BYTE ? 16u : 0u;
}
/* D3D-G7: a depth-only render (shadow maps, depth pre-passes) has no colour
 * target; its attachment 0 is the depth buffer. */
#define APPLE_AGX_G4_COLOR_NONE 4u
static inline int AppleAgxG4ColorClassValid(unsigned int color_format) {
  return AppleAgxG4ColorBytes(color_format) != 0u ||
      color_format == APPLE_AGX_G4_COLOR_NONE;
}
/* Native USC fields are 32-bit offsets within this process execution window.
 * UMD placement, native encoding, parser and firmware work must agree. */
/* EXP1150: a fragment job lists its colour attachments first, then the
 * depth and separate stencil (ZLS) attachments (Mesa append_attachments).
 * The parser proves each is mapped and writable; attachment 0, the first
 * colour target, is resolved and bound as the output, and every attachment
 * is named to the firmware (D3D-G2a). D3D-G2b: up to eight colour targets
 * (PIPE_MAX_COLOR_BUFS) plus depth and stencil; the firmware list holds 16. */
#define APPLE_AGX_G4_MAX_ATTACHMENTS 10u
#define APPLE_AGX_G4_USC_EXECUTION_BASE 0x1100000000ULL
#define APPLE_AGX_G4_USC_WINDOW_BYTES 0x100000000ULL
/* G2 HW2: the KMD's per-process private range (32 MiB, one leaf table) is
 * the top span of the USC window, so the KMD's own kernels (present blt)
 * execute from it; the UMD cannot map there (AllowUserModeMapping 0). */
#define APPLE_AGX_G4_PRIVATE_VA_BYTES 0x02000000ULL
#define APPLE_AGX_G4_PRIVATE_VA_BASE \
  (APPLE_AGX_G4_USC_EXECUTION_BASE + APPLE_AGX_G4_USC_WINDOW_BYTES - \
   APPLE_AGX_G4_PRIVATE_VA_BYTES)

typedef struct {
  unsigned int Magic;
  unsigned short Version;
  unsigned short HeaderBytes;
  unsigned int CommandBytes;
  unsigned int Reserved;
  unsigned long long CommandVa;
} APPLE_AGX_G4_PRIVATE_HEADER;

/* EXP1003: an empty render-context submission. Its only effect is that
 * VidSch schedules the device, so VidMm makes the residency list resident and
 * populates its PTEs (Residency overview) before CPU staging copies run. */
#define APPLE_AGX_G4_TOUCH_MAGIC 0x48435554u /* 'TUCH' */
typedef struct {
  unsigned int Magic;
  unsigned int Bytes;
} APPLE_AGX_G4_TOUCH;

static inline int AppleAgxG4IsTouch(const void *Data, unsigned int Bytes) {
  const APPLE_AGX_G4_TOUCH *touch = (const APPLE_AGX_G4_TOUCH *)Data;
  return Data != 0 && Bytes == sizeof(*touch) &&
         touch->Magic == APPLE_AGX_G4_TOUCH_MAGIC &&
         touch->Bytes == sizeof(*touch);
}

/* Version 2 passes VidMm-owned process mappings to the KMD constructor.
 * Order: TVB page list, block list, block heap, user buffer, tilemap,
 * heap metadata, tail-pointer cache, preemption scratch, auxiliary FB.
 * Bytes describe the whole GPU-visible allocation, not a logical subrange. */
typedef struct {
  unsigned long long Va;
  unsigned int Bytes;
  unsigned int Reserved;
} APPLE_AGX_G4_PROCESS_RANGE;

typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER Base;
  APPLE_AGX_G4_PROCESS_RANGE Process[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
} APPLE_AGX_G4_PRIVATE_HEADER_V2;

typedef struct {
  unsigned long long ManagerId, ManagerGeneration, SceneId, SceneGeneration;
} APPLE_AGX_G4_PRIVATE_LEASE;
typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_V2 V2;
  APPLE_AGX_G4_PRIVATE_LEASE Lease;
} APPLE_AGX_G4_PRIVATE_HEADER_V3;


typedef struct {
  unsigned short Type;
  unsigned short Size;
  unsigned short VdmBarrier;
  unsigned short CdmBarrier;
} APPLE_AGX_G4_NATIVE_HEADER;

typedef struct {
  unsigned long long Pointer;
  unsigned long long Size;
  unsigned int Pad;
  unsigned int Flags;
} APPLE_AGX_G4_ATTACHMENT;

typedef struct {
  unsigned int Binary, Cfg;
  unsigned long long Data;
} APPLE_AGX_G4_HELPER;

typedef struct {
  unsigned long long Base, CompBase;
  unsigned int Stride, CompStride;
} APPLE_AGX_G4_ZLS;

typedef struct {
  unsigned int Usc, ResourceSpec;
} APPLE_AGX_G4_BG_EOT;

/* drm_asahi_timestamp pairs. Asahi names a timestamp buffer object and an
 * offset; the KMD owns the memory the firmware writes instead, so on the G4
 * ABI a handle is APPLE_AGX_G4_TIMESTAMP_REQUEST (record this start/end in
 * the job's KMD timestamp block) or 0, and the offsets are 0: the UMD keeps
 * Mesa's buffer and offsets and copies the values back (GPU timestamps
 * design, docs/superpowers/plans/2026-10-16-gpu-timestamps.md). */
#define APPLE_AGX_G4_TIMESTAMP_REQUEST 1u
/* RC40: publish the firmware end in nanoseconds into a process allocation
 * before completing this job. This is a KMD completion operation, never a
 * firmware pointer. StartHandle selects the mode; EndHandle/EndOffset are
 * the low/high halves of an aligned eight-byte destination GPUVA. */
#define APPLE_AGX_G4_TIMESTAMP_PUBLISH 2u
typedef struct {
  unsigned int StartHandle, StartOffset, EndHandle, EndOffset;
} APPLE_AGX_G4_TIMESTAMPS;

static inline unsigned long long AppleAgxG4TimestampPublishVa(
    const APPLE_AGX_G4_TIMESTAMPS *ts) {
  unsigned long long va;
  if (!ts || ts->StartHandle != APPLE_AGX_G4_TIMESTAMP_PUBLISH ||
      ts->StartOffset) return 0ULL;
  va = ((unsigned long long)ts->EndOffset << 32) | ts->EndHandle;
  return va >= 0x10000ULL && va < (1ULL << 39) && !(va & 7ULL) ? va : 0ULL;
}

static inline void AppleAgxG4TimestampPublish(APPLE_AGX_G4_TIMESTAMPS *ts,
    unsigned long long va) {
  ts->StartHandle = APPLE_AGX_G4_TIMESTAMP_PUBLISH;
  ts->StartOffset = 0u;
  ts->EndHandle = (unsigned int)va;
  ts->EndOffset = (unsigned int)(va >> 32);
}

/* G2: the MIT Asahi UAPI compute payload (drm_asahi_cmd_compute). The KMD
 * builds the firmware RunCompute work item around it; the CDM control
 * stream, USC programs and sampler heap stay in the process GPU VA space,
 * and USC addresses are relative to APPLE_AGX_G4_USC_EXECUTION_BASE. */
typedef struct {
  unsigned int Flags, SamplerCount;
  unsigned long long CdmCtrlStreamBase, CdmCtrlStreamEnd, SamplerHeap;
  APPLE_AGX_G4_HELPER Helper;
  APPLE_AGX_G4_TIMESTAMPS Timestamps;
} APPLE_AGX_G4_NATIVE_COMPUTE;

/* The compute preemption buffer (Asahi queue/compute.rs "CPMT", allocated
 * in the user VM): the firmware's compute_preempt1_size plus four 8-byte
 * pointers. The size is per GPU generation; the KMD passes its requirement
 * to AppleAgxG4ParseComputeEx. */
typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER Base;
  APPLE_AGX_G4_PROCESS_RANGE Preemption;
} APPLE_AGX_G4_PRIVATE_HEADER_COMPUTE;
typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_V3 V3;
  APPLE_AGX_G4_PROCESS_RANGE Preemption;
} APPLE_AGX_G4_PRIVATE_HEADER_V5;
/* The whole compute envelope as the UMD writes it into the DMA private data
 * (header, then the native command it copies from its DMA buffer) and as the
 * KMD keeps it for the job it builds. */
typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_COMPUTE Header;
  APPLE_AGX_G4_NATIVE_HEADER Native;
  APPLE_AGX_G4_NATIVE_COMPUTE Compute;
} APPLE_AGX_G4_COMPUTE_ENVELOPE;
#define APPLE_AGX_G4_SAMPLER_BYTES 16u
#define APPLE_AGX_G4_MAX_SAMPLERS 1024u
/* D3D-G3: the ISP writes one u64 per occlusion query at IspOclQryBase +
 * 8 * index; the PPP FRAGMENT_OCCLUSION_QUERY index is 15 bits (Mesa genxml
 * cmdbuf.xml, AGX_MAX_OCCLUSION_QUERIES), so the hardware reaches 256 KiB. */
#define APPLE_AGX_G4_OCCLUSION_QUERIES 32768u
#define APPLE_AGX_G4_OCCLUSION_HEAP_BYTES (APPLE_AGX_G4_OCCLUSION_QUERIES * 8u)
#define APPLE_AGX_G4_CDM_STREAM_MAX_BYTES 0x10000000u

/* Render flags the KMD accepts: the Asahi UAPI bits only (B19 removed its per-process conformance flags 1<<24..27
 * when C2/C3/C5/C6 became the builder's defaults; see AppleAgxG4PatchRenderScalars). */
#define APPLE_AGX_G4_RENDER_UAPI_FLAGS ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 18))
#define APPLE_AGX_G4_RENDER_FLAGS_ALLOWED APPLE_AGX_G4_RENDER_UAPI_FLAGS

/* The current MIT Asahi UAPI render payload. Offset and size assertions in
 * the production parser and native Mesa build gate future layout changes. */
typedef struct {
  unsigned int Flags, IspZlsPixels;
  unsigned long long VdmCtrlStreamBase;
  APPLE_AGX_G4_HELPER VertexHelper, FragmentHelper;
  unsigned long long IspScissorBase, IspDbiasBase, IspOclQryBase;
  APPLE_AGX_G4_ZLS Depth, Stencil;
  unsigned long long ZlsCtrl, PppMultisampleCtrl, SamplerHeap;
  unsigned int PppCtrl;
  unsigned short WidthPx, HeightPx, Layers, SamplerCount;
  unsigned char UtileWidthPx, UtileHeightPx, Samples, SampleSizeBytes;
  unsigned int IspMergeUpperX, IspMergeUpperY;
  APPLE_AGX_G4_BG_EOT Bg, Eot, PartialBg, PartialEot;
  unsigned int IspBgObjDepth, IspBgObjVals;
  APPLE_AGX_G4_TIMESTAMPS TimestampsVertex, TimestampsFragment;
} APPLE_AGX_G4_NATIVE_RENDER;

/* Asahi queue/render.rs get_tiling_params: the TVB blocks a render of this
 * size needs at least, align(ceil(tiles / 128), 8) for one cluster. */
/* M2-f9a (EXP1269): the G13 buffer manager owns a 32-block TVB window
 * (APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS). Asahi buffer.rs: when the heap runs out
 * of pages, the vertex pass stops and the firmware performs a partial render
 * transparently; min_tvb_blocks only sizes the heap to avoid that. A render
 * whose tile count asks for more than the window gets the window, instead
 * of a refused scene (2048x8192 asked 128 blocks). */
#define APPLE_AGX_G4_TVB_WINDOW_BLOCKS 32u
/* rc80 (apple_agx_g3_tvb.h): the most blocks a buffer manager may name: the
 * 32-block floor (the process heap range) continued VA-contiguously by the
 * KMD's 256 MiB TVB window, backed on demand from firmware Stats. The KMD
 * names to the firmware, and maps, only the blocks it backed. */
#define APPLE_AGX_G4_TVB_HEAP_BLOCKS 2080u

/* Asahi get_tiling_params min_tvb_blocks, uncapped (0 for an invalid size). */
static inline unsigned int AppleAgxG4TvbBlocksForSize(unsigned int width,
    unsigned int height) {
  unsigned long long tiles = ((width + 31ULL) / 32ULL) * ((height + 31ULL) / 32ULL);
  if (!width || !height || width > 16384u || height > 16384u) return 0u;
  return (unsigned int)((((tiles + 127ULL) / 128ULL + 7ULL) / 8ULL) * 8ULL);
}

/* The blocks a render must have backed before it is admitted: the uncapped
 * minimum clamped to the private-pool floor. Larger sizes grow best effort. */
static inline unsigned int AppleAgxG4MinTvbBlocks(unsigned int width,
    unsigned int height) {
  unsigned int blocks = AppleAgxG4TvbBlocksForSize(width, height);
  return blocks > APPLE_AGX_G4_TVB_WINDOW_BLOCKS
             ? APPLE_AGX_G4_TVB_WINDOW_BLOCKS : blocks;
}

/* D3D-G6: the tile buffer holds every sample of a utile. Mesa
 * agx_tilebuffer.c aligns a sample to 8 bytes and picks the largest utile
 * whose samples fit MAX_BYTES_PER_TILE (32767 bytes). EXP1287: a
 * single-sampled render without colour buffers has a zero-byte sample
 * (Asahi render.rs: no tile-buffer blocks); multisampling always allocates.
 * rc110: the limit is the 32 KiB of tile memory a compute threadgroup may
 * allocate, so a 32 B/px single-sampled 32x32 utile (exactly 32768 bytes,
 * UMD switch APPLE_AGX_TILE_BUFFER_BYTES=32768, winsys/agx_win32_tile_limit.h)
 * passes; the UMD keeps Asahi's 32767 unless that switch is set. */
#define APPLE_AGX_G4_TILE_BUFFER_BYTES 32768u
static inline int AppleAgxG4TileBufferValid(unsigned int sample_bytes,
    unsigned int samples, unsigned int utile_width, unsigned int utile_height) {
  return (sample_bytes || samples == 1u) && (sample_bytes & 7u) == 0u && samples &&
      (unsigned long long)sample_bytes * samples * utile_width * utile_height <=
          APPLE_AGX_G4_TILE_BUFFER_BYTES;
}

/* C2: Asahi queue/render.rs get_tiling_params tpc_size for one cluster (times num_clusters for more):
 * 4 * tpc_mtile_stride * mtiles * layers, tpc_mtile_stride = 8 * utiles_per_tile * tiles_per_mtile / 4. 0 = invalid. */
static inline unsigned long long AppleAgxG4TpcBytes(const APPLE_AGX_G4_NATIVE_RENDER *render) {
  unsigned long long tiles_x, tiles_y, tpm_x, tpm_y, utiles;
  if (!render || !render->WidthPx || !render->HeightPx || !render->Layers ||
      !render->UtileWidthPx || !render->UtileHeightPx ||
      32u % render->UtileWidthPx || 32u % render->UtileHeightPx)
    return 0ULL;
  tiles_x = ((unsigned long long)render->WidthPx + 31ULL) / 32ULL;
  tiles_y = ((unsigned long long)render->HeightPx + 31ULL) / 32ULL;
  tpm_x = ((((tiles_x + 3ULL) / 4ULL) + 3ULL) / 4ULL) * 4ULL;
  tpm_y = ((((tiles_y + 3ULL) / 4ULL) + 3ULL) / 4ULL) * 4ULL;
  utiles = (32ULL / render->UtileWidthPx) * (32ULL / render->UtileHeightPx);
  return 4ULL * (8ULL * utiles * tpm_x * tpm_y / 4ULL) * 16ULL * render->Layers;
}

/* C5: RunFragment JobParameters3 unk_290 per GPU generation (Asahi render.rs g14_unk: G13 0, G14 0x4040404). The
 * template carries the G14 value. G14X and later (M2 Pro/Max class, M3, M4 / M4 Pro class) have no G13-layout
 * RunFragment and no primary source for this word: returns 0 with *Known = 0 there, and the builder refuses the render
 * (fail closed) rather than keep a value without a source. */
static inline unsigned long long AppleAgxG4Unk290(unsigned gpu_generation, int *Known) {
  if (Known) *Known = gpu_generation == 13u || gpu_generation == 14u;
  return gpu_generation == 14u ? 0x4040404ULL : 0ULL;
}

/* The sizes the KMD allocates for a render on a GPU of `clusters` clusters
 * (0: not read yet), as 64 KiB multiples. After Asahi:
 * - user buffer: buffer.rs new_scene, 0x80 bytes with one cluster, else 0x10080;
 * - TPC: queue/render.rs get_tiling_params tpc_size, times num_clusters.
 * Unknown clusters take the larger user buffer and the TPC of eight, the most
 * of the t600x. So do 32x32 utiles, whose storage keeps its measured size and
 * place; only smaller utiles (multisampling) are sized for the GPU. */
#define APPLE_AGX_G4_CLUSTERS_UNKNOWN 0u
#define APPLE_AGX_G4_CLUSTERS_RESERVED 8u
static inline int AppleAgxG4SceneRequiredBytes(
    const APPLE_AGX_G4_NATIVE_RENDER *render, unsigned int clusters,
    unsigned int bytes[APPLE_AGX_G4_PROCESS_RANGE_COUNT]) {
  unsigned long long tiles_x, tiles_y, mtiles_x, mtiles_y, per_mtile;
  unsigned long long utiles, blocks, tilemap_words, tilemap, tpc;
  unsigned long long raw[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  unsigned int i, sized;
  if (!render || !bytes || !render->WidthPx || !render->HeightPx ||
      !render->Layers || render->WidthPx > 16384u ||
      render->HeightPx > 16384u || render->Layers > 2048u ||
      !((render->UtileWidthPx == 32u && render->UtileHeightPx == 32u) ||
        (render->UtileWidthPx == 32u && render->UtileHeightPx == 16u) ||
        (render->UtileWidthPx == 16u && render->UtileHeightPx == 16u)))
    return 0;
  tiles_x = ((unsigned long long)render->WidthPx + 31ULL) / 32ULL;
  tiles_y = ((unsigned long long)render->HeightPx + 31ULL) / 32ULL;
  mtiles_x = ((((tiles_x + 3ULL) / 4ULL) + 3ULL) / 4ULL) * 4ULL;
  mtiles_y = ((((tiles_y + 3ULL) / 4ULL) + 3ULL) / 4ULL) * 4ULL;
  per_mtile = mtiles_x * mtiles_y;
  utiles = (32ULL / render->UtileWidthPx) *
           (32ULL / render->UtileHeightPx);
  /* One queue-lifetime G13 buffer manager owns 32 blocks. The recorded
   * image names the first 16; the UMD page/block lists name all 32. A larger
   * render uses the same window (M2-f9a: firmware partial renders). rc80:
   * the range stays the 32-block floor; the KMD continues the heap into its
   * own TVB window (APPLE_AGX_G4_TVB_HEAP_BLOCKS), which no UMD names. */
  blocks = APPLE_AGX_G4_TVB_WINDOW_BLOCKS;
  tilemap_words = (5ULL * per_mtile * utiles + 3ULL) / 4ULL;
  tilemap = 4ULL * tilemap_words * 16ULL * render->Layers;
  sized = clusters != APPLE_AGX_G4_CLUSTERS_UNKNOWN && utiles > 1ULL;
  tpc = AppleAgxG4TpcBytes(render) *
      (sized || clusters > APPLE_AGX_G4_CLUSTERS_RESERVED ? clusters : APPLE_AGX_G4_CLUSTERS_RESERVED);
  raw[0] = blocks * 4ULL * 4ULL; /* page numbers, four per block */
  raw[1] = blocks * 2ULL * 4ULL; /* two words per block */
  raw[2] = blocks * 0x20000ULL;
  raw[3] = sized && clusters == 1u ? 0x80ULL : 0x10080ULL;
  raw[4] = tilemap;
  raw[5] = 0x200ULL + (render->Layers > 1u ? 0x100ULL : 0ULL);
  raw[6] = tpc;
  raw[7] = 9ULL * (0x540ULL + 0x280ULL + 0x20ULL);
  raw[8] = 0x8000ULL;
  for (i = 0u; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    if (!raw[i] || raw[i] > 0xffff0000ULL) return 0;
    bytes[i] = (unsigned int)((raw[i] + 0xffffULL) & ~0xffffULL);
  }
  return 1;
}

/* The least a process may name for a render, on any GPU: what the UMD and the
 * parser, which do not know the clusters, can require. The ranges themselves
 * are the KMD's, and AppleAgxG4SceneHoldsRender checks them for the GPU. */
static inline int AppleAgxG4ProcessRequiredBytes(
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    unsigned int bytes[APPLE_AGX_G4_PROCESS_RANGE_COUNT]) {
  return AppleAgxG4SceneRequiredBytes(render, 1u, bytes);
}

/* The GPU writes the TPC buffer up to the size the firmware is given: a job
 * whose range is smaller overwrites its neighbour, so it must not be queued. */
static inline int AppleAgxG4TpcHolds(const APPLE_AGX_G4_NATIVE_RENDER *render,
    unsigned int clusters, const APPLE_AGX_G4_PROCESS_RANGE *tpc) {
  const unsigned long long needed = AppleAgxG4TpcBytes(render);
  return needed && tpc && tpc->Bytes >= needed * (clusters ? clusters : 1u);
}
static inline int AppleAgxG4SceneHoldsRender(
    const APPLE_AGX_G4_NATIVE_RENDER *render, unsigned int clusters,
    const APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT]) {
  unsigned int required[APPLE_AGX_G4_PROCESS_RANGE_COUNT], i;
  if (!ranges || !AppleAgxG4SceneRequiredBytes(render, clusters ? clusters : 1u, required) ||
      !AppleAgxG4TpcHolds(render, clusters, &ranges[6])) return 0;
  for (i = 0u; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i)
    if (ranges[i].Bytes < required[i]) return 0;
  return 1;
}

static inline int AppleAgxG4ComposeHeaderV2(
    APPLE_AGX_G4_PRIVATE_HEADER_V2 *header,
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    unsigned long long command_va, unsigned int command_bytes,
    unsigned int color_format,
    const APPLE_AGX_G4_PROCESS_RANGE
        ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT]) {
  unsigned int required[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  unsigned int i, j;
  if (!header || !ranges || !AppleAgxG4ProcessRequiredBytes(render, required) ||
      !AppleAgxG4ColorClassValid(color_format) ||
      command_va < 0x10000ULL || command_va >= (1ULL << 39) ||
      !command_bytes || command_bytes > APPLE_AGX_G4_NATIVE_MAX_BYTES ||
      command_bytes > (1ULL << 39) - command_va) return 0;
  for (i = 0u; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    const APPLE_AGX_G4_PROCESS_RANGE *range = &ranges[i];
    if (range->Reserved || range->Va < 0x10000ULL ||
        range->Va >= (1ULL << 39) || (range->Va & 0xffffULL) ||
        (range->Bytes & 0xffffu) || range->Bytes < required[i] ||
        range->Bytes > (1ULL << 39) - range->Va ||
        (range->Va < command_va + command_bytes &&
         command_va < range->Va + range->Bytes)) return 0;
    for (j = 0u; j < i; ++j)
      if (range->Va < ranges[j].Va + ranges[j].Bytes &&
          ranges[j].Va < range->Va + range->Bytes) return 0;
  }
  header->Base.Magic = APPLE_AGX_G4_PRIVATE_MAGIC;
  header->Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA;
  header->Base.HeaderBytes = (unsigned short)sizeof(*header);
  header->Base.CommandBytes = command_bytes;
  /* In the private v2 envelope this word identifies the sole color target
   * format. Native Asahi command bytes remain unchanged. */
  header->Base.Reserved = color_format;
  header->Base.CommandVa = command_va;
  for (i = 0u; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i)
    header->Process[i] = ranges[i];
  return 1;
}

/* C2a: the one value a compute envelope's header Base.Reserved may carry
 * besides 0 (the UMD-KMD envelope, not a firmware field): every allocation
 * the job references is private to its device. Admitted only under
 * APPLE_AGX_G4_PARSE_PRIVATE_ONLY. */
#define APPLE_AGX_G4_COMPUTE_PRIVATE_ONLY 0x1u
/* G2: the compute envelope header; Base.Reserved stays 0 (C2a: the UMD sets
 * APPLE_AGX_G4_COMPUTE_PRIVATE_ONLY afterwards, under the device feature). */
static inline int AppleAgxG4ComposeHeaderCompute(
    APPLE_AGX_G4_PRIVATE_HEADER_COMPUTE *header,
    unsigned long long command_va, unsigned int command_bytes,
    const APPLE_AGX_G4_PROCESS_RANGE *preemption) {
  if (!header || !preemption || command_va < 0x10000ULL ||
      command_va >= (1ULL << 39) || !command_bytes ||
      command_bytes > APPLE_AGX_G4_NATIVE_MAX_BYTES ||
      command_bytes > (1ULL << 39) - command_va || preemption->Reserved ||
      preemption->Va < 0x10000ULL || preemption->Va >= (1ULL << 39) ||
      (preemption->Va & 0xffffULL) || !preemption->Bytes ||
      (preemption->Bytes & 0xffffu) ||
      preemption->Bytes > (1ULL << 39) - preemption->Va ||
      (preemption->Va < command_va + command_bytes &&
       command_va < preemption->Va + preemption->Bytes)) return 0;
  header->Base.Magic = APPLE_AGX_G4_PRIVATE_MAGIC;
  header->Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_COMPUTE;
  header->Base.HeaderBytes = (unsigned short)sizeof(*header);
  header->Base.CommandBytes = command_bytes;
  header->Base.Reserved = 0u;
  header->Base.CommandVa = command_va;
  header->Preemption = *preemption;
  return 1;
}

/* G2: TRUE when the private data is a compute envelope (checks only the
 * magic and version; AppleAgxG4ParseComputeEx validates it). */
static inline int AppleAgxG4IsCompute(const void *data, unsigned int bytes) {
  /* Zeroed first: MSVC (C4701 under /WX) does not see the byte copy. */
  APPLE_AGX_G4_PRIVATE_HEADER header = {0};
  const unsigned char *p = (const unsigned char *)data;
  unsigned int i;
  if (!data || bytes < sizeof(header)) return 0;
  for (i = 0u; i < sizeof(header); ++i) ((unsigned char *)&header)[i] = p[i];
  return header.Magic == APPLE_AGX_G4_PRIVATE_MAGIC &&
         header.Version == APPLE_AGX_G4_PRIVATE_VERSION_COMPUTE;
}

static inline int AppleAgxG4ComposeHeaderV3(APPLE_AGX_G4_PRIVATE_HEADER_V3 *header,
    const APPLE_AGX_G4_NATIVE_RENDER *render, unsigned long long command_va,
    unsigned command_bytes, unsigned color_format,
    const APPLE_AGX_G4_PROCESS_RANGE ranges[9],
    const APPLE_AGX_G4_PRIVATE_LEASE *lease) {
  if (!header || !lease || !lease->ManagerId || !lease->ManagerGeneration ||
      !lease->SceneId || !lease->SceneGeneration ||
      !AppleAgxG4ComposeHeaderV2(&header->V2,render,command_va,command_bytes,
                               color_format,ranges)) return 0;
  header->V2.Base.Version=APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA;
  header->V2.Base.HeaderBytes=(unsigned short)sizeof(*header);
  header->Lease=*lease;
  return 1;
}

/* D3D-G1: the v5 header from a composed v3 header (its process ranges, color
 * format and scene lease) and the compute preemption buffer. */
static inline int AppleAgxG4ComposeHeaderV5(APPLE_AGX_G4_PRIVATE_HEADER_V5 *header,
    const APPLE_AGX_G4_PRIVATE_HEADER_V3 *v3, unsigned long long command_va,
    unsigned command_bytes, const APPLE_AGX_G4_PROCESS_RANGE *preemption) {
  if (!header || !v3 || !preemption || !preemption->Bytes ||
      !v3->Lease.ManagerId || !v3->Lease.ManagerGeneration ||
      !v3->Lease.SceneId || !v3->Lease.SceneGeneration) return 0;
  header->V3 = *v3;
  header->V3.V2.Base.Magic = APPLE_AGX_G4_PRIVATE_MAGIC;
  header->V3.V2.Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_RENDER_COMPUTE;
  header->V3.V2.Base.HeaderBytes = (unsigned short)sizeof(*header);
  header->V3.V2.Base.CommandVa = command_va;
  header->V3.V2.Base.CommandBytes = command_bytes;
  header->Preemption = *preemption;
  return 1;
}

typedef enum {
  AppleAgxG4ParseOk = 0,
  AppleAgxG4ParseInvalid,
  AppleAgxG4ParseUnsupported,
  AppleAgxG4ParseUnmapped
} APPLE_AGX_G4_PARSE_RESULT;

typedef int (*APPLE_AGX_G4_ACCESS)(void *Context, unsigned long long GpuVa,
                                   unsigned int Bytes, int Write);

typedef enum {
  AppleAgxG4AccessProcess = 1,
  AppleAgxG4AccessCpuEnvelope = 2,
  AppleAgxG4AccessAttachment = 3,
  AppleAgxG4AccessRender = 4,
  /* G2: compute envelope: CDM control stream, sampler heap, helper data,
   * USC helper program, compute preemption buffer. */
  AppleAgxG4AccessComputeStream = 5,
  AppleAgxG4AccessSamplerHeap = 6,
  AppleAgxG4AccessComputePreemption = 7,
  AppleAgxG4AccessTimestamp = 8
} APPLE_AGX_G4_ACCESS_KIND;
typedef enum {
  AppleAgxG4FailureNone = 0,
  AppleAgxG4FailureAccess = 1,
  AppleAgxG4FailureOutput = 2,
  /* Ordinal = the rule number of apple_agx_g4_render_rules.h (Kind render),
   * or the process range of the wrong size (Kind process). */
  AppleAgxG4FailureRule = 3
} APPLE_AGX_G4_FAILURE_SUBSITE;
typedef struct {
  unsigned int Subsite, Kind, Ordinal;
  unsigned long long Va;
  unsigned int Bytes, Write;
} APPLE_AGX_G4_FAILURE;
typedef int (*APPLE_AGX_G4_ACCESS_EX)(void *Context,
    unsigned long long GpuVa, unsigned int Bytes, int Write,
    APPLE_AGX_G4_ACCESS_KIND Kind, unsigned int Ordinal);

/* A parsed envelope is framed and mapped, and a render in it (version 2 and
 * later, 1..10 attachments) meets every rule a scene is built against
 * (apple_agx_g4_render_rules.h). */
typedef struct {
  const unsigned char *Native;
  const unsigned char *Render;
  const APPLE_AGX_G4_ATTACHMENT *Attachments;
  unsigned int CommandBytes;
  unsigned int RenderBytes;
  unsigned int AttachmentCount;
  unsigned long long CommandVa;
  unsigned int ColorFormat;
  APPLE_AGX_G4_PROCESS_RANGE Process[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  APPLE_AGX_G4_PRIVATE_LEASE Lease;
  /* Set by the KMD, never parsed: TVB blocks backed at the start of
   * Process[2] (0: all of Process[2]). */
  unsigned int HeapBlocks;
  /* D3D-G1 (v5): the compute command the render waits on. */
  int HasCompute;
  APPLE_AGX_G4_NATIVE_COMPUTE Compute;
  APPLE_AGX_G4_PROCESS_RANGE Preemption;
  /* OV5: the render header named no compute-subqueue wait (CdmBarrier
   * NONE, VdmBarrier 0, no compute command), admitted only under
   * APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT. */
  int TaIndependent;
} APPLE_AGX_G4_SUBMIT_VIEW;

/* G2: a validated compute envelope. */
typedef struct {
  const unsigned char *Native;
  APPLE_AGX_G4_NATIVE_COMPUTE Compute;
  APPLE_AGX_G4_PROCESS_RANGE Preemption;
  unsigned int CommandBytes;
  unsigned long long CommandVa;
  /* OV2: the command named no render-subqueue wait (VdmBarrier NONE),
   * admitted only under APPLE_AGX_G4_PARSE_INDEPENDENT_SUBQUEUE. */
  int Independent;
  /* C2a: the header carried APPLE_AGX_G4_COMPUTE_PRIVATE_ONLY, admitted
   * only under APPLE_AGX_G4_PARSE_PRIVATE_ONLY. */
  int PrivateOnly;
} APPLE_AGX_G4_COMPUTE_VIEW;

/* G2: validate a compute envelope: header, the native compute command
 * (flags 0, no helper program, no timestamps: unsupported until the KMD
 * owns them), a mapped CDM control stream [base, end), a mapped sampler
 * heap when samplers are used, and a mapped writable preemption buffer of
 * at least PreemptBytes that overlaps neither the command nor the stream. */
APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseComputeEx(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, unsigned int PreemptBytes,
    APPLE_AGX_G4_ACCESS_EX Access, void *AccessContext,
    APPLE_AGX_G4_COMPUTE_VIEW *View, APPLE_AGX_G4_FAILURE *Failure);

/* OV2 (AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE): Asahi
 * DRM_ASAHI_BARRIER_NONE, a per-command barrier field naming no wait. */
#define APPLE_AGX_G4_BARRIER_NONE 0xffffu
/* OV2: AppleAgxG4ParseComputeFlagsEx flags. INDEPENDENT_SUBQUEUE (the KMD
 * passes it only while it reports the device feature) admits VdmBarrier =
 * APPLE_AGX_G4_BARRIER_NONE on the envelope's compute command (its first
 * and only one; CdmBarrier stays 0) and sets View->Independent. Unknown
 * flags are invalid. AppleAgxG4ParseComputeEx is this with Flags 0. */
#define APPLE_AGX_G4_PARSE_INDEPENDENT_SUBQUEUE 0x1u
/* C2a: PRIVATE_ONLY (passed only while the KMD reports
 * AGX_WIN32_DEVICE_FEATURE_PRIVATE_ONLY_COMPUTE) admits header Base.Reserved
 * = APPLE_AGX_G4_COMPUTE_PRIVATE_ONLY and sets View->PrivateOnly; any other
 * nonzero value stays invalid. (0x2 is a render parse flag.) */
#define APPLE_AGX_G4_PARSE_PRIVATE_ONLY 0x4u
/* The KMD maps this to its device-feature state (render_ov2.h); elsewhere
 * (host replays of single KMD functions) no flag is passed. */
#ifndef ADMISSION_G4_COMPUTE_PARSE_FLAGS
#define ADMISSION_G4_COMPUTE_PARSE_FLAGS(adapter) 0u
#endif
APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseComputeFlagsEx(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, unsigned int PreemptBytes, unsigned int Flags,
    APPLE_AGX_G4_ACCESS_EX Access, void *AccessContext,
    APPLE_AGX_G4_COMPUTE_VIEW *View, APPLE_AGX_G4_FAILURE *Failure);

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmit(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, APPLE_AGX_G4_ACCESS Access, void *AccessContext,
    APPLE_AGX_G4_SUBMIT_VIEW *View);
/* D3D-G1: like AppleAgxG4ParseSubmitEx, and also admits a v5 envelope: one
 * compute command (validated as by AppleAgxG4ParseComputeEx, preemption buffer
 * of at least PreemptBytes), optional attachments, then the render, which
 * must name the compute as its CDM barrier (vdm NONE, cdm 1). A v1-v3 render
 * parses as with AppleAgxG4ParseSubmitEx (HasCompute 0). */
APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitComputeEx(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, unsigned int PreemptBytes,
    APPLE_AGX_G4_ACCESS_EX Access, void *AccessContext,
    APPLE_AGX_G4_SUBMIT_VIEW *View, APPLE_AGX_G4_FAILURE *Failure);

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitEx(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, APPLE_AGX_G4_ACCESS_EX Access,
    void *AccessContext, APPLE_AGX_G4_SUBMIT_VIEW *View,
    APPLE_AGX_G4_FAILURE *Failure);

/* OV5 (AGX_WIN32_DEVICE_FEATURE_RENDER_TA_INDEPENDENT): render parse flags.
 * RENDER_TA_INDEPENDENT (the KMD passes it only while it reports the device
 * feature) admits a render header with CdmBarrier =
 * APPLE_AGX_G4_BARRIER_NONE and VdmBarrier 0 in a packet without a compute
 * command, and sets View->TaIndependent. Without it that header is
 * AppleAgxG4ParseInvalid, as is CdmBarrier NONE after a compute command.
 * Unknown flags are invalid. The *Ex entry points are these with Flags 0. */
#define APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT 0x2u
/* The KMD maps this to its device-feature state (render_ov5.h); elsewhere
 * (host replays of single KMD functions) no flag is passed. */
#ifndef ADMISSION_G4_RENDER_PARSE_FLAGS
#define ADMISSION_G4_RENDER_PARSE_FLAGS(adapter) 0u
#endif
APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitFlagsEx(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, unsigned int Flags, APPLE_AGX_G4_ACCESS_EX Access,
    void *AccessContext, APPLE_AGX_G4_SUBMIT_VIEW *View,
    APPLE_AGX_G4_FAILURE *Failure);
APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitComputeFlagsEx(
    const void *PrivateData, unsigned int PrivateCapacity,
    unsigned int UmdPrivateBytes, unsigned long long DmaVa,
    unsigned int DmaBytes, unsigned int PreemptBytes, unsigned int Flags,
    APPLE_AGX_G4_ACCESS_EX Access, void *AccessContext,
    APPLE_AGX_G4_SUBMIT_VIEW *View, APPLE_AGX_G4_FAILURE *Failure);

#endif
