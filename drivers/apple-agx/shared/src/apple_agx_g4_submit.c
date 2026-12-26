#include "apple_agx_g4_submit.h"
#include "apple_agx_g4_render_rules.h"
#include <string.h>

typedef char agx4_header_size[(sizeof(APPLE_AGX_G4_PRIVATE_HEADER) == 24u) ? 1 : -1];
typedef char agx4_native_header_size[(sizeof(APPLE_AGX_G4_NATIVE_HEADER) == 8u) ? 1 : -1];
typedef char agx4_attachment_size[(sizeof(APPLE_AGX_G4_ATTACHMENT) == 24u) ? 1 : -1];
typedef char agx4_render_size[(sizeof(APPLE_AGX_G4_NATIVE_RENDER) == 240u) ? 1 : -1];
typedef char agx4_process_range_size[(sizeof(APPLE_AGX_G4_PROCESS_RANGE) == 16u) ? 1 : -1];
typedef char agx4_private_v2_size[(sizeof(APPLE_AGX_G4_PRIVATE_HEADER_V2) == 168u) ? 1 : -1];
/* G2: drm_asahi_cmd_compute is 64 bytes (4+4+8+8+8, helper 16, ts 16). */
typedef char agx4_compute_size[(sizeof(APPLE_AGX_G4_NATIVE_COMPUTE) == 64u) ? 1 : -1];
typedef char agx4_compute_header_size[(sizeof(APPLE_AGX_G4_PRIVATE_HEADER_COMPUTE) == 40u) ? 1 : -1];
typedef char agx4_compute_envelope_size[(sizeof(APPLE_AGX_G4_COMPUTE_ENVELOPE) == 112u) ? 1 : -1];

static int valid_va(unsigned long long va, unsigned long long bytes) {
  return va >= 0x10000ULL && va < (1ULL << 39) && bytes &&
         bytes <= (1ULL << 39) - va;
}

/* The firmware's 32-bit USC fields are offsets from the process USC
 * execution base. Low six bits carry pipeline flags, not address bits. */
static unsigned long long usc_va(unsigned int packed) {
  return packed ? APPLE_AGX_G4_USC_EXECUTION_BASE + (packed & ~63u) : 0ULL;
}

typedef struct {
  APPLE_AGX_G4_ACCESS Old;
  APPLE_AGX_G4_ACCESS_EX Typed;
  void *Context;
  APPLE_AGX_G4_FAILURE *Failure;
  unsigned int Ordinal;
} AGX4_ACCESS_STATE;

static int check_access(AGX4_ACCESS_STATE *state, unsigned long long va,
    unsigned int bytes, int write, APPLE_AGX_G4_ACCESS_KIND kind) {
  unsigned int ordinal = state->Ordinal++;
  int accepted = state->Typed ? state->Typed(state->Context, va, bytes,
      write, kind, ordinal) : state->Old(state->Context, va, bytes, write);
  if (!accepted && state->Failure) {
    state->Failure->Subsite = AppleAgxG4FailureAccess;
    state->Failure->Kind = kind;
    state->Failure->Ordinal = ordinal;
    state->Failure->Va = va;
    state->Failure->Bytes = bytes;
    state->Failure->Write = write != 0;
  }
  return accepted;
}

/* A rule no scene can be built against: named in the submit receipt. */
static APPLE_AGX_G4_PARSE_RESULT refuse_rule(AGX4_ACCESS_STATE *state,
    APPLE_AGX_G4_ACCESS_KIND kind, unsigned int rule) {
  if (state->Failure) {
    state->Failure->Subsite = AppleAgxG4FailureRule;
    state->Failure->Kind = kind;
    state->Failure->Ordinal = rule;
  }
  return AppleAgxG4ParseInvalid;
}

/* The rules only the parser has: words the builder copies unseen. */
static unsigned int parser_rule(const APPLE_AGX_G4_NATIVE_RENDER *render) {
  /* Mesa and hk upload the scissor and depth-bias arrays at 64 bytes. */
  if (render->IspScissorBase & 63ULL) return AppleAgxG4RuleScissorAlign;
  if (render->IspDbiasBase & 63ULL) return AppleAgxG4RuleDbiasAlign;
  /* ISP_ZLS_PIXELS: two 15-bit fields, size - 1, nothing above them. */
  if ((render->IspZlsPixels & 0x7fffu) >= 16384u ||
      ((render->IspZlsPixels >> 15) & 0x7fffu) >= 16384u ||
      (render->IspZlsPixels >> 30) != 0u) return AppleAgxG4RuleZlsPixels;
  /* The sampler heap as a compute command names it. */
  if (render->SamplerCount > APPLE_AGX_G4_MAX_SAMPLERS)
    return AppleAgxG4RuleSamplerCount;
  if ((render->SamplerCount != 0u) != (render->SamplerHeap != 0ULL))
    return AppleAgxG4RuleSamplerPair;
  /* A helper program and its scratch argument come together. */
  if ((render->FragmentHelper.Binary == 0u) !=
      (render->FragmentHelper.Data == 0ULL))
    return AppleAgxG4RuleFragmentHelper;
  return 0u;
}

static APPLE_AGX_G4_PARSE_RESULT validate_render(
    const unsigned char *data, AGX4_ACCESS_STATE *access) {
  APPLE_AGX_G4_NATIVE_RENDER render;
  struct address {
    unsigned long long Va; unsigned int Bytes; int Write;
  } addresses[19];
  unsigned int index, count = 0u, rule;
  unsigned long long timestamp_va;
#define AGX4_RANGE(value, bytes, write) do { \
  addresses[count].Va = (value); addresses[count].Bytes = (bytes); \
  addresses[count].Write = (write); ++count; \
} while (0)
#define AGX4_ADDRESS(value, write) AGX4_RANGE(value, 1u, write)
  memcpy(&render, data, sizeof(render));
  if ((render.Flags & ~((1u << 0) | (1u << 1) | (1u << 2) |
                        (1u << 18))) != 0u ||
      !render.WidthPx || !render.HeightPx ||
      render.WidthPx > 16384u || render.HeightPx > 16384u ||
      !render.Layers || render.Layers > 2048u ||
      !((render.UtileWidthPx == 32u && render.UtileHeightPx == 32u) ||
        (render.UtileWidthPx == 32u && render.UtileHeightPx == 16u) ||
        (render.UtileWidthPx == 16u && render.UtileHeightPx == 16u)) ||
      (render.Samples != 1u && render.Samples != 2u &&
       render.Samples != 4u) ||
      /* EXP1287: zero bytes only for a single-sampled render (Mesa). */
      (!render.SampleSizeBytes && render.Samples != 1u))
    return AppleAgxG4ParseInvalid;
  rule = parser_rule(&render);
  if (rule) return refuse_rule(access, AppleAgxG4AccessRender, rule);
  if (render.TimestampsVertex.StartHandle ||
      render.TimestampsVertex.EndHandle)
    return AppleAgxG4ParseUnsupported;
  if (render.TimestampsVertex.StartOffset ||
      render.TimestampsVertex.EndOffset)
    return AppleAgxG4ParseInvalid;
  timestamp_va = AppleAgxG4TimestampPublishVa(&render.TimestampsFragment);
  if (!timestamp_va) {
    if (render.TimestampsFragment.StartHandle ||
        render.TimestampsFragment.EndHandle)
      return AppleAgxG4ParseUnsupported;
    if (render.TimestampsFragment.StartOffset ||
        render.TimestampsFragment.EndOffset)
      return AppleAgxG4ParseInvalid;
  } else if (!check_access(access, timestamp_va, 8u, 1,
                          AppleAgxG4AccessTimestamp)) {
    return AppleAgxG4ParseUnmapped;
  }
  AGX4_ADDRESS(render.VdmCtrlStreamBase, 0);
  AGX4_ADDRESS(usc_va(render.VertexHelper.Binary), 0);
  AGX4_ADDRESS(render.VertexHelper.Data, 0);
  AGX4_ADDRESS(usc_va(render.FragmentHelper.Binary), 0);
  AGX4_ADDRESS(render.FragmentHelper.Data, 0);
  AGX4_ADDRESS(render.IspScissorBase, 0);
  AGX4_ADDRESS(render.IspDbiasBase, 0);
  /* D3D-G3: the ISP may write every slot of the occlusion heap. */
  if (render.IspOclQryBase & 7ULL) return AppleAgxG4ParseInvalid;
  AGX4_RANGE(render.IspOclQryBase, APPLE_AGX_G4_OCCLUSION_HEAP_BYTES, 1);
  AGX4_ADDRESS(render.Depth.Base, 1);
  AGX4_ADDRESS(render.Depth.CompBase, 1);
  AGX4_ADDRESS(render.Stencil.Base, 1);
  AGX4_ADDRESS(render.Stencil.CompBase, 1);
  AGX4_RANGE(render.SamplerHeap,
             render.SamplerCount * APPLE_AGX_G4_SAMPLER_BYTES, 0);
  AGX4_ADDRESS(usc_va(render.Bg.Usc), 0);
  AGX4_ADDRESS(usc_va(render.Eot.Usc), 0);
  AGX4_ADDRESS(usc_va(render.PartialBg.Usc), 0);
  AGX4_ADDRESS(usc_va(render.PartialEot.Usc), 0);
#undef AGX4_ADDRESS
#undef AGX4_RANGE
  for (index = 0u; index < count; ++index) {
    if (!addresses[index].Va) {
      if (index == 0u) return AppleAgxG4ParseInvalid;
      continue;
    }
    if (!valid_va(addresses[index].Va, addresses[index].Bytes))
      return AppleAgxG4ParseInvalid;
    if (!check_access(access, addresses[index].Va, addresses[index].Bytes,
                addresses[index].Write, AppleAgxG4AccessRender))
      return AppleAgxG4ParseUnmapped;
  }
  return AppleAgxG4ParseOk;
}

static int ranges_overlap(unsigned long long a, unsigned long long a_bytes,
                          unsigned long long b, unsigned long long b_bytes) {
  return a < b + b_bytes && b < a + a_bytes;
}

/* The fields of a native compute command and its preemption buffer: no
 * access checks (a standalone compute envelope runs them after the whole
 * envelope is proven well formed). */
static APPLE_AGX_G4_PARSE_RESULT validate_compute_fields(
    const APPLE_AGX_G4_NATIVE_COMPUTE *compute,
    const APPLE_AGX_G4_PROCESS_RANGE *preemption, unsigned int preempt_bytes,
    unsigned long long dma_va, unsigned int dma_bytes) {
  unsigned long long stream_bytes;
  if (compute->Flags != 0u)
    return AppleAgxG4ParseInvalid;
  /* EXP1339: a helper program (compute scratch) runs as Asahi
   * queue/compute.rs passes it: program and scratch argument together, its
   * configuration only with a program (Mesa: preamble scratch << 16, which
   * may be 0). */
  if ((compute->Helper.Binary == 0u) != (compute->Helper.Data == 0ULL) ||
      (compute->Helper.Binary == 0u && compute->Helper.Cfg != 0u) ||
      (compute->Helper.Binary &&
       (!valid_va(usc_va(compute->Helper.Binary), 1u) ||
        !valid_va(compute->Helper.Data, 1u))))
    return AppleAgxG4ParseInvalid;
  /* GPU timestamps (T1): a request per end, recorded in the KMD block. */
  if (!AppleAgxG4TimestampPublishVa(&compute->Timestamps) &&
      (compute->Timestamps.StartHandle > APPLE_AGX_G4_TIMESTAMP_REQUEST ||
      compute->Timestamps.EndHandle > APPLE_AGX_G4_TIMESTAMP_REQUEST ||
      compute->Timestamps.StartOffset || compute->Timestamps.EndOffset))
    return AppleAgxG4ParseInvalid;
  if (compute->CdmCtrlStreamBase >= compute->CdmCtrlStreamEnd ||
      (compute->CdmCtrlStreamBase & 3ULL) || (compute->CdmCtrlStreamEnd & 3ULL))
    return AppleAgxG4ParseInvalid;
  stream_bytes = compute->CdmCtrlStreamEnd - compute->CdmCtrlStreamBase;
  if (stream_bytes > APPLE_AGX_G4_CDM_STREAM_MAX_BYTES ||
      !valid_va(compute->CdmCtrlStreamBase, stream_bytes) ||
      compute->SamplerCount > APPLE_AGX_G4_MAX_SAMPLERS ||
      (compute->SamplerCount != 0u) != (compute->SamplerHeap != 0ULL) ||
      (compute->SamplerHeap && !valid_va(compute->SamplerHeap,
          (unsigned long long)compute->SamplerCount * APPLE_AGX_G4_SAMPLER_BYTES)))
    return AppleAgxG4ParseInvalid;
  if (preemption->Reserved || preemption->Bytes < preempt_bytes ||
      (preemption->Va & 0xffffULL) || (preemption->Bytes & 0xffffu) ||
      !valid_va(preemption->Va, preemption->Bytes) ||
      ranges_overlap(preemption->Va, preemption->Bytes, dma_va, dma_bytes) ||
      ranges_overlap(preemption->Va, preemption->Bytes,
                     compute->CdmCtrlStreamBase, stream_bytes))
    return AppleAgxG4ParseInvalid;
  return AppleAgxG4ParseOk;
}

/* The mappings a native compute command needs (stream, sampler heap,
 * writable preemption buffer), after validate_compute_fields. */
static APPLE_AGX_G4_PARSE_RESULT validate_compute_access(
    const APPLE_AGX_G4_NATIVE_COMPUTE *compute,
    const APPLE_AGX_G4_PROCESS_RANGE *preemption, AGX4_ACCESS_STATE *state) {
  unsigned long long stream_bytes =
      compute->CdmCtrlStreamEnd - compute->CdmCtrlStreamBase;
  unsigned long long timestamp_va =
      AppleAgxG4TimestampPublishVa(&compute->Timestamps);
  if (!check_access(state, compute->CdmCtrlStreamBase, (unsigned int)stream_bytes,
                    0, AppleAgxG4AccessComputeStream) ||
      (compute->SamplerCount &&
       !check_access(state, compute->SamplerHeap,
                     compute->SamplerCount * APPLE_AGX_G4_SAMPLER_BYTES, 0,
                     AppleAgxG4AccessSamplerHeap)) ||
      (compute->Helper.Binary &&
       (!check_access(state, usc_va(compute->Helper.Binary), 1u, 0,
                      AppleAgxG4AccessComputeStream) ||
        !check_access(state, compute->Helper.Data, 1u, 0,
                      AppleAgxG4AccessComputeStream))) ||
      (timestamp_va && !check_access(state, timestamp_va, 8u, 1,
                                     AppleAgxG4AccessTimestamp)) ||
      !check_access(state, preemption->Va, preemption->Bytes, 1,
                    AppleAgxG4AccessComputePreemption))
    return AppleAgxG4ParseUnmapped;
  return AppleAgxG4ParseOk;
}

static APPLE_AGX_G4_PARSE_RESULT parse_submit(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, unsigned int preempt_bytes, unsigned int flags,
    AGX4_ACCESS_STATE *access, APPLE_AGX_G4_SUBMIT_VIEW *view) {
  APPLE_AGX_G4_PRIVATE_HEADER header;
  APPLE_AGX_G4_PRIVATE_HEADER_V2 header_v2 = {0};
  APPLE_AGX_G4_PRIVATE_HEADER_V3 header_v3 = {0};
  APPLE_AGX_G4_PRIVATE_HEADER_V5 header_v5 = {0};
  APPLE_AGX_G4_NATIVE_HEADER native_header;
  APPLE_AGX_G4_NATIVE_COMPUTE compute = {0};
  const unsigned char *bytes = (const unsigned char *)private_data;
  unsigned int position = 0u, start = 0u, index, attachments = 0u;
  int with_compute, ta_independent = 0;
  const APPLE_AGX_G4_ATTACHMENT *attachment_base = 0;
  if (view != 0) memset(view, 0, sizeof(*view));
  if (access && access->Failure) memset(access->Failure, 0, sizeof(*access->Failure));
  if (!private_data || !view || !access || (!access->Old && !access->Typed) ||
      (flags & ~APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT) != 0u ||
      private_capacity < sizeof(header) ||
      umd_private_bytes < sizeof(header) ||
      umd_private_bytes > private_capacity ||
      dma_bytes == 0u || dma_bytes > APPLE_AGX_G4_NATIVE_MAX_BYTES ||
      !valid_va(dma_va, dma_bytes)) return AppleAgxG4ParseInvalid;
  memcpy(&header, bytes, sizeof(header));
  with_compute = header.Version == APPLE_AGX_G4_PRIVATE_VERSION_RENDER_COMPUTE;
  /* D3D-G1: only the v5 entry point (which knows the KMD's preemption
   * requirement) admits a render carrying a compute command. */
  if (header.Magic == APPLE_AGX_G4_PRIVATE_MAGIC && with_compute && !preempt_bytes)
    return AppleAgxG4ParseUnsupported;
  /* No scene can be built from a version 1 envelope: it names no colour class
   * and no process ranges. The KMD's submit entry refuses it here. */
  if (header.Magic == APPLE_AGX_G4_PRIVATE_MAGIC && preempt_bytes &&
      header.Version == APPLE_AGX_G4_PRIVATE_VERSION)
    return AppleAgxG4ParseUnsupported;
  if (header.Magic != APPLE_AGX_G4_PRIVATE_MAGIC ||
      (header.Version != APPLE_AGX_G4_PRIVATE_VERSION &&
       header.Version != APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA &&
       header.Version != APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA &&
       !with_compute) ||
      header.HeaderBytes != (with_compute ? sizeof(header_v5) :
          header.Version == APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA ?
          sizeof(header_v3) : header.Version ==
          APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA ?
          sizeof(header_v2) : sizeof(header)) ||
      (header.Version == APPLE_AGX_G4_PRIVATE_VERSION &&
       header.Reserved != 0u) ||
      header.CommandVa != dma_va || header.CommandBytes != dma_bytes ||
      umd_private_bytes != (unsigned int)header.HeaderBytes + dma_bytes)
    return AppleAgxG4ParseInvalid;
  if (header.Version >= APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA) {
    if (!AppleAgxG4ColorClassValid(header.Reserved))
      return AppleAgxG4ParseUnsupported;
    if (umd_private_bytes < sizeof(header_v2))
      return AppleAgxG4ParseInvalid;
    memcpy(&header_v2, bytes, sizeof(header_v2));
    if (header.Version == APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA || with_compute) {
      if (umd_private_bytes < (with_compute ? sizeof(header_v5) : sizeof(header_v3)))
        return AppleAgxG4ParseInvalid;
      memcpy(&header_v3,bytes,sizeof(header_v3));
      if (with_compute) memcpy(&header_v5,bytes,sizeof(header_v5));
      if (!header_v3.Lease.ManagerId || !header_v3.Lease.ManagerGeneration ||
          !header_v3.Lease.SceneId || !header_v3.Lease.SceneGeneration)
        return AppleAgxG4ParseInvalid;
    }
    for (index = 0u; index < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++index) {
      const APPLE_AGX_G4_PROCESS_RANGE *range = &header_v2.Process[index];
      if (range->Reserved || !range->Bytes ||
          (range->Va & 0xffffULL) || (range->Bytes & 0xffffu) ||
          !valid_va(range->Va, range->Bytes))
        return AppleAgxG4ParseInvalid;
      if (range->Va < dma_va + dma_bytes &&
          dma_va < range->Va + range->Bytes)
        return AppleAgxG4ParseInvalid;
      for (unsigned int earlier = 0u; earlier < index; ++earlier) {
        const APPLE_AGX_G4_PROCESS_RANGE *other =
            &header_v2.Process[earlier];
        if (range->Va < other->Va + other->Bytes &&
            other->Va < range->Va + range->Bytes)
          return AppleAgxG4ParseInvalid;
      }
      if (!check_access(access, range->Va, range->Bytes, 1,
              AppleAgxG4AccessProcess))
        return AppleAgxG4ParseUnmapped;
    }
  }
  if (!check_access(access, dma_va, dma_bytes, 0,
          AppleAgxG4AccessCpuEnvelope))
    return AppleAgxG4ParseUnmapped;
  bytes += header.HeaderBytes;
  if (dma_bytes < sizeof(native_header)) return AppleAgxG4ParseInvalid;
  if (with_compute) {
    APPLE_AGX_G4_PARSE_RESULT compute_result;
    /* The compute command comes first and waits on the previous
     * submission on both queues (Asahi agx_cmd_header(true, 0, 0)). */
    memcpy(&native_header, bytes, sizeof(native_header));
    if (native_header.Type != APPLE_AGX_G4_COMPUTE ||
        native_header.Size != sizeof(compute) ||
        native_header.VdmBarrier != 0u || native_header.CdmBarrier != 0u ||
        dma_bytes - sizeof(native_header) < sizeof(compute))
      return AppleAgxG4ParseInvalid;
    memcpy(&compute, bytes + sizeof(native_header), sizeof(compute));
    /* A render publishes its fragment end once; its compute prelude does
     * not represent this batch's completion. Legacy request fields retain
     * their existing contract. */
    if (compute.Timestamps.StartHandle == APPLE_AGX_G4_TIMESTAMP_PUBLISH)
      return AppleAgxG4ParseInvalid;
    compute_result = validate_compute_fields(&compute, &header_v5.Preemption,
        preempt_bytes, dma_va, dma_bytes);
    if (compute_result == AppleAgxG4ParseOk)
      compute_result = validate_compute_access(&compute, &header_v5.Preemption, access);
    if (compute_result != AppleAgxG4ParseOk) return compute_result;
    start = sizeof(native_header) + sizeof(compute);
    if (dma_bytes - start < sizeof(native_header)) return AppleAgxG4ParseInvalid;
  }
  position = start;
  memcpy(&native_header, bytes + start, sizeof(native_header));
  if (native_header.Type == APPLE_AGX_G4_FRAGMENT_ATTACHMENTS) {
    if (native_header.VdmBarrier != 0xffffu ||
        native_header.CdmBarrier != 0xffffu ||
        native_header.Size % sizeof(APPLE_AGX_G4_ATTACHMENT) != 0u ||
        native_header.Size > dma_bytes - start - sizeof(native_header))
      return AppleAgxG4ParseInvalid;
    attachments = native_header.Size / sizeof(APPLE_AGX_G4_ATTACHMENT);
    attachment_base = (const APPLE_AGX_G4_ATTACHMENT *)(bytes + start + sizeof(native_header));
    for (index = 0u; index < attachments; ++index) {
      APPLE_AGX_G4_ATTACHMENT attachment;
      memcpy(&attachment, (const unsigned char *)attachment_base +
              index * sizeof(attachment), sizeof(attachment));
      if (attachment.Pad || attachment.Flags ||
          attachment.Size > 0xffffffffULL ||
          !valid_va(attachment.Pointer, attachment.Size))
        return AppleAgxG4ParseInvalid;
      if (!check_access(access, attachment.Pointer,
                  (unsigned int)attachment.Size, 1, AppleAgxG4AccessAttachment))
        return AppleAgxG4ParseUnmapped;
    }
    position = start + sizeof(native_header) + native_header.Size;
    if (dma_bytes - position < sizeof(native_header))
      return AppleAgxG4ParseInvalid;
    memcpy(&native_header, bytes + position, sizeof(native_header));
  }
  if (native_header.Type != APPLE_AGX_G4_RENDER)
    return AppleAgxG4ParseUnsupported;
  /* A render that follows its compute waits on it (vdm NONE, cdm 1);
   * otherwise it waits on the previous submission (0, 0). OV5: a render
   * without a compute command may name no compute-subqueue wait (0, NONE)
   * only under APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT; the KMD then moves
   * that wait from its TA to its 3D ring. Without the flag it is invalid. */
  if (!with_compute && native_header.VdmBarrier == 0u &&
      native_header.CdmBarrier == APPLE_AGX_G4_BARRIER_NONE &&
      (flags & APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT) != 0u)
    ta_independent = 1;
  if (native_header.Size != sizeof(APPLE_AGX_G4_NATIVE_RENDER) ||
      native_header.VdmBarrier != (with_compute ? 0xffffu : 0u) ||
      (native_header.CdmBarrier != (with_compute ? 1u : 0u) && !ta_independent) ||
      dma_bytes - position != sizeof(native_header) + native_header.Size)
    return AppleAgxG4ParseInvalid;
  {
    APPLE_AGX_G4_PARSE_RESULT render_result = validate_render(
        bytes + position + sizeof(native_header), access);
    if (render_result != AppleAgxG4ParseOk) return render_result;
  }
  if (header.Version >= APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA) {
    APPLE_AGX_G4_NATIVE_RENDER render;
    unsigned int required[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
    memcpy(&render, bytes + position + sizeof(native_header), sizeof(render));
    if (!AppleAgxG4ProcessRequiredBytes(&render, required))
      return AppleAgxG4ParseInvalid;
    for (index = 0u; index < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++index)
      if (header_v2.Process[index].Bytes < required[index])
        return AppleAgxG4ParseInvalid;
    if (header_v2.Process[APPLE_AGX_G4_HEAP_RANGE].Bytes !=
        APPLE_AGX_G4_HEAP_RANGE_BYTES)
      return refuse_rule(access, AppleAgxG4AccessProcess,
                         APPLE_AGX_G4_HEAP_RANGE);
    /* The scene is built around attachment 0. A count of 0 or above the
     * firmware's list is the caller's refusal, as before. */
    if (attachments != 0u && attachments <= APPLE_AGX_G4_MAX_ATTACHMENTS) {
      APPLE_AGX_G4_ATTACHMENT first;
      unsigned int rule;
      memcpy(&first, attachment_base, sizeof(first));
      rule = AppleAgxG4RenderRefusal(&render, header.Reserved, &first);
      if (rule) return refuse_rule(access, AppleAgxG4AccessRender, rule);
    }
  }
  view->Lease = header_v3.Lease;
  view->Native = bytes;
  view->Render = bytes + position + sizeof(native_header);
  view->Attachments = attachment_base;
  view->CommandBytes = dma_bytes;
  view->RenderBytes = native_header.Size;
  view->AttachmentCount = attachments;
  view->CommandVa = dma_va;
  view->ColorFormat = header.Version >=
      APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA ? header.Reserved : 0u;
  if (header.Version >= APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA)
    memcpy(view->Process, header_v2.Process, sizeof(view->Process));
  if (with_compute) {
    view->HasCompute = 1;
    view->Compute = compute;
    view->Preemption = header_v5.Preemption;
  }
  view->TaIndependent = ta_independent;
  return AppleAgxG4ParseOk;
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmit(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, APPLE_AGX_G4_ACCESS access, void *context,
    APPLE_AGX_G4_SUBMIT_VIEW *view) {
  AGX4_ACCESS_STATE state = {0};
  state.Old = access;
  state.Context = context;
  return parse_submit(private_data, private_capacity, umd_private_bytes,
      dma_va, dma_bytes, 0u, 0u, &state, view);
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitEx(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, APPLE_AGX_G4_ACCESS_EX access, void *context,
    APPLE_AGX_G4_SUBMIT_VIEW *view, APPLE_AGX_G4_FAILURE *failure) {
  return AppleAgxG4ParseSubmitFlagsEx(private_data, private_capacity,
      umd_private_bytes, dma_va, dma_bytes, 0u, access, context, view, failure);
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitFlagsEx(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, unsigned int flags, APPLE_AGX_G4_ACCESS_EX access,
    void *context, APPLE_AGX_G4_SUBMIT_VIEW *view, APPLE_AGX_G4_FAILURE *failure) {
  AGX4_ACCESS_STATE state = {0};
  state.Typed = access;
  state.Context = context;
  state.Failure = failure;
  return parse_submit(private_data, private_capacity, umd_private_bytes,
      dma_va, dma_bytes, 0u, flags, &state, view);
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitComputeEx(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, unsigned int preempt_bytes,
    APPLE_AGX_G4_ACCESS_EX access, void *context,
    APPLE_AGX_G4_SUBMIT_VIEW *view, APPLE_AGX_G4_FAILURE *failure) {
  return AppleAgxG4ParseSubmitComputeFlagsEx(private_data, private_capacity,
      umd_private_bytes, dma_va, dma_bytes, preempt_bytes, 0u, access, context,
      view, failure);
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseSubmitComputeFlagsEx(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, unsigned int preempt_bytes, unsigned int flags,
    APPLE_AGX_G4_ACCESS_EX access, void *context,
    APPLE_AGX_G4_SUBMIT_VIEW *view, APPLE_AGX_G4_FAILURE *failure) {
  AGX4_ACCESS_STATE state = {0};
  if (view != 0) memset(view, 0, sizeof(*view));
  if (!preempt_bytes) return AppleAgxG4ParseInvalid;
  state.Typed = access;
  state.Context = context;
  state.Failure = failure;
  return parse_submit(private_data, private_capacity, umd_private_bytes,
      dma_va, dma_bytes, preempt_bytes, flags, &state, view);
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseComputeEx(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, unsigned int preempt_bytes,
    APPLE_AGX_G4_ACCESS_EX access, void *context,
    APPLE_AGX_G4_COMPUTE_VIEW *view, APPLE_AGX_G4_FAILURE *failure) {
  return AppleAgxG4ParseComputeFlagsEx(private_data, private_capacity,
      umd_private_bytes, dma_va, dma_bytes, preempt_bytes, 0u, access,
      context, view, failure);
}

APPLE_AGX_G4_PARSE_RESULT AppleAgxG4ParseComputeFlagsEx(
    const void *private_data, unsigned int private_capacity,
    unsigned int umd_private_bytes, unsigned long long dma_va,
    unsigned int dma_bytes, unsigned int preempt_bytes, unsigned int flags,
    APPLE_AGX_G4_ACCESS_EX access, void *context,
    APPLE_AGX_G4_COMPUTE_VIEW *view, APPLE_AGX_G4_FAILURE *failure) {
  AGX4_ACCESS_STATE state = {0};
  int independent = 0, private_only = 0;
  APPLE_AGX_G4_PRIVATE_HEADER_COMPUTE header;
  APPLE_AGX_G4_NATIVE_HEADER native_header;
  APPLE_AGX_G4_NATIVE_COMPUTE compute;
  const unsigned char *bytes = (const unsigned char *)private_data;
  state.Typed = access;
  state.Context = context;
  state.Failure = failure;
  if (view != 0) memset(view, 0, sizeof(*view));
  if (failure) memset(failure, 0, sizeof(*failure));
  if (!private_data || !view || !access || !preempt_bytes ||
      (flags & ~(APPLE_AGX_G4_PARSE_INDEPENDENT_SUBQUEUE |
                 APPLE_AGX_G4_PARSE_PRIVATE_ONLY)) != 0u ||
      private_capacity < sizeof(header) || umd_private_bytes < sizeof(header) ||
      umd_private_bytes > private_capacity ||
      dma_bytes == 0u || dma_bytes > APPLE_AGX_G4_NATIVE_MAX_BYTES ||
      !valid_va(dma_va, dma_bytes)) return AppleAgxG4ParseInvalid;
  memcpy(&header, bytes, sizeof(header));
  /* C2a: the private-only verdict, only under the flag and only this value */
  if (header.Base.Reserved == APPLE_AGX_G4_COMPUTE_PRIVATE_ONLY &&
      (flags & APPLE_AGX_G4_PARSE_PRIVATE_ONLY) != 0u)
    private_only = 1;
  if (header.Base.Magic != APPLE_AGX_G4_PRIVATE_MAGIC ||
      header.Base.Version != APPLE_AGX_G4_PRIVATE_VERSION_COMPUTE ||
      header.Base.HeaderBytes != sizeof(header) ||
      (header.Base.Reserved != 0u && !private_only) ||
      header.Base.CommandVa != dma_va || header.Base.CommandBytes != dma_bytes ||
      umd_private_bytes != (unsigned int)sizeof(header) + dma_bytes ||
      dma_bytes != sizeof(native_header) + sizeof(compute))
    return AppleAgxG4ParseInvalid;
  memcpy(&native_header, bytes + sizeof(header), sizeof(native_header));
  if (native_header.Type != APPLE_AGX_G4_COMPUTE)
    return AppleAgxG4ParseUnsupported;
  /* OV2: NONE (no wait on the render subqueue) only under the flag; the
   * compute subqueue wait stays 0 (in order behind the previous compute). */
  if (native_header.VdmBarrier == APPLE_AGX_G4_BARRIER_NONE &&
      (flags & APPLE_AGX_G4_PARSE_INDEPENDENT_SUBQUEUE) != 0u)
    independent = 1;
  if (native_header.Size != sizeof(compute) ||
      (native_header.VdmBarrier != 0u && !independent) ||
      native_header.CdmBarrier != 0u)
    return AppleAgxG4ParseInvalid;
  memcpy(&compute, bytes + sizeof(header) + sizeof(native_header), sizeof(compute));
  {
    APPLE_AGX_G4_PARSE_RESULT result = validate_compute_fields(&compute,
        &header.Preemption, preempt_bytes, dma_va, dma_bytes);
    if (result != AppleAgxG4ParseOk) return result;
    if (!check_access(&state, dma_va, dma_bytes, 0, AppleAgxG4AccessCpuEnvelope))
      return AppleAgxG4ParseUnmapped;
    result = validate_compute_access(&compute, &header.Preemption, &state);
    if (result != AppleAgxG4ParseOk) return result;
  }
  view->Native = bytes + sizeof(header);
  view->Compute = compute;
  view->Preemption = header.Preemption;
  view->CommandBytes = dma_bytes;
  view->CommandVa = dma_va;
  view->Independent = independent;
  view->PrivateOnly = private_only;
  return AppleAgxG4ParseOk;
}
