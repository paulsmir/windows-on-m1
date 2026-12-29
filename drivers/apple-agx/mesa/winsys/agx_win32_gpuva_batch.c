#include "gallium/drivers/asahi/agx_state.h"
#include "agx_win32_asahi_batch.h"
#include "agx_win32_asahi_bo.h"
#include "agx_device.h"
#include "apple_agx_g4_submit.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "util/os_time.h"
#include "util/format/u_format.h"
#include "agx_win32_lease_reclaim.h"

#ifndef APPLE_AGX_GPUVA_WINSYS
#error This batch path is only for APPLE_AGX_GPUVA_WINSYS
#endif

/* Native command bytes are duplicated verbatim for KMD validation. Kernel
 * private ranges accompany the v3 envelope. KMD owns their allocation,
 * initialization and lifetime; the UMD requests release after its fence. */
typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_V3 Header;
  unsigned char Native[APPLE_AGX_G4_NATIVE_MAX_BYTES];
} AGX_G4_PRIVATE;
_Static_assert(offsetof(AGX_G4_PRIVATE,Native)==
               sizeof(APPLE_AGX_G4_PRIVATE_HEADER_V3),
               "G4 private command header layout");
/* D3D-G1: a render batch whose draws launched compute work submits the v5
 * envelope (v3 + the compute preemption buffer) over the same command. */
typedef struct {
  APPLE_AGX_G4_PRIVATE_HEADER_V5 Header;
  unsigned char Native[APPLE_AGX_G4_NATIVE_MAX_BYTES];
} AGX_G4_PRIVATE_V5;
_Static_assert(offsetof(AGX_G4_PRIVATE_V5,Native)==
               sizeof(APPLE_AGX_G4_PRIVATE_HEADER_V5),
               "G4 render-compute private header layout");
_Static_assert(sizeof(struct drm_asahi_cmd_header)==
               sizeof(APPLE_AGX_G4_NATIVE_HEADER), "native command header");
_Static_assert(sizeof(struct drm_asahi_attachment)==
               sizeof(APPLE_AGX_G4_ATTACHMENT), "native attachment");
_Static_assert(sizeof(struct drm_asahi_cmd_render)==
               sizeof(APPLE_AGX_G4_NATIVE_RENDER), "native render layout");
_Static_assert(offsetof(struct drm_asahi_cmd_render,vdm_ctrl_stream_base)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,VdmCtrlStreamBase), "VDM VA");
_Static_assert(offsetof(struct drm_asahi_cmd_render,vertex_helper)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,VertexHelper), "vertex helper");
_Static_assert(offsetof(struct drm_asahi_cmd_render,isp_scissor_base)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,IspScissorBase), "ISP VA");
_Static_assert(offsetof(struct drm_asahi_cmd_render,depth)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,Depth), "ZLS VA");
_Static_assert(offsetof(struct drm_asahi_cmd_render,sampler_heap)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,SamplerHeap), "sampler VA");
_Static_assert(offsetof(struct drm_asahi_cmd_render,bg)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,Bg), "background USC");
_Static_assert(offsetof(struct drm_asahi_cmd_render,ts_vtx)==
               offsetof(APPLE_AGX_G4_NATIVE_RENDER,TimestampsVertex), "timestamps");
_Static_assert(sizeof(struct drm_asahi_cmd_compute)==
               sizeof(APPLE_AGX_G4_NATIVE_COMPUTE), "native compute layout");
_Static_assert(offsetof(struct drm_asahi_cmd_compute,cdm_ctrl_stream_base)==
               offsetof(APPLE_AGX_G4_NATIVE_COMPUTE,CdmCtrlStreamBase), "CDM VA");
_Static_assert(offsetof(struct drm_asahi_cmd_compute,sampler_heap)==
               offsetof(APPLE_AGX_G4_NATIVE_COMPUTE,SamplerHeap), "compute samplers");
_Static_assert(offsetof(struct drm_asahi_cmd_compute,helper)==
               offsetof(APPLE_AGX_G4_NATIVE_COMPUTE,Helper), "compute helper");
_Static_assert(offsetof(struct drm_asahi_cmd_compute,ts)==
               offsetof(APPLE_AGX_G4_NATIVE_COMPUTE,Timestamps), "compute timestamps");
_Static_assert(offsetof(APPLE_AGX_G4_COMPUTE_ENVELOPE,Native)==
               sizeof(APPLE_AGX_G4_PRIVATE_HEADER_COMPUTE), "compute envelope layout");
typedef struct {
  struct agx_bo *Command;
  struct agx_bo *Timestamp;
  /* G2: the CDM context-store buffer of a compute job, in this process's VM
   * (Asahi allocates one per job from the user VM, queue/compute.rs). */
  struct agx_bo *Preemption;
  APPLE_AGX_G4_PRIVATE_LEASE Lease;
  uint64_t Fence;
  AGX_WIN32_REF_LIST Expected;
  unsigned Entered, ComputeEntered, Submitted, Retired, Rejected;
  /* GPU timestamps: where Mesa's timestamp buffer takes each value
   * (TimestampEnd 0: the job's start, 1: its end). */
} AGX_G4_BATCH;

/* GPU timestamps (docs/superpowers/plans/2026-10-16-gpu-timestamps.md).
 * Asahi names Mesa's timestamp buffer by a bound handle and offset, and the
 * firmware writes it. Here the KMD keeps every job's firmware start/end
 * (render: the 3D work's; compute: the timestamp microsequence every
 * envelope compute job runs) and returns them by escape
 * (Ops.GpuTimestamps), so the G4 command names no Mesa handle.
 * AgxWin32AsahiBatchTimestamps writes them into the batch's slot of Mesa's
 * timestamp buffer (struct agx_timestamps) after the batch retired whenever
 * queries are attached to it -- also ones attached after submission
 * (EXP1341: Dispatch11's barrier flushes the compute batch before the
 * TIMESTAMP End) -- before Mesa reads them (agx_batch_cleanup: Poll,
 * Timestamps, Release). */
static void strip_timestamps(APPLE_AGX_G4_TIMESTAMPS *ts) {
  memset(ts,0,sizeof(*ts));
}
/* Mesa's timestamps are nanoseconds here (user_timestamp_to_ns 1/1): the
 * winsys converts the firmware's counter ticks with the KMD's frequency. */
static uint64_t ticks_to_ns(uint64_t ticks,uint64_t frequency) {
  return ticks/frequency*1000000000ULL+(ticks%frequency)*1000000000ULL/frequency;
}
static void write_timestamps(struct agx_batch *batch,AGX_WIN32_ASAHI_BACKEND *b,
                             AGX_G4_BATCH *g) {
  uint64_t start=0,end=0,frequency=0,qpc=0;
  struct agx_timestamps *ts;
  unsigned idx;
  if(!util_dynarray_num_elements(&batch->timestamps,struct agx_ptr) ||
     !g->Command || !g->Command->va || !batch->ctx || !batch->ctx->timestamps ||
     !b->Gpuva.Ops.GpuTimestamps ||
     !b->Gpuva.Ops.GpuTimestamps(b->Gpuva.Context,g->Command->va->addr,
                                 &start,&end,&frequency,&qpc) || !frequency) return;
  idx=agx_batch_idx(batch);
  if(idx>=AGX_MAX_BATCHES ||
     batch->ctx->timestamps->size<(idx+1u)*sizeof(struct agx_timestamps)) return;
  ts=(struct agx_timestamps *)agx_bo_map(batch->ctx->timestamps);
  if(!ts) return;
  ts+=idx;
  /* EXP1112: a start object may hold an older job's value; a start after
   * the end, or more than 10 s before it, counts as the end. */
  if(!start || start>end || end-start>10u*frequency) start=end;
  start=ticks_to_ns(start,frequency);
  end=ticks_to_ns(end,frequency);
  if(batch->vdm.bo) { ts->vtx_start=start; ts->frag_end=end; }
  if(batch->cdm.bo) { ts->comp_start=start; ts->comp_end=end; }
  b->TimestampFrequency=frequency;
  b->TimestampOffset=end-ticks_to_ns(qpc,frequency);
}

/* Asahi's DRM_IOCTL_ASAHI_GET_TIME: the firmware clock now, in Mesa's
 * nanoseconds -- the performance counter (os_time_get_nano) plus the
 * firmware-minus-counter offset of the newest values the KMD returned. */
uint64_t agx_get_gpu_timestamp(struct agx_device *dev) {
  AGX_WIN32_ASAHI_BACKEND *b=dev?(AGX_WIN32_ASAHI_BACKEND *)dev->windows_private:NULL;
  uint64_t start=0,end=0,frequency=0,qpc=0;
  /* Before this process's first values, the newest job's calibrate. */
  if(b && !b->TimestampFrequency && b->GpuvaReady && b->Gpuva.Ops.GpuTimestamps &&
     b->Gpuva.Ops.GpuTimestamps(b->Gpuva.Context,0u,&start,&end,&frequency,&qpc) &&
     frequency) {
    b->TimestampFrequency=frequency;
    b->TimestampOffset=ticks_to_ns(end,frequency)-ticks_to_ns(qpc,frequency);
  }
  return (uint64_t)os_time_get_nano()+(b?b->TimestampOffset:0u);
}

static AGX_WIN32_ASAHI_BACKEND *backend(struct agx_batch *batch) {
  return batch && batch->ctx ?
      agx_device(batch->ctx->base.screen)->windows_private : NULL;
}
static AGX_G4_BATCH *capsule(struct agx_batch *batch) {
  return batch ? (AGX_G4_BATCH *)batch->windows_batch : NULL;
}

/* Independent expected ranges: capture values while the API binding is live,
 * retain them in this capsule through unbind/rollover, never agx_bo_reference.
 * A virtual BO has a synthetic canonical allocation plus separate backing;
 * validate those allocations recursively, not its intentionally sparse VA. */
static void expect_bo(struct agx_batch *batch, struct agx_bo *bo,
    AGX_WIN32_REF origin, uint64_t offset, uint64_t bytes) {
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  AGX_G4_BATCH *g=capsule(batch);
  if(!b || !b->ValidateRefs || !g || !bo) return;
  const AGX_WIN32_GPUVA_BO *mapped=AgxWin32AsahiGpuvaBo(b,bo);
  if(!mapped) { g->Expected.Incomplete=1; return; }
  if(bo->va && bo->va->addr!=mapped->Va) {
    /* The virtual coordinate can span many pages; its canonical BO is a
     * small handle anchor. Check logical bounds before holding that anchor
     * and the actual backing allocations, each in its own VA range. */
    if(offset>=bo->size || (bytes && bytes>bo->size-offset)) {
      g->Expected.Incomplete=1;return;
    }
    offset=0;bytes=mapped->Bytes;
  }
  origin.Allocation=mapped->Allocation;
  origin.Va=mapped->Va;
  origin.Bytes=bytes ? bytes : (offset < mapped->Bytes ? mapped->Bytes-offset : 0);
  if(offset>UINT64_MAX-origin.Va) { g->Expected.Incomplete=1; return; }
  origin.Va+=offset;
  (void)AgxWin32RefAppend(&g->Expected,&origin);
  for(unsigned i=0,n=AgxWin32AsahiVirtualBackingCount(bo);i<n;++i)
    expect_bo(batch,AgxWin32AsahiVirtualBacking(bo,i),origin,0,0);
  struct agx_bo *table=AgxWin32AsahiVirtualTable(bo);
  if(table) expect_bo(batch,table,origin,0,0);
}
void AgxWin32AsahiExpectBo(struct agx_batch *batch, struct agx_bo *bo,
    unsigned kind,unsigned slot,unsigned path) {
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  if(!b || !b->ValidateRefs) return;
  AGX_WIN32_REF r=b->RefOrigin;
  r.Kind=kind;r.Slot=slot;r.Path=path;
  expect_bo(batch,bo,r,0,0);
}
static void expect_resource(struct agx_batch *batch, struct pipe_resource *res,
    unsigned kind,unsigned stage,unsigned slot,uint64_t offset,uint64_t bytes,
    uint64_t object) {
  if(!res) return;
  AGX_WIN32_REF r=backend(batch)->RefOrigin;
  r.Kind=kind;r.Stage=stage;r.Slot=slot;r.Path=2;r.Object=object;
  r.Root=~0u;
  unsigned binding=kind==AgxRefCbv ? 0 : kind==AgxRefSrv ? 1 : 2;
  if(stage<6 && slot<128 && (kind==AgxRefCbv || kind==AgxRefSrv || kind==AgxRefUav)) {
    unsigned root=backend(batch)->RefRoots[stage][binding][slot];
    if(root) r.Root=root-1;
  }
  struct agx_resource *native=agx_resource(res);
  /* Textures may be placed within a BO; retain the whole backing allocation.
   * Buffer offsets are relative to agx_map_gpu, including a placed offset. */
  if(res->target!=PIPE_BUFFER) { offset=0;bytes=0; }
  else if(native->bo && native->bo->va) {
    uint64_t base=agx_map_gpu(native)-native->bo->va->addr;
    if(offset>UINT64_MAX-base) { capsule(batch)->Expected.Incomplete=1;return; }
    offset+=base;
  }
  expect_bo(batch,native->bo,r,offset,bytes);
  if(native->separate_stencil)
    expect_bo(batch,native->separate_stencil->bo,r,0,0);
}
void AgxWin32AsahiExpectResource(struct pipe_context *pipe,int compute,
    struct pipe_resource *res,unsigned kind,unsigned stage,unsigned slot,
    uint64_t object) {
  if(!pipe) return;
  AGX_WIN32_ASAHI_BACKEND *b=agx_device(pipe->screen)->windows_private;
  if(!b || !b->ValidateRefs) return;
  struct agx_context *ctx=agx_context(pipe);
  if(ctx->any_faults) return;
  struct agx_batch *batch=compute ? agx_get_compute_batch(ctx) : agx_get_batch(ctx);
  if(batch && capsule(batch)) expect_resource(batch,res,kind,stage,slot,0,0,object);
}
static void capture_stage_refs(struct agx_batch *batch,unsigned stage) {
  struct agx_stage *s=&batch->ctx->stage[stage];
  if(!s->shader) return;
  for(unsigned i=0;i<PIPE_MAX_CONSTANT_BUFFERS;++i)
    if(s->cb_mask & (1u<<i)) expect_resource(batch,s->cb[i].buffer,AgxRefCbv,
        stage,i,s->cb[i].buffer_offset,s->cb[i].buffer_size,0);
  for(unsigned i=0;i<PIPE_MAX_SHADER_BUFFERS;++i)
    if(s->ssbo_mask & (1u<<i)) expect_resource(batch,s->ssbo[i].buffer,AgxRefUav,
        stage,i,s->ssbo[i].buffer_offset,s->ssbo[i].buffer_size,0);
  for(unsigned i=0;i<32u && i<s->shader->info.nr_bindful_images;++i)
    if(s->image_mask & (1u<<i)) expect_resource(batch,s->images[i].resource,
        AgxRefUav,stage,i,0,0,0);
  for(unsigned i=0;i<s->texture_count && i<s->shader->info.nr_bindful_textures;++i) if(s->textures[i])
    expect_resource(batch,&s->textures[i]->rsrc->base,AgxRefSrv,stage,i,0,0,0);
}
void AgxWin32AsahiCaptureComputeRefs(struct agx_batch *batch,
    const struct pipe_grid_info *info) {
  if(!backend(batch)->ValidateRefs) return;
  capture_stage_refs(batch,MESA_SHADER_COMPUTE);
  expect_resource(batch,info->indirect,AgxRefIndirect,MESA_SHADER_COMPUTE,0,
      info->indirect_offset,info->indirect ? 12 : 0,0);
}
static void capture_draw_refs(struct agx_batch *batch,
    const struct pipe_draw_info *info,const struct pipe_draw_indirect_info *indirect) {
  if(!backend(batch)->ValidateRefs) return;
  for(unsigned s=0;s<MESA_SHADER_STAGES;++s)
    if(s!=MESA_SHADER_COMPUTE) capture_stage_refs(batch,s);
  struct agx_context *ctx=batch->ctx;
  for(unsigned i=0;i<PIPE_MAX_ATTRIBS;++i)
    if((ctx->vb_mask & (1u<<i)) && !ctx->vertex_buffers[i].is_user_buffer &&
       ctx->vertex_buffers[i].buffer.resource)
      expect_resource(batch,ctx->vertex_buffers[i].buffer.resource,AgxRefVertex,0,i,0,0,0);
  if(info->index_size && !info->has_user_indices)
    expect_resource(batch,info->index.resource,AgxRefIndex,0,0,0,0,0);
  if(indirect) {
    expect_resource(batch,indirect->buffer,AgxRefIndirect,0,0,0,0,0);
    expect_resource(batch,indirect->indirect_draw_count,AgxRefCount,0,0,0,0,0);
  }
  for(unsigned i=0;i<ctx->streamout.num_targets;++i) if(ctx->streamout.targets[i]) {
    expect_resource(batch,ctx->streamout.targets[i]->buffer,AgxRefStreamOutput,0,i,0,0,0);
    expect_resource(batch,agx_so_target(ctx->streamout.targets[i])->offset,AgxRefCount,0,i,0,0,0);
  }
}
/* Native envelope addresses are checked independently of its BO list. */
static void expect_address_origin(struct agx_batch *batch,uint64_t va,uint64_t bytes,
    AGX_WIN32_REF r) {
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  if(!b->ValidateRefs || !va) return;
  r.Va=va;r.Bytes=bytes;r.Allocation=0;
  APPLE_AGX_U32 cursor=0;
  const struct agx_bo *bo;
  while(b->Ops.NextBo && (bo=b->Ops.NextBo(b->Owner,&cursor))!=NULL) {
    const AGX_WIN32_GPUVA_BO *map=AgxWin32AsahiGpuvaBo(b,(struct agx_bo *)bo);
    if(map && AgxWin32AsahiVirtualContains((struct agx_bo *)bo,va,bytes)) {
      /* Alias address is bounded separately; holds are canonical/backing. */
      expect_bo(batch,(struct agx_bo *)bo,r,0,0);return;
    }
    if(map && va>=map->Va && va-map->Va<map->Bytes) {
      r.Allocation=map->Allocation;break;
    }
  }
  (void)AgxWin32RefAppend(&capsule(batch)->Expected,&r);
}
static void expect_address(struct agx_batch *batch,uint64_t va,uint64_t bytes,
    unsigned kind,unsigned slot) {
  AGX_WIN32_REF r=backend(batch)->RefOrigin;
  r.Kind=kind;r.Slot=slot;r.Path=4;
  expect_address_origin(batch,va,bytes,r);
}
void AgxWin32AsahiExpectDescriptors(struct pipe_context *pipe,int compute,
    const void *packed,unsigned stage,unsigned slot,uint64_t object) {
  AGX_WIN32_ASAHI_BACKEND *b=agx_device(pipe->screen)->windows_private;
  if(!b || !b->ValidateRefs) return;
  struct agx_context *ctx=agx_context(pipe);
  if(ctx->any_faults) return;
  struct agx_batch *batch=compute ? agx_get_compute_batch(ctx) : agx_get_batch(ctx);
  if(!batch || !capsule(batch)) return;
  if(!packed) { capsule(batch)->Expected.Incomplete=1;return; }
  AGX_WIN32_REF origin=b->RefOrigin;
  origin.Kind=AgxRefDescriptor;origin.Stage=stage;origin.Slot=slot;origin.Object=object;origin.Path=5;
  struct AGX_TEXTURE texture;
  if(!AGX_TEXTURE_unpack(stderr,packed,&texture)) { capsule(batch)->Expected.Incomplete=1;return; }
  expect_address_origin(batch,texture.address,1,origin);
  if(texture.compressed) expect_address_origin(batch,texture.acceleration_buffer,1,origin);
  for(unsigned i=0;i<2;++i) {
    struct AGX_PBE pbe;
    if(!AGX_PBE_unpack(stderr,(const uint8_t *)packed+AGX_TEXTURE_LENGTH+i*AGX_PBE_LENGTH,&pbe)) {
      capsule(batch)->Expected.Incomplete=1;return;
    }
    expect_address_origin(batch,pbe.buffer,1,origin);
    if(pbe.compressed) expect_address_origin(batch,pbe.acceleration_buffer,1,origin);
  }
}
static void capture_compute_addresses(struct agx_batch *batch,
    const struct drm_asahi_cmd_compute *c) {
  if(!c || !backend(batch)->ValidateRefs) return;
  expect_address(batch,c->cdm_ctrl_stream_base,
      c->cdm_ctrl_stream_end-c->cdm_ctrl_stream_base,AgxRefEncoder,1);
  expect_address(batch,c->sampler_heap,(uint64_t)c->sampler_count*APPLE_AGX_G4_SAMPLER_BYTES,AgxRefSampler,0);
  expect_address(batch,c->helper.data,1,AgxRefScratch,2);
  if(c->helper.binary) expect_address(batch,
      APPLE_AGX_G4_USC_EXECUTION_BASE+(c->helper.binary & ~63u),1,AgxRefNative,0);
}
static void capture_render_addresses(struct agx_batch *batch,
    const struct drm_asahi_cmd_render *r) {
  if(!r || !backend(batch)->ValidateRefs) return;
  expect_address(batch,r->vdm_ctrl_stream_base,1,AgxRefEncoder,0);
  expect_address(batch,r->isp_scissor_base,1,AgxRefNative,1);
  expect_address(batch,r->isp_dbias_base,1,AgxRefNative,2);
  expect_address(batch,r->isp_oclqry_base,APPLE_AGX_G4_OCCLUSION_HEAP_BYTES,AgxRefQuery,0);
  expect_address(batch,r->sampler_heap,(uint64_t)r->sampler_count*APPLE_AGX_G4_SAMPLER_BYTES,AgxRefSampler,0);
  expect_address(batch,r->depth.base,1,AgxRefDepth,0);
  expect_address(batch,r->depth.comp_base,1,AgxRefDepth,1);
  expect_address(batch,r->stencil.base,1,AgxRefDepth,2);
  expect_address(batch,r->stencil.comp_base,1,AgxRefDepth,3);
  const uint32_t usc[]={r->vertex_helper.binary,r->fragment_helper.binary,
      r->bg.usc,r->eot.usc,r->partial_bg.usc,r->partial_eot.usc};
  for(unsigned i=0;i<sizeof(usc)/sizeof(usc[0]);++i)
    if(usc[i]) expect_address(batch,APPLE_AGX_G4_USC_EXECUTION_BASE+(usc[i] & ~63u),1,AgxRefNative,3+i);
  expect_address(batch,r->vertex_helper.data,1,AgxRefScratch,0);
  expect_address(batch,r->fragment_helper.data,1,AgxRefScratch,1);
}
static void capture_native_refs(struct agx_batch *batch) {
  if(!backend(batch)->ValidateRefs) return;
  AGX_G4_BATCH *g=capsule(batch);
  struct agx_device *dev=agx_device(batch->ctx->base.screen);
  AgxWin32AsahiExpectBo(batch,dev->zero_bo,AgxRefNative,10,3);
  AgxWin32AsahiExpectBo(batch,dev->scratch_bo,AgxRefScratch,3,3);
  AgxWin32AsahiExpectBo(batch,agx_screen(batch->ctx->base.screen)->rodata,AgxRefNative,11,3);
  AgxWin32AsahiExpectBo(batch,g->Command,AgxRefNative,0,3);
  AgxWin32AsahiExpectBo(batch,g->Preemption,AgxRefNative,1,3);
  AgxWin32AsahiExpectBo(batch,batch->vdm.bo,AgxRefEncoder,0,3);
  AgxWin32AsahiExpectBo(batch,batch->cdm.bo,AgxRefEncoder,1,3);
  AgxWin32AsahiExpectBo(batch,batch->sampler_heap.bo,AgxRefSampler,0,3);
  AgxWin32AsahiExpectBo(batch,batch->geom_params_bo,AgxRefNative,2,3);
  AgxWin32AsahiExpectBo(batch,batch->geom_index_bo,AgxRefIndex,0,3);
  if(batch->vs_scratch) AgxWin32AsahiExpectBo(batch,batch->ctx->scratch_vs.buf,AgxRefScratch,0,3);
  if(batch->fs_scratch) AgxWin32AsahiExpectBo(batch,batch->ctx->scratch_fs.buf,AgxRefScratch,1,3);
  if(batch->cs_scratch) AgxWin32AsahiExpectBo(batch,batch->ctx->scratch_cs.buf,AgxRefScratch,2,3);
  for(unsigned i=0;i<batch->key.nr_cbufs;++i)
    expect_resource(batch,batch->key.cbufs[i].texture,AgxRefTarget,0,i,0,0,0);
  expect_resource(batch,batch->key.zsbuf.texture,AgxRefDepth,0,0,0,0,0);
  util_dynarray_foreach(&batch->pool.bos,struct agx_bo *,bo)
    AgxWin32AsahiExpectBo(batch,*bo,AgxRefPool,0,3);
  util_dynarray_foreach(&batch->pipeline_pool.bos,struct agx_bo *,bo)
    AgxWin32AsahiExpectBo(batch,*bo,AgxRefPool,1,3);
}


int AgxWin32AsahiBatchConfigure(AGX_WIN32_ASAHI_BACKEND *b,
    const AGX_WIN32_ASAHI_BATCH_OPS *ops,void *owner) {
  (void)ops;
  (void)owner;
  return b && b->Native && b->GpuvaReady && !b->Failed;
}
void AgxWin32AsahiBatchTraceDraw(struct agx_context *ctx,
    struct agx_batch *batch,unsigned phase) {
  (void)ctx; (void)batch; (void)phase;
}
/* Diagnostic only (EXP870): report which check refused a batch. The hook is
 * installed by the D3D10 Windows layer and never changes the result. */
void (*AgxWin32BatchRefusalHook)(unsigned kind, unsigned site,
                                 unsigned detail0, unsigned detail1);
void (*AgxWin32FirstFaultHook)(unsigned site, uintptr_t context,
                              unsigned flags,unsigned draws);
/* EXP990 receipt-only: the first VDM control-stream words as written by Mesa,
 * for comparison with the KMD's job-time view of the same GPU VA. */
void (*AgxWin32VdmTraceHook)(uint64_t va, const uint32_t *words,
                             unsigned count, unsigned draws);
/* MSAA-r1 receipt-only (EXP1299-EXP1305: draws into 4x targets write no
 * sample while clears and copies reach them): the render fields that carry
 * the sample count, for every multisampled render, as submitted. */
void (*AgxWin32RenderTraceHook)(const uint32_t *values, unsigned count);
/* Receipt: the private scenes this process's submissions hold, after an
 * ACQUIRE that had to wait and at each new peak: {fence of the last wait (0:
 * a peak, no wait), newest older fence, waits, scenes held before (at the
 * wait), their 64 KiB units, units of the new scene (0: refused), width |
 * height << 16, utile width << 8 | height}. */
void (*AgxWin32SceneUseHook)(const unsigned *values, unsigned count);
/* rc110 receipt-only: the tile-buffer configuration of every distinct
 * render layout this process submits (sample bytes, samples, utile width and
 * height, render width and height), once each: the hardware proof of the
 * utile APPLE_AGX_TILE_BUFFER_BYTES selects (agx_win32_tile_limit.h). */
void (*AgxWin32TileLayoutHook)(const uint32_t *values, unsigned count);
/* rc118 receipt-only (agx_win32_batch_deps.h): measure-batch-deps {kind,
 * conflict mask, reads, writes} per submitted batch (MSVC only, like the
 * render trace: the host models extract the submit bodies alone). */
void (*AgxWin32BatchDepsHook)(const uint32_t *values, unsigned count);
/* PASS-END receipt-only (agx_win32_pass_end.h): every submitted render batch,
 * the reason of its flush and its framebuffer key. NULL: nothing is built. */
void (*AgxWin32PassEndHook)(const uint32_t *values, unsigned count);
/* N4c-v4 receipt-only: measure-batch-deps-exact (agx_win32_batch_deps.h
 * AgxWin32BatchExactCommit, AGX_WIN32_BATCH_EXACT_VALUES values) of every
 * submitted batch, only with the OV2 cross-lead feature; the owner keeps
 * the rows it asked for. */
void (*AgxWin32BatchDepsExactHook)(const uint32_t *values, unsigned count);
/* OV1/OV2 (agx_d3d12_job_barriers.h): every submitted batch, kind 1 render /
 * 2 compute, before a compute envelope is composed; nonzero for a compute
 * batch the D3D12 owner proved independent of the render submitted just
 * before it (only while the KMD reports
 * AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE). PF1: kind carries
 * AGX_WIN32_FOLD_KIND_FLAG for a batch that took part in a fold
 * (agx_win32_expand_ahead.h); the owner never flags such a compute batch. */
unsigned (*AgxWin32BatchKindHook)(unsigned kind);
extern volatile unsigned AgxWin32Ov2Feature;
/* N4c-v2: or AGX_WIN32_DEVICE_FEATURE_OV2_CROSS_LEAD */
extern volatile unsigned AgxWin32Ov2CrossFeature;
/* C2a: the KMD reports AGX_WIN32_DEVICE_FEATURE_PRIVATE_ONLY_COMPUTE
 * (MSVC only, like the hooks: the host models extract the submit bodies). */
extern volatile unsigned AgxWin32PrivateOnlyFeature;
/* OV5: read-only, before the render packet is built: nonzero when the
 * D3D12 owner proved the render's vertex/TA work independent of the compute
 * batch submitted just before it (prelude: the packet has a compute command;
 * the owner never flags those) -- only while the KMD reports
 * AGX_WIN32_DEVICE_FEATURE_RENDER_TA_INDEPENDENT. PF1: the render passes
 * AGX_D3D12_JOB_FOLDED (2) when it reads a stream a compute batch wrote
 * (agx_win32_fold_kind >> 8); the owner then refuses (reason 13). */
unsigned (*AgxWin32RenderTaHook)(unsigned prelude);
extern volatile unsigned AgxWin32Ov5Feature;
#ifdef _MSC_VER
#include "agx_win32_batch_deps.h"
#include "agx_win32_pass_end.h"
static AGX_WIN32_BATCH_DEPS batch_deps;
static AGX_WIN32_BATCH_EXACT batch_exact;
static void note_batch_deps(struct agx_batch *batch, unsigned kind) {
  int h;
  const int exact=AgxWin32BatchDepsExactHook && AgxWin32Ov2CrossFeature;
  if(!AgxWin32BatchDepsHook) return;
  AgxWin32BatchDepsBegin(&batch_deps,kind);
  if(exact) AgxWin32BatchExactBegin(&batch_exact);
  AGX_BATCH_FOREACH_BO_HANDLE(batch,h) {
    const int writer=agx_writer_get(batch->ctx,(unsigned)h)==batch;
    AgxWin32BatchDepsAdd(&batch_deps,(unsigned)h,writer);
    if(exact) AgxWin32BatchExactAdd(&batch_exact,(unsigned)h,writer);
  }
  {
    const unsigned reads=batch_deps.Current.Reads,writes=batch_deps.Current.Writes;
    const uint32_t values[4]={kind,AgxWin32BatchDepsCommit(&batch_deps),reads,writes};
    AgxWin32BatchDepsHook(values,4u);
  }
  if(exact) {
    uint32_t values[AGX_WIN32_BATCH_EXACT_VALUES];
    AgxWin32BatchExactCommit(&batch_exact,kind,values);
    AgxWin32BatchDepsExactHook(values,AGX_WIN32_BATCH_EXACT_VALUES);
  }
}
#endif
#ifdef _MSC_VER
#define AGX_WIN32_TILE_LAYOUT_SLOTS 16u
static uint32_t agx_win32_tile_layouts[AGX_WIN32_TILE_LAYOUT_SLOTS][6];
static unsigned agx_win32_tile_layout_count;
static void note_tile_layout(const APPLE_AGX_G4_NATIVE_RENDER *r) {
  const uint32_t values[6]={r->SampleSizeBytes,r->Samples,r->UtileWidthPx,r->UtileHeightPx,
      r->WidthPx,r->HeightPx};
  unsigned i;
  if(!AgxWin32TileLayoutHook) return;
  for(i=0;i<agx_win32_tile_layout_count;++i)
    if(!memcmp(agx_win32_tile_layouts[i],values,sizeof(values))) return;
  if(agx_win32_tile_layout_count<AGX_WIN32_TILE_LAYOUT_SLOTS)
    memcpy(agx_win32_tile_layouts[agx_win32_tile_layout_count++],values,sizeof(values));
  AgxWin32TileLayoutHook(values,6u);
}
#endif
/* EXP1317 receipt-only: every pixel shader whose indexable temporary Asahi
 * lowers to scratch (above 256 bytes) hung the GPU (agx_scratch_smoke n=24,
 * DEVICE_HUNG) with the SGX core topology reported. The fragment helper
 * fields of the render and the helper header Mesa built (agx_scratch.c;
 * libagx/helper.h agx_helper_header: u32 subgroups, u32 pad, then 88-byte
 * agx_helper_core entries {u64 blocklist, alloc_cur, alloc_max,
 * alloc_failed, pad, alloc_count[16]}) tell whether the helper ever ran:
 * site 1 at submission, site 2 when the context is destroyed. */
void (*AgxWin32ScratchTraceHook)(const uint32_t *values, unsigned count);
void AgxWin32AsahiScratchReceipt(struct agx_context *ctx, unsigned site,
                                 const struct drm_asahi_cmd_render *render) {
  uint32_t values[15]={0};
  const unsigned char *hdr;
  if(!AgxWin32ScratchTraceHook || !ctx || !ctx->scratch_fs.buf || !ctx->scratch_fs.header)
    return;
  hdr=(const unsigned char *)ctx->scratch_fs.header;
  values[0]=site;
  memcpy(&values[1],hdr,4);
  values[2]=render ? render->fragment_helper.binary : 0u;
  values[3]=render ? (uint32_t)render->fragment_helper.data : (uint32_t)ctx->scratch_fs.buf->va->addr;
  values[4]=render ? (uint32_t)(render->fragment_helper.data>>32) : (uint32_t)(ctx->scratch_fs.buf->va->addr>>32);
  values[5]=render ? render->fragment_helper.cfg : ctx->scratch_fs.size_dwords;
  for(unsigned core=0;core<8u;++core) {
    const unsigned char *c=hdr+8u+88u*core;
    uint32_t cur,max,failed,sum=0,count;
    memcpy(&cur,c+8,4); memcpy(&max,c+12,4); memcpy(&failed,c+16,4);
    for(unsigned i=0;i<16u;++i) { memcpy(&count,c+24+4*i,4); sum+=count; }
    values[6+core]=(cur&0xffu)|((max&0xffu)<<8)|((failed>0xffu?0xffu:failed)<<16)|
        ((sum>0xffu?0xffu:sum)<<24);
  }
  memcpy(&values[14],hdr+8u+88u*1u,4); /* core 1 block list, low word */
  AgxWin32ScratchTraceHook(values,15u);
}
void AgxWin32AsahiMarkBatchFault(struct agx_context *ctx,
                                struct agx_batch *batch,unsigned site) {
  if(!ctx) return;
  int first=!ctx->any_faults;
  unsigned flags=(unsigned)ctx->any_faults |
      ((unsigned)(batch!=NULL)<<1) |
      ((unsigned)(batch && batch->vdm.bo!=NULL)<<2) |
      ((unsigned)(batch && batch->initialized)<<3) |
      ((unsigned)(batch && batch->draws!=0)<<4) |
      ((unsigned)(batch && batch->cdm.bo!=NULL)<<5) |
      ((unsigned)(batch && batch->clear)<<6) |
      ((unsigned)(batch && ctx->batch==batch)<<7);
  unsigned draws=batch?batch->draws:0u;
  ctx->any_faults=true;
  if(first && AgxWin32FirstFaultHook)
    AgxWin32FirstFaultHook(site,(uintptr_t)&ctx->base,flags,draws);
}
void AgxWin32AsahiMarkContextFault(struct agx_context *ctx,unsigned site) {
  AgxWin32AsahiMarkBatchFault(ctx,ctx?ctx->batch:NULL,site);
}
static int batch_refuse(unsigned kind, unsigned site,
                        unsigned detail0, unsigned detail1) {
  if (AgxWin32BatchRefusalHook)
    AgxWin32BatchRefusalHook(kind, site, detail0, detail1);
  return 0;
}

/* The batch of this context whose submission completes at `fence`. */
static struct agx_batch *submitted_at(struct agx_batch *batch,uint64_t fence) {
  for(unsigned i=0;fence && i<AGX_MAX_BATCHES;++i) {
    struct agx_batch *old=&batch->ctx->batches.slots[i];
    AGX_G4_BATCH *g=capsule(old);
    if(old==batch || !g || !g->Submitted || g->Retired || g->Rejected ||
       g->Fence!=fence) continue;
    return old;
  }
  return NULL;
}
/* EXP1071: several open batches may be flushed back to back (agx_flush_all).
 * EXP1093: several submissions may be in flight (EXP1090: 26 % of DWM's
 * wall time waited for the previous one before each submission; EXP1203:
 * AGX_GPUVA_IN_FLIGHT). Make room by retiring (waiting for) the oldest one
 * only; the newer ones stay in flight while this batch submits.
 * EXP1161: under WGL several GL contexts share one screen, its G4 context
 * and fence timeline, so a set may belong to another context's batch; it is
 * retired through the space by its fence, as a CPU map does (native_map),
 * and that batch later retires by the same fence. */
static int retire_held(struct agx_batch *batch,AGX_WIN32_ASAHI_BACKEND *b) {
  /* EXP1203: room is needed only when every older slot is taken. */
  const unsigned limit=AgxSubmissionWindowLimit(b->Gpuva.SubmissionWindow);
  if(b->Gpuva.OlderCount<limit-1u) return 1;
  uint64_t oldest=b->Gpuva.Older[0].Fence;
  struct agx_batch *old=submitted_at(batch,oldest);
  unsigned wait_token=AgxWin32WaitBegin(AgxWaitInflightSlot);
  int retired=old ? AgxWin32AsahiBatchPoll(old,1000) :
                   AgxWin32GpuvaRetire(&b->Gpuva,oldest);
  AgxWin32WaitEnd(wait_token);
  return retired && b->Gpuva.OlderCount<limit-1u;
}

int AgxWin32AsahiBatchBegin(struct agx_batch *batch) {
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  if(batch && batch->ctx) AgxWin32AsahiPublishPages(agx_device(batch->ctx->base.screen));
  /* G2: a compute batch (agx_get_compute_batch) owns a CDM encoder instead. */
  if(!b || !b->GpuvaReady || b->Failed || batch->windows_batch ||
     !(agx_batch_is_compute(batch) ? batch->cdm.bo && !batch->vdm.bo :
                                     batch->vdm.bo != NULL))
    return batch_refuse(1u, __LINE__, 0u, 0u);
  /* EXP1071: other active batches stay open, as in Linux Mesa; Asahi's
   * hazard tracking flushes one when a dependency, a CPU access or a Gallium
   * flush needs it. (Flushing them here caused 66% of DWM's submissions in
   * EXP1070.) A completed submitted batch is retired and cleaned up here.
   * EXP1082: one still running on the GPU stays submitted -- Mesa counts it
   * as a user of its resources until agx_sync_batch -- and the next
   * submission retires it (retire_held), so this batch is built meanwhile. */
  for(unsigned i=0;i<AGX_MAX_BATCHES;++i) {
    struct agx_batch *old=&batch->ctx->batches.slots[i];
    if(old==batch || !old->windows_batch ||
       BITSET_TEST(batch->ctx->batches.active,i)) continue;
    AGX_G4_BATCH *og=capsule(old);
    if(og->Submitted && og->Fence && !og->Retired && !og->Rejected &&
       !AgxWin32GpuvaComplete(&b->Gpuva,og->Fence)) {
      AgxWin32PerfNote("Begin keep: in flight");
      continue;
    }
    AgxWin32PerfNote("Begin drain: retire submitted");
    if(batch->ctx->any_faults || !AgxWin32AsahiBatchPoll(old,1000)) return batch_refuse(1u, __LINE__, 0u, 0u);
    agx_sync_batch(batch->ctx,old);
    if(old->windows_batch) return batch_refuse(1u, __LINE__, 0u, 0u);
  }
  AGX_G4_BATCH *g=calloc(1,sizeof(*g));
  if(!g) return batch_refuse(1u, __LINE__, 0u, 0u);
  /* EndQuery can name an already submitted batch. Allocate immutable output
   * before submission, and keep it GPU-only so no CPU shadow can overwrite
   * the KMD completion store. KMD writes it before signalling this job. */
  g->Timestamp=agx_bo_create(agx_device(batch->ctx->base.screen),sizeof(uint64_t),
      0,AGX_WIN32_BO_GPU_ONLY,"Batch timestamp");
  if(!g->Timestamp) { free(g); return batch_refuse(1u,__LINE__,0u,0u); }
  batch->windows_batch=g;
  return 1;
}
struct agx_bo *AgxWin32AsahiBatchTimestampBo(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  return g ? g->Timestamp : NULL;
}
/* EXP1166: the Asahi draw path re-enters draw_vbo on the current batch
 * (util_draw_multi for num_draws > 1, unrolled/emulated indirect draws,
 * transform-feedback draws, primitive-restart emulation), so Entered is a
 * depth: each draw enters and leaves one level. A one-level flag refused
 * every nested draw and faulted the GL context (CS 1.6 froze).
 * EXP1164 receipt-only: a refused Enter reports reject-batch kind 7 (1 no
 * capsule, 2 submitted, 4 rejected; fence, draws). */
int AgxWin32AsahiBatchEnter(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  if(!g || g->Submitted || g->Rejected)
    return batch_refuse(7u,(unsigned)(!g)|((unsigned)(g && g->Submitted)<<1)|
        ((unsigned)(g && g->Rejected)<<2),
        g ? (unsigned)g->Fence : 0u, batch ? batch->draws : 0u);
  ++g->Entered;
  return 1;
}
/* EXP1167: agx_draw_vbo ends with flushes (scissor/depth-bias or sampler
 * heap overflow) that submit the batch after the draw is encoded; Finish
 * leaves every level, so that draw's Leave succeeds. Any other unbalanced
 * Leave is refused (reject-batch kind 8: 1 no capsule, 4 rejected,
 * 8 not entered; fence, draws). */
int AgxWin32AsahiBatchLeave(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  if(g && g->Submitted && !g->Rejected) return 1;
  if(!g || g->Rejected || !g->Entered)
    return batch_refuse(8u,(unsigned)(!g)|((unsigned)(g && g->Rejected)<<2)|
        ((unsigned)(g && !g->Entered)<<3),
        g ? (unsigned)g->Fence : 0u, batch ? batch->draws : 0u);
  --g->Entered;
  return 1;
}
/* EXP1308: an indirect draw takes its counts from its argument buffer (or a
 * stream-output count); Asahi's own indirect draws pass no direct draws. */
static int indirect_arguments(const struct pipe_draw_indirect_info *indirect) {
  return indirect->buffer!=NULL || indirect->count_from_stream_output!=NULL;
}
int AgxWin32AsahiBatchPrepareDraw(struct agx_batch *batch,
    const struct pipe_draw_info *info,const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draw) {
  AGX_G4_BATCH *g=capsule(batch);
  if(g && info && backend(batch)->ValidateRefs) capture_draw_refs(batch,info,indirect);
  return g && !g->Submitted && !g->Rejected && info &&
         (indirect ? indirect_arguments(indirect) :
                     draw && draw->count && info->instance_count);
}
int AgxWin32AsahiBatchDrawAllowed(struct agx_context *ctx,
    const struct pipe_draw_info *info,unsigned drawid,
    const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draws,unsigned count) {
  (void)drawid;
  /* EXP1288: or no colour buffer and a depth buffer -- the depth-only pass
   * the batch gate and the KMD admit (D3D-G7). D3D-G11: or neither, on a
   * framebuffer the frontend sized (stream output, UAV-only pixel shaders). */
  return ctx && !ctx->any_faults && info &&
         (indirect ? indirect_arguments(indirect) :
                     draws && count && info->instance_count) &&
         (ctx->framebuffer.nr_cbufs ? ctx->framebuffer.cbufs[0].texture != NULL :
          ctx->framebuffer.zsbuf.texture != NULL ||
          (ctx->framebuffer.width && ctx->framebuffer.height));
}
/* EXP1063: a draw DrawAllowed refuses has touched no batch state, so it is
 * dropped instead of poisoning the context (EXP1062: Notepad lost every
 * later flush after one such draw). The first refusals are reported
 * (reject-batch kind 6): reason bits 1 no draw, 2 indirect without
 * arguments (EXP1308; before it every indirect draw), 4 no instances,
 * 8 neither a color nor a depth buffer on a zero-sized framebuffer
 * (D3D-G11), 16 color buffer 0 unbound;
 * nr_cbufs | depth << 8; vertex count. */
int AgxWin32AsahiBatchDrawRefused(struct agx_context *ctx,
    const struct pipe_draw_info *info,
    const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draws,unsigned count) {
  static unsigned reported;
  unsigned reason=0u;
  if(!ctx) return 1;
  if(indirect) {
    if(!indirect_arguments(indirect)) reason|=2u;
  } else {
    if(!info || !draws || !count) reason|=1u;
    if(info && !info->instance_count) reason|=4u;
  }
  if(!ctx->framebuffer.nr_cbufs) {
    if(!ctx->framebuffer.zsbuf.texture &&
       (!ctx->framebuffer.width || !ctx->framebuffer.height)) reason|=8u;
  } else if(!ctx->framebuffer.cbufs[0].texture) reason|=16u;
  if(reported<32u) {
    ++reported;
    (void)batch_refuse(6u,reason,(unsigned)ctx->framebuffer.nr_cbufs|
        ((unsigned)(ctx->framebuffer.zsbuf.texture!=NULL)<<8),
        draws && count ? draws[0].count : 0u);
  }
  return 0;
}
/* G2: a compute-only batch submits one AGX4 compute envelope (KMD admits it
 * as a standalone RunCompute job). */
static int compute_only(const struct agx_batch *batch) {
  return batch && agx_batch_is_compute(batch) && batch->cdm.bo && !batch->vdm.bo;
}
/* D3D-G1: the CDM work of a render batch (geometry shader prerasterization,
 * tessellation, IA statistics, restart unrolling, internal kernels) is one
 * compute command the render waits on, in one v5 envelope (Mesa
 * agx_batch_submit: COMPUTE, attachments, RENDER with barriers NONE/1). */
static int render_compute(const struct agx_batch *batch) {
  return batch && !agx_batch_is_compute(batch) && batch->cdm.bo && batch->vdm.bo;
}
int AgxWin32AsahiBatchComputeEnter(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  int scope=compute_only(batch) || render_compute(batch);
  if(!scope || !g || g->Submitted || g->Rejected)
    return batch_refuse(10u,(unsigned)!scope|((unsigned)!g<<1),
        g ? (unsigned)g->Fence : 0u, 0u);
  ++g->ComputeEntered;
  return 1;
}
int AgxWin32AsahiBatchComputeLeave(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  if(!g || g->Rejected || !g->ComputeEntered) return batch_refuse(10u,4u,0u,0u);
  --g->ComputeEntered;
  return 1;
}
/* The stream ends in the encoder itself: the end Mesa reports is an offset
 * into that buffer (agx_flush_compute), meaningless once the stream has
 * continued in a pool chunk, so such a batch is refused. */
int AgxWin32AsahiBatchComputeFinalize(struct agx_batch *batch,const void *end) {
  AGX_G4_BATCH *g=capsule(batch);
  const unsigned char *map=compute_only(batch) || render_compute(batch) ?
      (const unsigned char *)agx_bo_map(batch->cdm.bo) : NULL;
  if(!g || g->Submitted || g->Rejected || g->ComputeEntered || !map ||
     (const unsigned char *)end<map ||
     (size_t)((const unsigned char *)end-map)+4u>batch->cdm.bo->size)
    return batch_refuse(10u,8u,g ? (unsigned)g->Fence : 0u,0u);
  return 1;
}

static int add_bo(AGX_WIN32_ASAHI_BACKEND *b,
    const AGX_WIN32_GPUVA_BO **refs,unsigned *count,unsigned limit,
    struct agx_bo *bo) {
  if(!bo) return 1;
  const AGX_WIN32_GPUVA_BO *view=AgxWin32AsahiGpuvaBo(b,bo);
  if(!view) return 0;
  for(unsigned i=0;i<*count;++i)
    if(refs[i]->Allocation==view->Allocation) return 1;
  if(*count==limit) return 0;
  refs[(*count)++]=view;
#ifdef _MSC_VER /* C2a; the host models extract this body with their own backend */
  AgxWin32PrivateOnlyAdd(&b->PrivateOnly,AgxWin32AsahiBoPrivate(b,bo));
#endif
  /* C53 B1: a virtual BO's tiles read and write its backing BOs (B4: each
   * distinct one, the tile scratch included) */
  for(unsigned i=0,n=AgxWin32AsahiVirtualBackingCount(bo);i<n;++i)
    if(!add_bo(b,refs,count,limit,AgxWin32AsahiVirtualBacking(bo,i))) return 0;
  /* C53 T2D: and its Sparse Block table, which texture reads go through */
  return add_bo(b,refs,count,limit,AgxWin32AsahiVirtualTable(bo));
}

/* A BO the batch writes, for the UMD's CPU-copy refresh; a virtual BO
 * (C53 B1) marks its backing BOs. Every written BO is also a reference of the
 * submission, so the written list has the room of the reference list and no
 * limit of its own (16, then 128, then 1024 entries each refused a batch or
 * could: EXP1851, EXP1994). Only direct displayable slots are the WDK's
 * written primaries; the UMD bounds those. */
static int add_written(AGX_WIN32_ASAHI_BACKEND *b,const AGX_WIN32_GPUVA_BO **written,
                       unsigned *written_count,unsigned limit,struct agx_bo *bo) {
  const AGX_WIN32_GPUVA_BO *mapped=AgxWin32AsahiGpuvaBo(b,bo);
  unsigned duplicate=0;
  if(!mapped) return 0;
  for(unsigned j=0;j<*written_count;++j)
    if(written[j]==mapped) duplicate=1;
  if(!duplicate) {
    if(*written_count==limit) return 0;
    written[(*written_count)++]=mapped;
  }
  for(unsigned i=0,n=AgxWin32AsahiVirtualBackingCount(bo);i<n;++i) {
    struct agx_bo *backing=AgxWin32AsahiVirtualBacking(bo,i);
    if(!AgxWin32AsahiIsTileScratch(b,backing) && !add_written(b,written,written_count,limit,backing))
      return 0;
  }
  return 1;
}

static int append_native(AGX_G4_PRIVATE *packet, const void *data,
                         size_t bytes) {
  if(!packet || !data || !bytes ||
     bytes>sizeof(packet->Native)-packet->Header.V2.Base.CommandBytes) return 0;
  memcpy(packet->Native+packet->Header.V2.Base.CommandBytes,data,bytes);
  packet->Header.V2.Base.CommandBytes+=(uint32_t)bytes;
  return 1;
}

static int append_attachments(struct agx_batch *batch,AGX_G4_PRIVATE *packet) {
  struct drm_asahi_attachment attachments[PIPE_MAX_COLOR_BUFS+2]={0};
  unsigned count=0;
  for(unsigned i=0;i<batch->key.nr_cbufs;++i) {
    if(!batch->key.cbufs[i].texture) continue;
    struct agx_resource *r=agx_resource(batch->key.cbufs[i].texture);
    if(!r || !r->bo || r->layout.size_B<r->layout.level_offsets_B[0]) return 0;
    attachments[count].size=r->layout.size_B-r->layout.level_offsets_B[0];
    attachments[count].pointer=agx_map_gpu(r);
    ++count;
  }
  if(batch->key.zsbuf.texture) {
    struct agx_resource *r=agx_resource(batch->key.zsbuf.texture);
    if(!r || !r->bo || r->layout.size_B<r->layout.level_offsets_B[0]) return 0;
    attachments[count].size=r->layout.size_B-r->layout.level_offsets_B[0];
    attachments[count].pointer=agx_map_gpu(r);
    ++count;
    if(r->separate_stencil) {
      struct agx_resource *s=agx_resource(r->separate_stencil);
      if(!s || !s->bo || s->layout.size_B<s->layout.level_offsets_B[0])
        return 0;
      attachments[count].size=s->layout.size_B-s->layout.level_offsets_B[0];
      attachments[count].pointer=agx_map_gpu(s);
      ++count;
    }
  }
  if(!count) {
    /* D3D-G11: a render without colour and depth/stencil (stream output,
     * UAV-only pixel shaders) names the device scratch page -- the sink
     * Asahi gives every unbound output -- as the KMD's attachment 0. */
    const struct agx_bo *sink=agx_device(batch->ctx->base.screen)->scratch_bo;
    if(!sink || !sink->va || !sink->va->addr || !sink->size) return 0;
    attachments[0].pointer=sink->va->addr;
    attachments[0].size=sink->size;
    count=1;
  }
  struct drm_asahi_cmd_header header={0};
  header.cmd_type=DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS;
  header.size=count*sizeof(attachments[0]);
  header.vdm_barrier=DRM_ASAHI_BARRIER_NONE;
  header.cdm_barrier=DRM_ASAHI_BARRIER_NONE;
  return append_native(packet,&header,sizeof(header)) &&
         append_native(packet,attachments,count*sizeof(attachments[0]));
}

static int prepare_process_buffers(AGX_WIN32_ASAHI_BACKEND *b,AGX_G4_BATCH *g,
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT]) {
  APPLE_AGX_G3_PRIVATE_REQUEST request={0};
  if(!b || !g || !render || g->Lease.SceneId || !b->Gpuva.Ops.PrivateEscape)
    return 0;
  request.Magic=APPLE_AGX_G3_PRIVATE_MAGIC;
  request.Version=APPLE_AGX_G3_PRIVATE_VERSION;request.Bytes=sizeof(request);
  request.Operation=APPLE_AGX_G3_PRIVATE_ACQUIRE;
  request.Width=render->WidthPx;request.Height=render->HeightPx;
  request.UtileWidth=render->UtileWidthPx;request.UtileHeight=render->UtileHeightPx;
  request.Layers=render->Layers;request.Samples=render->Samples;
  if(!b->Gpuva.Ops.PrivateEscape(b->Gpuva.Context,&request)) return 0;
  g->Lease=(APPLE_AGX_G4_PRIVATE_LEASE){request.ManagerId,request.ManagerGeneration,
      request.SceneId,request.SceneGeneration};
  memcpy(ranges,request.Ranges,sizeof(request.Ranges));
  return g->Lease.ManagerId && g->Lease.ManagerGeneration &&
      g->Lease.SceneId && g->Lease.SceneGeneration;
}

/* P1 lease reclaim (agx_win32_lease_reclaim.h, PORTAL2-SCENE-QUOTA-DESIGN): before
 * this batch's ACQUIRE, return the scene leases of the older submissions the GPU
 * completed (3079: lease only, they retire and evict at the old points); a
 * refusal waits for the oldest that still holds one and retries, bounded.
 * prepare_process_buffers itself is unchanged; exactly "0" in
 * APPLE_AGX_D3D12_LEASE_RECLAIM calls it once, as before. */
int AgxWin32AsahiLeaseReclaimWords(const unsigned add[4], unsigned out[4]) {
  static unsigned words[4];
  for(unsigned i=0;i<4u;++i) {
    if(add) words[i]+=add[i];
    if(out) { out[i]=words[i]; words[i]=0; }
  }
  return agx_win32_lease_reclaim_enabled();
}
static unsigned lease_older_count(void *c) {
  return ((AGX_WIN32_ASAHI_BACKEND *)((AGX_WIN32_LEASE_RECLAIM_BINDING *)c)->backend)->Gpuva.OlderCount;
}
static uint64_t lease_older_fence(void *c,unsigned i) {
  return ((AGX_WIN32_ASAHI_BACKEND *)((AGX_WIN32_LEASE_RECLAIM_BINDING *)c)->backend)->Gpuva.Older[i].Fence;
}
static int lease_complete(void *c,uint64_t fence) {
  return AgxWin32GpuvaComplete(&((AGX_WIN32_ASAHI_BACKEND *)((AGX_WIN32_LEASE_RECLAIM_BINDING *)c)->backend)->Gpuva,fence);
}
static int release_lease(AGX_WIN32_ASAHI_BACKEND *b,AGX_G4_BATCH *g) {
  APPLE_AGX_G3_PRIVATE_REQUEST request={0};
  if(!g->Lease.SceneId) return 1;
  request.Magic=APPLE_AGX_G3_PRIVATE_MAGIC;request.Version=APPLE_AGX_G3_PRIVATE_VERSION;
  request.Bytes=sizeof(request);request.Operation=APPLE_AGX_G3_PRIVATE_RELEASE;
  request.ManagerId=g->Lease.ManagerId;request.ManagerGeneration=g->Lease.ManagerGeneration;
  request.SceneId=g->Lease.SceneId;request.SceneGeneration=g->Lease.SceneGeneration;
  if(!b->Gpuva.Ops.PrivateEscape ||
     !b->Gpuva.Ops.PrivateEscape(b->Gpuva.Context,&request)) return 0;
  memset(&g->Lease,0,sizeof(g->Lease));
  return 1;
}
static void lease_held(AGX_WIN32_LEASE_RECLAIM_BINDING *x) {
  AGX_WIN32_ASAHI_BACKEND *b=(AGX_WIN32_ASAHI_BACKEND *)x->backend;
  x->held=x->units=0;
  for(unsigned i=0;i<b->Gpuva.OlderCount;++i) {
    struct agx_batch *old=submitted_at((struct agx_batch *)x->batch,b->Gpuva.Older[i].Fence);
    AGX_G4_BATCH *og=old ? capsule(old) : NULL;
    if(!og || !og->Lease.SceneId) continue;
    ++x->held;
    x->units+=agx_win32_scene_units(og->Lease.SceneId,0);
  }
}
static int lease_release(void *c,unsigned index,unsigned timeout) {
  /* 3079: return only the scene lease of older submission `index`. The batch is
   * not marked Retired and its residency set stays in the space (no Evict here);
   * it retires at the old points (BatchBegin sweep, retire_held, BatchPoll), whose
   * release_lease then finds no lease. A set of another WGL context's batch is
   * left alone: that batch releases its own lease when it is polled. */
  AGX_WIN32_LEASE_RECLAIM_BINDING *x=(AGX_WIN32_LEASE_RECLAIM_BINDING *)c;
  AGX_WIN32_ASAHI_BACKEND *b=(AGX_WIN32_ASAHI_BACKEND *)x->backend;
  if(index>=b->Gpuva.OlderCount) return AGX_WIN32_LEASE_NONE;
  const uint64_t fence=b->Gpuva.Older[index].Fence;
  struct agx_batch *old=submitted_at((struct agx_batch *)x->batch,fence);
  AGX_G4_BATCH *og=old ? capsule(old) : NULL;
  if(!og || !og->Lease.SceneId) return AGX_WIN32_LEASE_NONE;
  if(!timeout) {
    if(!AgxWin32GpuvaComplete(&b->Gpuva,fence)) return AGX_WIN32_LEASE_FAILED;
  } else {
    if(AgxWin32SceneUseHook) lease_held(x);
    x->waited=fence; ++x->waits;
    unsigned wait_token=AgxWin32WaitBegin(AgxWaitBatchPoll);
    const int done=!b->Gpuva.Terminal && b->Gpuva.Ops.WaitRender &&
        b->Gpuva.Ops.WaitRender(b->Gpuva.Context,fence);
    AgxWin32WaitEnd(wait_token);
    if(!done) return AGX_WIN32_LEASE_FAILED;
  }
  return release_lease(b,og) ? AGX_WIN32_LEASE_RELEASED : AGX_WIN32_LEASE_FAILED;
}
static int lease_acquire(void *c) {
  AGX_WIN32_LEASE_RECLAIM_BINDING *x=(AGX_WIN32_LEASE_RECLAIM_BINDING *)c;
  return prepare_process_buffers((AGX_WIN32_ASAHI_BACKEND *)x->backend,(AGX_G4_BATCH *)x->capsule,
      (const APPLE_AGX_G4_NATIVE_RENDER *)x->render,(APPLE_AGX_G4_PROCESS_RANGE *)x->ranges);
}
static int lease_reclaim_prepare(struct agx_batch *batch,AGX_WIN32_ASAHI_BACKEND *b,AGX_G4_BATCH *g,
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT]) {
  AGX_WIN32_LEASE_RECLAIM_BINDING x={batch,b,g,render,ranges,0,0,0,0};
  const AGX_WIN32_LEASE_RECLAIM_OPS ops={&x,lease_older_count,lease_older_fence,
      lease_complete,lease_release,lease_acquire};
  unsigned words[4]={0};
  const int ok=agx_win32_lease_acquire(&ops,agx_win32_lease_reclaim_enabled(),words);
  (void)AgxWin32AsahiLeaseReclaimWords(words,NULL);
  if(AgxWin32SceneUseHook) {
    unsigned units=0;
    if(ok) {
      for(unsigned i=3;i<APPLE_AGX_G4_PROCESS_RANGE_COUNT;++i)
        units+=(unsigned)((ranges[i].Bytes+0xffffu)>>16);
      (void)agx_win32_scene_units(g->Lease.SceneId,units);
    }
    if(!x.waits) lease_held(&x);
    if(x.waits || !ok || agx_win32_scene_peak(x.held+1u,x.units+units)) {
      const unsigned values[AGX_WIN32_SCENE_USE_WORDS]={(unsigned)x.waited,
          b->Gpuva.OlderCount ? (unsigned)b->Gpuva.Older[b->Gpuva.OlderCount-1u].Fence : 0u,
          x.waits,x.held,x.units,units,render->WidthPx|((unsigned)render->HeightPx<<16),
          ((unsigned)render->UtileWidthPx<<8)|render->UtileHeightPx};
      AgxWin32SceneUseHook(values,AGX_WIN32_SCENE_USE_WORDS);
    }
  }
  return ok;
}


/* EXP1029: the native batch encodes the colour format in its own PBE/EOT
 * state and the KMD treats attachments as format-agnostic pointer ranges.
 * EXP1028: RGBA8 render targets (shell UI) were refused here.
 * D3D-G10a: every format the Asahi screen renders whose block size has a
 * KMD colour class (1, 2, 4, 8 or 16 bytes) -- the bring-up list of ten
 * formats refused D3D render targets the screen supports. */
static int gpuva_color_format_supported(const struct agx_batch *batch, unsigned format) {
  unsigned bytes = util_format_get_blocksize(format);
  return format != PIPE_FORMAT_NONE &&
      (bytes == 1u || bytes == 2u || bytes == 4u || bytes == 8u || bytes == 16u) &&
      AgxWin32AsahiRenderableFormat(batch, format);
}

static int gpuva_color_formats_supported(const struct agx_batch *batch) {
  for(unsigned i=0;i<batch->key.nr_cbufs;++i)
    if(batch->key.cbufs[i].texture &&
       !gpuva_color_format_supported(batch, batch->key.cbufs[i].format)) return 0;
  return 1;
}

/* D3D-G10a: the screen's render-target answer for a batch's format. */
int AgxWin32AsahiRenderableFormat(const struct agx_batch *batch, unsigned format) {
  struct pipe_screen *screen = batch && batch->ctx ? batch->ctx->base.screen : NULL;
  return screen && screen->is_format_supported(screen, (enum pipe_format)format,
      PIPE_TEXTURE_2D, 0, 0, PIPE_BIND_RENDER_TARGET);
}

/* D3D-G10a: the KMD sizes attachment 0 by its format's block size. */
static unsigned gpuva_color_class(unsigned format) {
  switch(util_format_get_blocksize(format)) {
  case 1: return APPLE_AGX_G4_COLOR_1BYTE;
  case 2: return APPLE_AGX_G4_COLOR_2BYTE;
  case 8: return APPLE_AGX_G4_COLOR_8BYTE;
  case 16: return APPLE_AGX_G4_COLOR_16BYTE;
  default: return APPLE_AGX_G4_COLOR_BGRA8;
  }
}

static int batch_has_render_work(const struct agx_batch *batch) {
  return batch && (batch->draws || batch->clear);
}

/* EXP1207: the batch pools and the encoder are recorded into cached shadows
 * (AGX_WIN32_BO_SHADOW). Copy what this batch wrote into the allocations
 * before the submission names them: a pool's transient slab up to its offset,
 * earlier slabs whole; the encoder up to its current pointer plus the
 * terminator agx_flush_render writes past it, or whole when the stream
 * continued in a pool chunk (agx_ensure_cmdbuf_has_space). */
static size_t pool_extent(const struct agx_pool *pool,const struct agx_bo *bo) {
  return bo==pool->transient_bo ? pool->transient_offset : bo->size;
}
static int publish_shadows(struct agx_batch *batch) {
  /* The batch's encoders: VDM for a render batch, CDM for a compute one,
   * both for a render batch that launched compute work (D3D-G1);
   * agx_flush_compute writes its terminator at the current pointer. */
  struct agx_encoder *encoders[2]={&batch->vdm,&batch->cdm};
  for(unsigned i=0;i<2u;++i) {
    struct agx_bo *stream=encoders[i]->bo;
    if(!stream) continue;
    uintptr_t map=(uintptr_t)agx_bo_map(stream),current=(uintptr_t)encoders[i]->current;
    if(!map || !current) return 0;
    size_t used=stream->size;
    if(map && current>=map && current-map<=stream->size)
      used=(size_t)(current-map)+AGX_WIN32_ENCODER_TAIL;
    if(!AgxWin32AsahiShadowPublish(stream,used)) return 0;
  }
  util_dynarray_foreach(&batch->pool.bos,struct agx_bo *,bo)
    if(!AgxWin32AsahiShadowPublish(*bo,pool_extent(&batch->pool,*bo))) return 0;
  util_dynarray_foreach(&batch->pipeline_pool.bos,struct agx_bo *,bo)
    if(!AgxWin32AsahiShadowPublish(*bo,pool_extent(&batch->pipeline_pool,*bo))) return 0;
  return 1;
}

/* D3D-G1: `compute` is the batch's CDM command when its draws launched
 * compute work (exactly when the batch has a CDM encoder); the render then
 * waits on it in the same submission. */
int AgxWin32AsahiBatchFinish(struct agx_batch *batch,
                             const struct drm_asahi_cmd_render *render,
                             const struct drm_asahi_cmd_compute *compute) {
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  AGX_G4_BATCH *g=capsule(batch);
  const AGX_WIN32_GPUVA_BO **refs=NULL;
  const AGX_WIN32_GPUVA_BO **written=NULL; /* second half of refs */
  unsigned written_count=0;
  unsigned count=0,limit;
  size_t pool_count, pipeline_count;
  AGX_G4_PRIVATE packet={0};
  AGX_G4_PRIVATE_V5 *with_compute=NULL;
  const void *private_data=&packet;
  unsigned private_bytes;
  /* EXP1339: a helper program (compute scratch) is carried by the compute
   * command; Mesa adds the scratch buffer to the batch (agx_flush_compute).
   * Its timestamps come back as the render's (write_timestamps). */
  const int compute_refused=compute &&
      (!render_compute(batch) || g==NULL || g->ComputeEntered || compute->flags);
  APPLE_AGX_G4_NATIVE_COMPUTE compute_command;
  APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT]={{0}};
  APPLE_AGX_G4_NATIVE_RENDER native_render;
  unsigned char *cpu;
  struct drm_asahi_cmd_header command_header;
  unsigned fail_site=0u;
  /* References besides the bo_list bitset and the colour buffers: command,
   * VDM, rodata, zero and scratch pages (EXP1069), depth/stencil, the CDM
   * stream, compute preemption and sampler heap (D3D-G1), and slack.
   * The entry guard and the reference limit must use the same count. */
  enum { fixed_refs=20u };
  if(!b || !g || !render || b->Failed || b->Gpuva.Terminal ||
     !batch_has_render_work(batch) || (compute!=NULL)!=(batch->cdm.bo!=NULL) ||
     compute_refused || g->Submitted || g->Rejected ||
     !batch->vdm.bo ||
     /* D3D-G2b: up to PIPE_MAX_COLOR_BUFS colour targets; the first is
      * the KMD's bound output, every bound one a supported format.
      * D3D-G7: or none, when a depth buffer is bound (depth-only pass).
      * D3D-G11: or neither (the scratch page is attachment 0). */
     (batch->key.nr_cbufs!=0 &&
      (batch->key.nr_cbufs>PIPE_MAX_COLOR_BUFS ||
       !batch->key.cbufs[0].texture || !gpuva_color_formats_supported(batch))) ||
     (batch->key.zsbuf.texture && !b->ZlsAttachments) ||
     /* D3D-G5: the KMD encodes 1, 2 and 4 samples (Asahi render.rs). */
     (render->samples!=1 && render->samples!=2 && render->samples!=4) ||
     /* EXP1319: a fragment helper (scratch) is carried by the render.
      * EXP1338: so is a vertex-stage helper -- the G4 builder encodes
      * RunVertex uses_scratch (DRM_ASAHI_RENDER_VERTEX_SCRATCH). */
     /* D3D-G6: any 8-byte multiple whose utile fits the tile buffer. */
     !AppleAgxG4TileBufferValid(render->sample_size_B,render->samples,
         render->utile_width_px,render->utile_height_px) ||
     batch->bo_list.bit_count>UINT32_MAX-(PIPE_MAX_COLOR_BUFS+fixed_refs))
    return batch_refuse(2u, __LINE__,
        (batch->key.nr_cbufs & 0xffu) | ((unsigned)(batch->key.zsbuf.texture!=NULL) << 8) |
        ((unsigned)(batch->cdm.bo!=NULL) << 9) | ((unsigned)(batch->draws==0) << 10) |
        ((unsigned)(b && b->Failed) << 11) | ((unsigned)(b && b->Gpuva.Terminal) << 12) |
        ((unsigned)compute_refused << 13) | ((unsigned)(compute!=NULL) << 14) |
        ((unsigned)(render ? render->samples : 0) << 16),
        (unsigned)(batch->key.cbufs[0].texture ? batch->key.cbufs[0].format : 0xffffu) |
        ((render ? render->sample_size_B : 0u) << 16));
  /* A flush inside a (nested) draw leaves every level. */
  g->Entered=0;
  /* Retire (and return the scene lease of) the previous completed
   * submission before this batch acquires its own. */
  if(!retire_held(batch,b)) { fail_site=__LINE__; goto fail; }
  /* Mesa pools own their slabs separately from the batch handle bitset.
   * Every slab must join the canonical residency/copy transaction, including
   * earlier slabs after rollover and the low-VA pipeline pool. */
  pool_count=util_dynarray_num_elements(&batch->pool.bos,struct agx_bo *);
  pipeline_count=util_dynarray_num_elements(&batch->pipeline_pool.bos,struct agx_bo *);
  limit=batch->bo_list.bit_count+PIPE_MAX_COLOR_BUFS+fixed_refs;
  if(b->VirtualBackingRefs>UINT32_MAX-limit) { fail_site=__LINE__; goto fail; }
  limit+=b->VirtualBackingRefs; /* C53 B1 */
  if(pool_count>UINT32_MAX-limit) { fail_site=__LINE__; goto fail; }
  limit+=(unsigned)pool_count;
  if(pipeline_count>UINT32_MAX-limit) { fail_site=__LINE__; goto fail; }
  limit+=(unsigned)pipeline_count;
  memcpy(&native_render,render,sizeof(native_render));
  strip_timestamps(&native_render.TimestampsVertex);
  strip_timestamps(&native_render.TimestampsFragment);
  if(!g->Timestamp || !g->Timestamp->va) { fail_site=__LINE__; goto fail; }
  AppleAgxG4TimestampPublish(&native_render.TimestampsFragment,g->Timestamp->va->addr);
  /* The first G13 scene constructor uses one cluster. Asahi selects this
   * firmware path with the UAPI NO_VERTEX_CLUSTERING bit. */
  native_render.Flags|=1u<<2;
  if(!lease_reclaim_prepare(batch,b,g,&native_render,ranges)) { fail_site=__LINE__; goto fail; }
#ifdef _MSC_VER
  /* rc110 receipt (MSVC only, like the render trace: the host models extract
   * this function's body without the file-scope helper) */
  note_tile_layout(&native_render);
  if(AgxWin32RenderTraceHook && native_render.Samples>1) {
    const uint32_t values[14]={native_render.Samples,native_render.SampleSizeBytes,
        native_render.UtileWidthPx|((uint32_t)native_render.UtileHeightPx<<8),
        native_render.WidthPx|((uint32_t)native_render.HeightPx<<16),
        (uint32_t)native_render.PppMultisampleCtrl,
        (uint32_t)(native_render.PppMultisampleCtrl>>32),native_render.PppCtrl,
        native_render.Flags,(uint32_t)native_render.ZlsCtrl,native_render.Bg.Usc,
        native_render.Eot.Usc,native_render.IspBgObjVals,native_render.IspZlsPixels,
        (uint32_t)batch->draws};
    AgxWin32RenderTraceHook(values,14u);
  }
  if(AgxWin32VdmTraceHook && batch->vdm.bo) {
    const struct agx_bo *vbo=batch->vdm.bo;
    const unsigned char *map=(const unsigned char *)agx_bo_map((struct agx_bo *)vbo);
    uint64_t base=vbo->va ? vbo->va->addr : 0;
    if(map && base && render->vdm_ctrl_stream_base>=base &&
       render->vdm_ctrl_stream_base+52<=base+vbo->size)
      AgxWin32VdmTraceHook(render->vdm_ctrl_stream_base,
          (const uint32_t *)(map+(render->vdm_ctrl_stream_base-base)),13u,
          (unsigned)batch->draws);
  }
#endif
  if(compute) {
    /* The compute command waits on the previous submission on both queues
     * (agx_cmd_header(true, 0, 0)); the render waits on it below. */
    command_header=agx_cmd_header(true,0,0);
    memcpy(&compute_command,compute,sizeof(compute_command));
    strip_timestamps(&compute_command.Timestamps);
    if(!append_native(&packet,&command_header,sizeof(command_header)) ||
       !append_native(&packet,&compute_command,sizeof(compute_command))) { fail_site=__LINE__; goto fail; }
  }
  if(!append_attachments(batch,&packet)) { fail_site=__LINE__; goto fail; }
  /* OV5: a TA-independent plain render names no compute-subqueue wait
   * (the KMD moves that wait to its 3D ring) */
  command_header=compute ? agx_cmd_header(false,DRM_ASAHI_BARRIER_NONE,1) :
#ifdef _MSC_VER
                 AgxWin32Ov5Feature && AgxWin32RenderTaHook &&
                 AgxWin32RenderTaHook(agx_win32_fold_kind(batch) >> 8) ?
                           agx_cmd_header(false,0,DRM_ASAHI_BARRIER_NONE) :
#endif
                           agx_cmd_header(false,0,0);
  if(!append_native(&packet,&command_header,sizeof(command_header)) ||
     !append_native(&packet,&native_render,sizeof(native_render))) { fail_site=__LINE__; goto fail; }
  g->Command=agx_bo_create(b->Native,packet.Header.V2.Base.CommandBytes,
                           0,0,"VA command");
  if(!g->Command) { fail_site=__LINE__; goto fail; }
  cpu=agx_bo_map(g->Command);
  if(!cpu || !AgxWin32AsahiGpuvaBo(b,g->Command)) { fail_site=__LINE__; goto fail; }
  memcpy(cpu,packet.Native,packet.Header.V2.Base.CommandBytes);
  if(!AppleAgxG4ComposeHeaderV3(&packet.Header,&native_render,
      g->Command->va->addr,packet.Header.V2.Base.CommandBytes,
      batch->key.nr_cbufs ? gpuva_color_class(batch->key.cbufs[0].format) :
          APPLE_AGX_G4_COLOR_NONE,ranges,&g->Lease)) {
    fail_site=__LINE__; goto fail;
  }
  private_bytes=packet.Header.V2.Base.HeaderBytes+packet.Header.V2.Base.CommandBytes;
  if(compute) {
    APPLE_AGX_G4_PROCESS_RANGE preemption;
    /* 64 KiB (the BO granule) covers the G13 context-store size the KMD
     * requires (APPLE_AGX_G13_COMPUTE_PREEMPT_BYTES), as for G2 compute. */
    g->Preemption=agx_bo_create(b->Native,0x10000u,0,0,"Compute preemption");
    with_compute=calloc(1,sizeof(*with_compute));
    if(!g->Preemption || !AgxWin32AsahiGpuvaBo(b,g->Preemption) || !with_compute)
      { fail_site=__LINE__; goto fail; }
    preemption.Va=g->Preemption->va->addr;
    preemption.Bytes=(unsigned)g->Preemption->size;
    preemption.Reserved=0u;
    if(!AppleAgxG4ComposeHeaderV5(&with_compute->Header,&packet.Header,
        g->Command->va->addr,packet.Header.V2.Base.CommandBytes,&preemption))
      { fail_site=__LINE__; goto fail; }
    memcpy(with_compute->Native,packet.Native,packet.Header.V2.Base.CommandBytes);
    private_data=with_compute;
    private_bytes=with_compute->Header.V3.V2.Base.HeaderBytes+
        packet.Header.V2.Base.CommandBytes;
  }
  refs=calloc(limit,2u*sizeof(*refs));
  if(!refs) { fail_site=__LINE__; goto fail; }
  written=refs+limit;
  if(!add_bo(b,refs,&count,limit,g->Timestamp) ||
     !add_written(b,written,&written_count,limit,g->Timestamp) ||
     !add_bo(b,refs,&count,limit,g->Command) ||
     !add_bo(b,refs,&count,limit,batch->vdm.bo) ||
     !add_bo(b,refs,&count,limit,agx_screen(batch->ctx->base.screen)->rodata) ||
     /* EXP1069: descriptors may name the device's zero/scratch pages. */
     !add_bo(b,refs,&count,limit,agx_device(batch->ctx->base.screen)->zero_bo) ||
     !add_bo(b,refs,&count,limit,agx_device(batch->ctx->base.screen)->scratch_bo) ||
     /* Bindless graphics uses this heap without a CDM command too. It is
      * owned separately from bo_list/pools: hold, upload and validate its
      * canonical allocation for every render submission (EXP1934). */
     !add_bo(b,refs,&count,limit,batch->sampler_heap.bo) ||
     (compute && (!add_bo(b,refs,&count,limit,batch->cdm.bo) ||
                  !add_bo(b,refs,&count,limit,g->Preemption))))
    { fail_site=__LINE__; goto fail; }
  for(unsigned i=0;i<batch->key.nr_cbufs;++i) {
    if(batch->key.cbufs[i].texture) {
      struct agx_bo *color=agx_resource(batch->key.cbufs[i].texture)->bo;
      if(!add_bo(b,refs,&count,limit,color)) { fail_site=__LINE__; goto fail; }
      const AGX_WIN32_GPUVA_BO *mapped=AgxWin32AsahiGpuvaBo(b,color);
      if(!mapped) { fail_site=__LINE__; goto fail; }
      unsigned duplicate=0;
      for(unsigned j=0;j<written_count;++j)
        if(written[j]==mapped) duplicate=1;
      if(!duplicate) {
        if(written_count==limit) { fail_site=__LINE__; goto fail; }
        written[written_count++]=mapped;
      }
    }
  }
  if(batch->key.zsbuf.texture) {
    struct agx_resource *depth=agx_resource(batch->key.zsbuf.texture);
    if(!add_bo(b,refs,&count,limit,depth->bo) ||
       (depth->separate_stencil &&
        !add_bo(b,refs,&count,limit,
          agx_resource(depth->separate_stencil)->bo))) { fail_site=__LINE__; goto fail; }
    /* EXP985: depth/stencil are written too; only written BOs are
     * downloaded back to their CPU staging after the submission. */
    struct agx_bo *zs[2]={depth->bo,depth->separate_stencil?
        agx_resource(depth->separate_stencil)->bo:NULL};
    for(unsigned k=0;k<2;++k) if(zs[k]) {
      const AGX_WIN32_GPUVA_BO *mapped=AgxWin32AsahiGpuvaBo(b,zs[k]);
      if(!mapped) { fail_site=__LINE__; goto fail; }
      unsigned duplicate=0;
      for(unsigned j=0;j<written_count;++j)
        if(written[j]==mapped) duplicate=1;
      if(!duplicate) {
        if(written_count==limit) { fail_site=__LINE__; goto fail; }
        written[written_count++]=mapped;
      }
    }
  }
  int handle;
  AGX_BATCH_FOREACH_BO_HANDLE(batch,handle) {
    struct agx_bo *referenced=AgxWin32AsahiLookupBo(b->Native,handle);
    if(!referenced || !add_bo(b,refs,&count,limit,referenced))
      { fail_site=__LINE__; goto fail; }
    /* D3D-G1: the compute command writes buffers too (stream output,
     * geometry and tessellation outputs): every BO this batch is the Mesa
     * writer of, as for a G2 compute batch, so the UMD refreshes their CPU
     * copies after the job. */
    if(compute && agx_writer_get(batch->ctx,(unsigned)handle)==batch) {
      if(!add_written(b,written,&written_count,limit,referenced)) { fail_site=__LINE__; goto fail; }
    }
  }
  util_dynarray_foreach(&batch->pool.bos,struct agx_bo *,bo) {
    if(!*bo || !add_bo(b,refs,&count,limit,*bo)) { fail_site=__LINE__; goto fail; }
  }
  util_dynarray_foreach(&batch->pipeline_pool.bos,struct agx_bo *,bo) {
    if(!*bo || !add_bo(b,refs,&count,limit,*bo)) { fail_site=__LINE__; goto fail; }
  }
  if(!publish_shadows(batch)) { fail_site=__LINE__; goto fail; }
  capture_render_addresses(batch,render);
#ifdef _MSC_VER
  /* OV5 receipt: 0x100 = the render has a CDM prelude (it queues on compute);
   * PF1: AGX_WIN32_FOLD_KIND_FLAG = it reads a stream a compute batch wrote */
  if(AgxWin32BatchKindHook)
    (void)AgxWin32BatchKindHook(1u | (batch->cdm.bo ? 0x100u : 0u) | agx_win32_fold_kind(batch) |
                                agx_win32_fold_seal_kind(batch));
  note_batch_deps(batch,1u);
  if(AgxWin32PassEndHook) {
    uint32_t values[AGX_WIN32_PASS_END_VALUES];
    const unsigned count_values=agx_win32_pass_end_values(batch,values);
    AgxWin32PassEndHook(values,count_values);
  }
#endif
  capture_native_refs(batch);
  capture_compute_addresses(batch,compute);
  b->Gpuva.Validation=b->ValidateRefs ? &g->Expected : NULL;
  if(!AgxWin32GpuvaSubmit(&b->Gpuva,refs,count,
      AgxWin32AsahiGpuvaBo(b,g->Command),packet.Header.V2.Base.CommandBytes,
      written,written_count,private_data,private_bytes,
      &g->Fence)) { fail_site=__LINE__; goto fail; }
  b->Gpuva.Validation=NULL;
  g->Submitted=1;
  if(g->Fence>b->NewestFence) b->NewestFence=g->Fence;
#ifdef _MSC_VER
  /* BO census (receipt-only): off = this one branch per batch */
  if(AgxWin32BoCensusHook) AgxWin32AsahiCensusRefs(b,refs,count,1u);
#endif
  free(with_compute);
  free(refs);
  return 1;
fail:
  b->Gpuva.Validation=NULL;
  free(with_compute);
  free(refs);
  (void)batch_refuse(3u, fail_site, b->Gpuva.LastFailure, b->Gpuva.LastDetail);
  g->Rejected=1;
  /* Native submission also marks the context faulted. Publish that failure
   * to Windows FlushStatus even when residency rollback completed safely.
   * Keep Gpuva.Terminal separate: a rejected batch can still be released. */
  AGX_WIN32_ASAHI_FAIL(b, 4u);
  return 0;
}

/* G2: submit a compute-only batch as one AGX4 compute envelope: the native
 * DRM_ASAHI_CMD_COMPUTE command as the DMA buffer, its copy behind the
 * compute header in the private data, and a per-job context-store buffer.
 * Residency is the render rule (command, stream, device pages, bo_list,
 * pools); the written set is every BO this batch is the Mesa writer of, so
 * the UMD refreshes their CPU copies after the job. A helper program
 * (compute scratch, EXP1339) is carried by the command, its buffer by the
 * bo_list; the KMD records every compute job's timestamps (write_timestamps). */
int AgxWin32AsahiBatchFinishCompute(struct agx_batch *batch,
                                    const struct drm_asahi_cmd_compute *compute) {
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  AGX_G4_BATCH *g=capsule(batch);
  const AGX_WIN32_GPUVA_BO **refs=NULL;
  const AGX_WIN32_GPUVA_BO **written=NULL; /* second half of refs */
  unsigned written_count=0,count=0,limit;
  size_t pool_count,pipeline_count;
  APPLE_AGX_G4_COMPUTE_ENVELOPE envelope;
  APPLE_AGX_G4_PROCESS_RANGE preemption;
  struct drm_asahi_cmd_header command_header;
  const unsigned command_bytes=
      (unsigned)(sizeof(envelope.Native)+sizeof(envelope.Compute));
  unsigned char *cpu;
  unsigned fail_site=0u;
  int handle;
  /* Command, stream, preemption, rodata, zero and scratch pages, sampler
   * heap and slack. */
  enum { fixed_refs=9u };
  if(!b || !g || !compute || b->Failed || b->Gpuva.Terminal ||
     !compute_only(batch) || g->Submitted || g->Rejected || g->ComputeEntered ||
     compute->flags || batch->bo_list.bit_count>UINT32_MAX-fixed_refs)
    return batch_refuse(9u, __LINE__,
        (unsigned)!compute_only(batch)|((unsigned)(compute && compute->flags)<<1)|
        ((unsigned)(compute && compute->ts.start.handle)<<2)|
        ((unsigned)(b && b->Failed)<<3)|((unsigned)(b && b->Gpuva.Terminal)<<4),
        compute ? compute->sampler_count : 0u);
  g->Entered=0;
  if(!retire_held(batch,b)) { fail_site=__LINE__; goto fail; }
  pool_count=util_dynarray_num_elements(&batch->pool.bos,struct agx_bo *);
  pipeline_count=util_dynarray_num_elements(&batch->pipeline_pool.bos,struct agx_bo *);
  limit=batch->bo_list.bit_count+fixed_refs;
  if(b->VirtualBackingRefs>UINT32_MAX-limit) { fail_site=__LINE__; goto fail; }
  limit+=b->VirtualBackingRefs; /* C53 B1 */
  if(pool_count>UINT32_MAX-limit) { fail_site=__LINE__; goto fail; }
  limit+=(unsigned)pool_count;
  if(pipeline_count>UINT32_MAX-limit) { fail_site=__LINE__; goto fail; }
  limit+=(unsigned)pipeline_count;
  /* 64 KiB (the BO granule) covers the G13 context-store size the KMD
   * requires (APPLE_AGX_G13_COMPUTE_PREEMPT_BYTES). */
  g->Preemption=agx_bo_create(b->Native,0x10000u,0,0,"Compute preemption");
  g->Command=agx_bo_create(b->Native,command_bytes,0,0,"VA compute command");
  if(!g->Preemption || !g->Command || !AgxWin32AsahiGpuvaBo(b,g->Preemption) ||
     !AgxWin32AsahiGpuvaBo(b,g->Command)) { fail_site=__LINE__; goto fail; }
  memset(&envelope,0,sizeof(envelope));
  /* OV2: an independent compute job names no wait on the render subqueue
   * (Asahi DRM_ASAHI_BARRIER_NONE); the KMD admits it only under the device
   * feature and then waives its depth-two lead Barrier's wait. */
#ifdef _MSC_VER
  command_header=agx_cmd_header(true,
      AgxWin32BatchKindHook && AgxWin32BatchKindHook(2u | agx_win32_fold_kind(batch) | agx_win32_expansion_kind(batch) |
          (batch->windows_cdm_stream_unexplained ? AGX_WIN32_BATCH_KIND_UNEXPLAINED : 0u) |
          (batch->windows_cdm_stream_unnamed ? AGX_WIN32_BATCH_KIND_UNNAMED : 0u)) &&
      (AgxWin32Ov2Feature || AgxWin32Ov2CrossFeature) ? DRM_ASAHI_BARRIER_NONE : 0,0);
#else
  command_header=agx_cmd_header(true,0,0);
#endif
  memcpy(&envelope.Native,&command_header,sizeof(envelope.Native));
  memcpy(&envelope.Compute,compute,sizeof(envelope.Compute));
  strip_timestamps(&envelope.Compute.Timestamps);
  if(!g->Timestamp || !g->Timestamp->va) { fail_site=__LINE__; goto fail; }
  AppleAgxG4TimestampPublish(&envelope.Compute.Timestamps,g->Timestamp->va->addr);
  preemption.Va=g->Preemption->va->addr;
  preemption.Bytes=(unsigned)g->Preemption->size;
  preemption.Reserved=0u;
  cpu=agx_bo_map(g->Command);
  if(!cpu || !AppleAgxG4ComposeHeaderCompute(&envelope.Header,
      g->Command->va->addr,command_bytes,&preemption)) { fail_site=__LINE__; goto fail; }
  memcpy(cpu,&envelope.Native,command_bytes);
  refs=calloc(limit,2u*sizeof(*refs));
  if(!refs) { fail_site=__LINE__; goto fail; }
  written=refs+limit;
#ifdef _MSC_VER
  AgxWin32PrivateOnlyBegin(&b->PrivateOnly); /* C2a: every add_bo below counts */
#endif
  if(!add_bo(b,refs,&count,limit,g->Timestamp) ||
     !add_written(b,written,&written_count,limit,g->Timestamp) ||
     !add_bo(b,refs,&count,limit,g->Command) ||
     !add_bo(b,refs,&count,limit,batch->cdm.bo) ||
     !add_bo(b,refs,&count,limit,g->Preemption) ||
     !add_bo(b,refs,&count,limit,agx_screen(batch->ctx->base.screen)->rodata) ||
     !add_bo(b,refs,&count,limit,agx_device(batch->ctx->base.screen)->zero_bo) ||
     !add_bo(b,refs,&count,limit,agx_device(batch->ctx->base.screen)->scratch_bo) ||
     !add_bo(b,refs,&count,limit,batch->sampler_heap.bo))
    { fail_site=__LINE__; goto fail; }
  AGX_BATCH_FOREACH_BO_HANDLE(batch,handle) {
    struct agx_bo *referenced=AgxWin32AsahiLookupBo(b->Native,handle);
    if(!referenced || !add_bo(b,refs,&count,limit,referenced))
      { fail_site=__LINE__; goto fail; }
    if(agx_writer_get(batch->ctx,(unsigned)handle)==batch) {
      if(!add_written(b,written,&written_count,limit,referenced)) { fail_site=__LINE__; goto fail; }
    }
  }
  util_dynarray_foreach(&batch->pool.bos,struct agx_bo *,bo) {
    if(!*bo || !add_bo(b,refs,&count,limit,*bo)) { fail_site=__LINE__; goto fail; }
  }
  util_dynarray_foreach(&batch->pipeline_pool.bos,struct agx_bo *,bo) {
    if(!*bo || !add_bo(b,refs,&count,limit,*bo)) { fail_site=__LINE__; goto fail; }
  }
  /* C2a: the reference list is complete: every allocation the KMD binds for
   * this job. Private-only (and only with the device feature) goes into the
   * envelope header; the command in the DMA buffer is unchanged. */
#ifdef _MSC_VER
  envelope.Header.Base.Reserved=AgxWin32PrivateOnlyFlag(&b->PrivateOnly,AgxWin32PrivateOnlyFeature);
#endif
  if(!publish_shadows(batch)) { fail_site=__LINE__; goto fail; }
#ifdef _MSC_VER
  note_batch_deps(batch,2u);
#endif
  capture_native_refs(batch);
  capture_compute_addresses(batch,compute);
  b->Gpuva.Validation=b->ValidateRefs ? &g->Expected : NULL;
  if(!AgxWin32GpuvaSubmit(&b->Gpuva,refs,count,
      AgxWin32AsahiGpuvaBo(b,g->Command),command_bytes,written,written_count,
      &envelope,(unsigned)sizeof(envelope),&g->Fence)) { fail_site=__LINE__; goto fail; }
  b->Gpuva.Validation=NULL;
  g->Submitted=1;
  if(g->Fence>b->NewestFence) b->NewestFence=g->Fence;
#ifdef _MSC_VER
  /* BO census (receipt-only): off = this one branch per batch */
  if(AgxWin32BoCensusHook) AgxWin32AsahiCensusRefs(b,refs,count,2u);
#endif
  free(refs);
  return 1;
fail:
  b->Gpuva.Validation=NULL;
  free(refs);
  (void)batch_refuse(3u, fail_site, b->Gpuva.LastFailure, b->Gpuva.LastDetail);
  g->Rejected=1;
  AGX_WIN32_ASAHI_FAIL(b, 4u);
  return 0;
}

/* EXP1071: the private scene storage is needed only while the GPU runs the
 * job. Return it as soon as the submission retires: with several open
 * batches flushed back to back, holding every lease until cleanup exhausted
 * the process range (D3DERR_OUTOFVIDEOMEMORY in apps). */
/* EXP1202 receipt-only: time per phase of the native draw body (phase 0
 * starts the clock once the batch is taken; 1-5 add the time since the
 * previous mark). Game thread only; read and reset by the ICD receipt. */
int AgxWin32AsahiDrawPhasesOn; /* EXP1206: set by the ICD for diagnostics */
static uint64_t draw_phase_ns[6],draw_phase_last;
static APPLE_AGX_U32 draw_phase_draws;
void AgxWin32AsahiDrawPhase(unsigned phase) {
  uint64_t now=(uint64_t)os_time_get_nano();
  if(!phase) { draw_phase_last=now; ++draw_phase_draws; return; }
  if(phase<6u && draw_phase_last) draw_phase_ns[phase]+=now-draw_phase_last;
  draw_phase_last=now;
}
void AgxWin32AsahiDrawPhases(APPLE_AGX_U32 out[6]) {
  out[0]=draw_phase_draws; draw_phase_draws=0;
  for(unsigned i=1;i<6u;++i) { out[i]=(APPLE_AGX_U32)(draw_phase_ns[i]/1000u); draw_phase_ns[i]=0; }
}
/* EXP1195: pipe fences over the device's render fence timeline. The GPU
 * completes submissions in order, so the newest accepted submission's
 * completion fence covers every earlier one. Signalled reads the monitored
 * fence value (QueryRender) without waiting; Wait blocks on it. A device
 * without a usable GPUVA space never signals and fails its waits. */
APPLE_AGX_U64 AgxWin32AsahiNewestFence(struct agx_context *ctx) {
  AGX_WIN32_ASAHI_BACKEND *b=ctx?agx_device(ctx->base.screen)->windows_private:NULL;
  return b?b->NewestFence:0u;
}
int AgxWin32AsahiFenceSignalled(struct agx_device *dev,APPLE_AGX_U64 fence) {
  AGX_WIN32_ASAHI_BACKEND *b=dev?dev->windows_private:NULL;
  if(!fence) return 1;
  if(!b || !b->GpuvaReady || b->Gpuva.Terminal || !b->Gpuva.Ops.QueryRender) return 0;
  return b->Gpuva.Ops.QueryRender(b->Gpuva.Context,fence)!=0;
}
int AgxWin32AsahiFenceWait(struct agx_device *dev,APPLE_AGX_U64 fence) {
  AGX_WIN32_ASAHI_BACKEND *b=dev?dev->windows_private:NULL;
  if(!fence) return 1;
  if(!b || !b->GpuvaReady || b->Gpuva.Terminal || !b->Gpuva.Ops.WaitRender) return 0;
  return b->Gpuva.Ops.WaitRender(b->Gpuva.Context,fence)!=0;
}
int AgxWin32AsahiBatchPoll(struct agx_batch *batch,APPLE_AGX_U32 timeout) {
  AGX_G4_BATCH *g=capsule(batch);
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  if(!g || g->Retired || g->Rejected) return 1;
  if(!b || !g->Submitted || !g->Fence) return 0;
  if(!timeout && (!b->Gpuva.Ops.QueryRender ||
                  !AgxWin32GpuvaComplete(&b->Gpuva,g->Fence))) return 0;
  /* EXP1082: a CPU map may already have retired this submission's residency
   * set (native_map); then only its fence is waited for. */
  unsigned wait_token=timeout ? AgxWin32WaitBegin(AgxWaitBatchPoll) : 0;
  int retired;
  if(AgxWin32GpuvaFenceHeld(&b->Gpuva,g->Fence)) {
    retired=AgxWin32GpuvaRetire(&b->Gpuva,g->Fence);
  } else {
    retired=!b->Gpuva.Terminal && b->Gpuva.Ops.WaitRender &&
            b->Gpuva.Ops.WaitRender(b->Gpuva.Context,g->Fence);
  }
  AgxWin32WaitEnd(wait_token);
  if(!retired) return 0;
  g->Retired=1;
  (void)release_lease(b,g); /* a failed release is retried by Release */
  return 1;
}
int AgxWin32AsahiBatchTimestamps(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  if(g && b && g->Retired && batch->ctx) write_timestamps(batch,b,g);
  return 1;
}
int AgxWin32AsahiBatchAbort(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  if(!g) return 1;
  if(g->Submitted && !g->Retired) return 0;
  g->Entered=0;
  g->ComputeEntered=0;
  g->Rejected=1;
  return 1;
}
/* EXP1083 receipt-only: capsule state of one batch slot. */
void AgxWin32AsahiBatchDiagnostic(struct agx_batch *batch,APPLE_AGX_U32 out[2]) {
  AGX_G4_BATCH *g=capsule(batch);
  out[0]=(APPLE_AGX_U32)(g!=NULL)|((APPLE_AGX_U32)(g && g->Submitted)<<1)|
      ((APPLE_AGX_U32)(g && g->Retired)<<2)|((APPLE_AGX_U32)(g && g->Rejected)<<3)|
      ((APPLE_AGX_U32)(g && g->Entered)<<4)|((APPLE_AGX_U32)(g && g->Lease.SceneId)<<5);
  out[1]=g?(APPLE_AGX_U32)g->Fence:0u;
}
int AgxWin32AsahiBatchRelease(struct agx_batch *batch) {
  AGX_G4_BATCH *g=capsule(batch);
  AGX_WIN32_ASAHI_BACKEND *b=backend(batch);
  if(!g) return 1;
  if(!b || b->Gpuva.Terminal || (!g->Retired && !g->Rejected) ||
     g->ComputeEntered || g->Entered)
    return 0;
  if(!release_lease(b,g)) return 0;
  if(g->Command) agx_bo_unreference(b->Native,g->Command);
  if(g->Timestamp) agx_bo_unreference(b->Native,g->Timestamp);
  if(g->Preemption) agx_bo_unreference(b->Native,g->Preemption);
  batch->windows_batch=NULL;
  AgxWin32RefCleanup(&g->Expected);
  free(g);
  return 1;
}
