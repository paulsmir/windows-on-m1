"""Windows ownership projection of the pinned native batch/pipe lifecycle.

Original MIT sources stay in the build tree with their notices. Common native
initialization, state, resources and finalization remain the producer; only OS
submission/synchronization ownership is redirected to the existing UMD adapter.
"""
import hashlib
import re


def replace(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('Native lifecycle anchor mismatch: '+old[:100])
    return text.replace(old,new,1)


def function(text, name):
    m=re.search(r'\n'+re.escape(name)+r'\s*\(',text)
    if not m: raise RuntimeError('Native function missing: '+name)
    a=text.index('{',m.end()); depth=1; i=a+1
    # Pinned functions have no brace literals; lexical comments may have braces.
    while depth:
        if text.startswith('/*',i): i=text.index('*/',i+2)+2;continue
        if text.startswith('//',i): i=text.index('\n',i)+1;continue
        if text[i] in '\"\'':
            q=text[i];i+=1
            while text[i]!=q:
                i+=2 if text[i]=='\\' else 1
            i+=1;continue
        depth += (text[i]=='{')-(text[i]=='}'); i+=1
    return a,i


def body(text,name,new):
    a,b=function(text,name)
    return text[:a]+'{\n'+new+'\n}'+text[b:]


def project_sources(out,project,overlays):
    def save(path,text):
        p=out/path;p.write_text(text)
        overlays.setdefault(path,{})['final_sha256']=hashlib.sha256(p.read_bytes()).hexdigest()
    # Windows enum bitfields are signed: ZERO=17 and MAX=4 must survive
    # their 5/3-bit storage. Keep the native packed word and public enum APIs.
    lp='src/asahi/lib/agx_linker.h';linker=(out/lp).read_text()
    start=linker.index('struct agx_blend_standard {')
    end=linker.index('\n};',start)+3
    original=linker[start:end]
    packed=original.replace('enum pipe_blend_func ', 'unsigned ').replace('enum pipe_blendfactor ', 'unsigned ')
    if original.count('enum pipe_blend_func ')!=2 or original.count('enum pipe_blendfactor ')!=4:
        raise RuntimeError('Native standard blend storage changed')
    save(lp,replace(linker,original,packed))
    hp='src/gallium/drivers/asahi/agx_state.h'
    h=(out/hp).read_text()
    h=replace(h,'#include "agx_helpers.h"', '#include "agx_helpers.h"\n#include "agx_win32_asahi_bo.h"')
    h=replace(h,'   agx_batch_add_bo_internal(batch, bo);', '''#ifdef APPLE_AGX_GPUVA_WINSYS
   AgxWin32AsahiExpectBo(batch, bo, AgxRefNative, bo->handle, 1u);
#endif
   agx_batch_add_bo_internal(batch, bo);''')
    h=replace(h,'struct agx_batch {','struct agx_batch {\n   void *windows_batch; /* stable request/capture/adapter capsule */')
    h=replace(h,'struct agx_context {\n   struct pipe_context base;', '''struct agx_context {
   struct pipe_context base;
   /* Scoped to the frontend draw; rebuilt after native hazard flushes. */
   int (*windows_draw_bindings)(void *);
   void *windows_draw_bindings_data;
   /* D3D IB view base, independent of GPU StartIndexLocation. Scoped to
    * one owner draw and keyed to the original resource so native lowering
    * can replace the IB without inheriting its offset. */
   struct pipe_resource *windows_indirect_index_resource;
   unsigned windows_indirect_index_offset;
   /* SetSamplePositions: the packed word and its sample count, 0 = the
    * standard positions. Used stays set after the first call: batches with
    * other positions may still be open. */
   uint32_t windows_sample_word;
   uint8_t windows_sample_count;
   bool windows_sample_used;''')
    h=replace(h,'void agx_batch_init_state(struct agx_batch *batch);','void agx_batch_init_state(struct agx_batch *batch);\nvoid agx_win32_sample_positions(struct agx_context *ctx);')
    # EXP1070: on Windows every perf_debug message (flush/sync reasons,
    # shadowing, fallbacks) is counted per process, whatever AGX_DBG_PERF says.
    h,n=re.subn(r'#define perf_debug\(dev, \.\.\.\)[^\n]*\\\n(?:[^\n]*\\\n)*[^\n]*while \(0\)\n',
        lambda m:'#ifdef _WIN32\n#ifdef __cplusplus\nextern "C"\n#endif\nvoid AgxWin32PerfNote(const char *fmt, ...);\n'
                 '#define perf_debug(dev, ...) do { (void)(dev); AgxWin32PerfNote(__VA_ARGS__); } while (0)\n'
                 '#else\n'+m.group(0)+'#endif\n',h)
    if n!=1: raise RuntimeError('perf_debug definition changed')
    save(hp,h)
    dp='src/asahi/lib/agx_device.h';device=(out/dp).read_text()
    device=replace(device,'   return util_sparse_array_get(&dev->bo_map, handle);',
        '   extern struct agx_bo *AgxWin32AsahiLookupBo(struct agx_device *, uint32_t);\n   return AgxWin32AsahiLookupBo(dev, handle);')
    save(dp,device)
    original_device=(out/'src/asahi/lib/agx_device.c').read_text()
    pure=original_device[:original_device.index('#include')]+'#include "agx_device.h"\n#include "agx_compile.h"\n#include "util/bitscan.h"\n#include "util/u_tristate.h"\n'
    for name,decl in (('agx_get_num_cores','unsigned'),('agx_gather_device_key','struct agx_device_key')):
        a,b=function(original_device,name)
        start=original_device.rfind(decl+'\n'+name,0,a)
        if start<0: raise RuntimeError('Pure device declaration missing: '+name)
        pure+=original_device[start:b]+'\n'
    save('src/asahi/lib/agx_win32_device_key.c',pure)
    # EXP1069: per-device zero/scratch pages replace Asahi's fixed VM pages.
    ap='src/asahi/lib/agx_abi.h';abi=(out/ap).read_text()
    abi=replace(abi,'#define AGX_ZERO_PAGE_ADDRESS (((uint64_t)1) << 32)','''#ifdef _WIN32
/* EXP1069: no VM-wide fixed pages on Windows; the thread that builds a
 * device's commands publishes that device's zero/scratch page VAs. */
extern __declspec(thread) uint64_t agx_win32_zero_page_va;
extern __declspec(thread) uint64_t agx_win32_scratch_page_va;
#define AGX_ZERO_PAGE_ADDRESS (agx_win32_zero_page_va)
#else
#define AGX_ZERO_PAGE_ADDRESS (((uint64_t)1) << 32)
#endif''')
    abi=replace(abi,'#define AGX_SCRATCH_PAGE_ADDRESS (AGX_ZERO_PAGE_ADDRESS + AGX_ZERO_PAGE_SIZE)','''#ifdef _WIN32
#define AGX_SCRATCH_PAGE_ADDRESS (agx_win32_scratch_page_va)
#else
#define AGX_SCRATCH_PAGE_ADDRESS (AGX_ZERO_PAGE_ADDRESS + AGX_ZERO_PAGE_SIZE)
#endif''')
    save(ap,abi)
    bp='src/gallium/drivers/asahi/agx_batch.c'
    s=(out/bp).read_text()
    # GPU timestamps (EXP1341): a D3D TIMESTAMP follows every previous
    # command, also batches a barrier already submitted (Dispatch11 flushes
    # its compute batch); the winsys fills their slots from the KMD record
    # at cleanup (AgxWin32AsahiBatchTimestamps).
    s=replace(s,'''   foreach_active(ctx, idx) {
      agx_batch_add_timestamp_query(&ctx->batches.slots[idx], q);
   }
}''','''   foreach_active(ctx, idx) {
      agx_batch_add_timestamp_query(&ctx->batches.slots[idx], q);
   }
   foreach_submitted(ctx, idx) {
      agx_batch_add_timestamp_query(&ctx->batches.slots[idx], q);
   }
}''')
    s=s.replace('#include <xf86drm.h>','/* Windows runtime owns synchronization. */')
    s=s.replace('#include "vdrm.h"','')
    s=s.replace('#include "asahi/lib/agx_device_virtio.h"','#include "agx_device.h"')
    s=replace(s,'#include "agx_state.h"','#include "agx_state.h"\n#include "agx_win32_asahi_batch.h"')
    # EXP1207: the batch pools record into cached shadows, published into
    # their allocations at submission (agx_win32_gpuva_batch.c).
    s=replace(s,'''   agx_pool_init(&batch->pool, dev, "Batch pool", 0, true);
   agx_pool_init(&batch->pipeline_pool, dev, "Batch low VA pool", AGX_BO_LOW_VA,
                 true);''','''#ifdef APPLE_AGX_GPUVA_WINSYS
   agx_pool_init(&batch->pool, dev, "Batch pool", AGX_WIN32_BO_SHADOW, true);
   agx_pool_init(&batch->pipeline_pool, dev, "Batch low VA pool",
                 AGX_BO_LOW_VA | AGX_WIN32_BO_SHADOW, true);
#else
   agx_pool_init(&batch->pool, dev, "Batch pool", 0, true);
   agx_pool_init(&batch->pipeline_pool, dev, "Batch low VA pool", AGX_BO_LOW_VA,
                 true);
#endif''')
    a,b=function(s,'agx_batch_init');part=s[a:b]
    begin=part.index('   if (!batch->syncobj) {');end=part.index('   agx_batch_mark_active(batch);',begin)
    part=part[:begin]+'''   agx_batch_mark_active(batch);
   if (!AgxWin32AsahiBatchBegin(batch)) {
      ctx->any_faults = true;
      ((AGX_WIN32_ASAHI_BACKEND *)dev->windows_private)->Failed = 1;
   }
'''+part[end+len('   agx_batch_mark_active(batch);'):]
    s=s[:a]+part+s[b:]
    a,b=function(s,'agx_batch_cleanup');part=s[a:b]
    part=replace(part,'   assert(batch->ctx == ctx);','''   /* GPU timestamps: the winsys writes the KMD's values into this batch's
    * slot of ctx->timestamps after Poll, before they are read below. */
   if (!AgxWin32AsahiBatchPoll(batch, 0) || !AgxWin32AsahiBatchTimestamps(batch) ||
       !AgxWin32AsahiBatchRelease(batch)) return;
   assert(batch->ctx == ctx);''')
    part=part.replace('      agx_batch_print_stats(dev, batch);','      /* Windows completion is the existing ordered runtime marker. */')
    s=s[:a]+part+s[b:]
    s=body(s,'agx_cleanup_batches','''   unsigned i;
   foreach_submitted(ctx, i) {
      struct agx_batch *batch = &ctx->batches.slots[i];
      if (AgxWin32AsahiBatchPoll(batch, 0)) {
         agx_batch_cleanup(ctx, batch, false);
         if (!agx_batch_is_submitted(batch)) return i;
      }
   }
   return -1;''')
    # Q21: BatchBegin's completed-batch cleanup follows pool/encoder creation.
    # Return those BOs to the existing cache before allocating a new batch,
    # while preserving active-key reuse and every pending completion fence.
    s=replace(s, '   /* Look for a free batch */', '''#ifdef APPLE_AGX_GPUVA_WINSYS
   AGX_WIN32_ASAHI_BACKEND *backend =
      (AGX_WIN32_ASAHI_BACKEND *)agx_device(ctx->base.screen)->windows_private;
   if (backend && backend->ReclaimBeforeBatch) {
      /* Poll(0) only reclaims proven completion; never synchronize a pending
       * render to make room here. Cleanup also snapshots queries/timestamps.
       * Keep the pass bounded even if a future cleanup changes its result. */
      for (unsigned reclaimed = 0; reclaimed < AGX_MAX_BATCHES; ++reclaimed) {
         if (agx_cleanup_batches(ctx) < 0)
            break;
      }
   }
#endif

   /* Look for a free batch */''')
    a,b=function(s,'agx_get_in_sync');start=s.rfind('static int',0,a)
    s=s[:start]+'#ifndef _WIN32\n'+s[start:b]+'\n#endif\n'+s[b:]
    s=body(s,'agx_batch_submit','''   /* G2: a compute-only batch submits its compute command alone.
    * D3D-G1: a render batch's compute command runs first in the same
    * submission and the render waits on it, as upstream submits both. */
   bool entered = render ?
      ((compute != NULL) == (batch->cdm.bo != NULL)) &&
         AgxWin32AsahiBatchFinish(batch, render, compute) :
      compute != NULL && AgxWin32AsahiBatchFinishCompute(batch, compute);
   if (!entered && !AgxWin32AsahiBatchAbort(batch)) { ctx->any_faults = true; return; }
   agx_batch_mark_submitted(batch);
   if (ctx->batch == batch) ctx->batch = NULL;
   if (!entered) ctx->any_faults = true;
   /* The event may already be signalled before flush returns. Keep the
    * capsule until explicit Windows retirement so the owner can snapshot the
    * exact completed graph and submission result without a dangling pointer.
    * Normal explicit sync/next-native cleanup paths still perform retirement. */''')
    s=body(s,'agx_sync_batch','''   if (agx_batch_is_active(batch)) agx_flush_batch(ctx, batch);
   if (!agx_batch_is_submitted(batch)) return;
   if (!AgxWin32AsahiBatchPoll(batch, 1000)) { ctx->any_faults = true; return; }
   agx_batch_cleanup(ctx, batch, false);''')
    s=body(s,'agx_batch_reset','''   if (!AgxWin32AsahiBatchAbort(batch)) return;
   if (agx_batch_is_active(batch)) agx_batch_mark_submitted(batch);
   if (ctx->batch == batch) ctx->batch = NULL;
   /* Cancelled native clear/draw may already own writer records. */
   agx_batch_cleanup(ctx, batch, false);''')
    s=replace(s,'   /* Batch is now free */','   if (agx_batch_is_submitted(batch) || agx_batch_is_active(batch)) return NULL;\n\n   /* Batch is now free */')
    s=replace(s,'   assert(util_framebuffer_state_equal(&ctx->framebuffer, &ctx->batch->key));','   if (!ctx->batch) return NULL;\n   assert(util_framebuffer_state_equal(&ctx->framebuffer, &ctx->batch->key));')
    # EXP1927: Windows can refuse an encoder/batch after MakeResident OOM.
    # Do not publish that batch to callers which immediately encode CDM state.
    # Keep ctx->batch/active ownership intact for the normal abort/cleanup path.
    s=body(s,'agx_get_compute_batch','''   if (ctx->any_faults)
      return NULL;

   agx_dirty_all(ctx);
   struct pipe_framebuffer_state key = {.width = AGX_COMPUTE_BATCH_WIDTH};
   ctx->batch = agx_get_batch_for_framebuffer(ctx, &key);
   if (ctx->any_faults)
      return NULL;
   if (!ctx->batch || !ctx->batch->cdm.bo || !ctx->batch->cdm.current) {
      ctx->any_faults = true;
      return NULL;
   }
   return ctx->batch;''')
    save(bp,s)
    qp='src/gallium/drivers/asahi/agx_query.c';query=(out/qp).read_text()
    # EXP1928: a failed Windows backend returns NULL from agx_bo_create.
    # Query construction must propagate allocation/map failure to the frontend,
    # which already handles a NULL query, without leaking a BO or an OQ slot.
    query=replace(query,'''   struct agx_query *query = calloc(1, sizeof(struct agx_query));''','''   struct agx_query *query = calloc(1, sizeof(struct agx_query));
   if (!query)
      return NULL;''')
    query=replace(query,'''                                0, AGX_BO_WRITEBACK, "Query");
      query->ptr''','''                                0, AGX_BO_WRITEBACK, "Query");
      if (!query->bo) {
         free(query);
         return NULL;
      }
      query->ptr''')
    query=replace(query,'''   if (!query->ptr.gpu) {
      free(query);''','''   if (!query->ptr.gpu || !query->ptr.cpu) {
      agx_bo_unreference(agx_device(ctx->screen), query->bo);
      free(query);''')
    query=replace(query,'''   struct agx_oq_heap *heap = rzalloc(ctx, struct agx_oq_heap);
   ralloc_set_destructor''','''   struct agx_oq_heap *heap = rzalloc(ctx, struct agx_oq_heap);
   if (!heap)
      return NULL;
   ralloc_set_destructor''')
    query=replace(query,'''                    AGX_BO_WRITEBACK, "Occlusion query heap");''','''                    AGX_BO_WRITEBACK, "Occlusion query heap");
   if (!heap->bo) {
      ralloc_free(heap);
      return NULL;
   }''')
    query=replace(query,'''   /* Find first available */
   int ffs''','''   if (!heap)
      return (struct agx_ptr){NULL, 0};

   /* Find first available */
   int ffs''')
    query=replace(query,'''   /* Allocate it */
   unsigned index''','''   /* Do not consume a shared slot until its CPU mapping is usable. */
   void *map = agx_bo_map(heap->bo);
   if (!map)
      return (struct agx_ptr){NULL, 0};

   /* Allocate it */
   unsigned index''')
    query=replace(query,'''      (uint8_t *)agx_bo_map(heap->bo) + offset,''','''      (uint8_t *)map + offset,''')
    a,b=function(query,'agx_end_query');part=query[a:b]
    old='''   case PIPE_QUERY_TIMESTAMP: {
      /* Timestamp logically written now, set up batches to MAX their finish
       * time in. If there are no batches, it's just the current time stamp.
       */
      agx_add_timestamp_end_query(ctx, query);

      uint64_t *value = query->ptr.cpu;
      *value = agx_get_gpu_timestamp(dev);

      return true;
   }'''
    # GPU timestamps (docs/superpowers/plans/2026-10-16-gpu-timestamps.md):
    # Asahi's TIMESTAMP end stays: the batches' firmware end times come back
    # from the KMD (AgxWin32AsahiBatchTimestamps) and agx_get_gpu_timestamp
    # is the winsys's estimate of the firmware clock now.
    if old not in part: raise RuntimeError('agx_end_query TIMESTAMP changed')
    query=query[:a]+part+query[b:]
    # D3D-G3: D3D GetData polls. Without `wait`, submit the query's writers
    # and report not-ready until every one completed (polled, then retired
    # by agx_cleanup_batches) instead of blocking the caller.
    query=replace(query,'''   /* TODO: Honour `wait` */
   sync_query_writers(ctx, query, "Reading query results");''','''   if (!wait) {
      flush_query_writers(ctx, query, "Polling query results");
      while (is_query_busy(ctx, query) && agx_cleanup_batches(ctx) >= 0)
         ;
      if (is_query_busy(ctx, query))
         return false;
   }
   sync_query_writers(ctx, query, "Reading query results");''')
    # RC6 / EXP1945: query copies consume a raw GPU address. The producer's
    # BO reference does not cover this later compute batch, and queries with
    # CPU-updated counters may not have a producer batch at all. Track the
    # source just like the destination so Windows restores trimmed backing
    # and keeps it resident through the consuming submission's retirement.
    query=replace(query,'''   /* Set params */
   agx_batch_writes_range(batch, rsrc, offset, result_type_size(result_type));''','''   /* The query source is read by the copy kernel, including the shared
    * occlusion heap. A raw address alone does not enter the BO list. */
   agx_batch_add_bo(batch, is_occlusion(query) ? ctx->oq->bo : query->bo);

   /* Set params */
   agx_batch_writes_range(batch, rsrc, offset, result_type_size(result_type));''')
    save(qp,query)
    # Real draw entrypoint is wrapped so every native early return unwinds the
    # stable root. No manually constructed command/capture substitutes this call.
    sp='src/gallium/drivers/asahi/agx_state.c';s=(out/sp).read_text()
    a,b=function(s,'agx_index_buffer_rsrc_ptr')
    s=s[:a]+replace(s[a:b], '   return agx_map_gpu(rsrc);', '''   struct agx_context *ctx = batch->ctx;
   unsigned offset = info->index.resource == ctx->windows_indirect_index_resource ?
      ctx->windows_indirect_index_offset : 0;
   if (offset) {
      if (!info->index_size || offset % info->index_size ||
          offset >= rsrc->base.width0 || offset >= *extent) {
         *extent = 0;
         AgxWin32AsahiMarkContextFault(ctx, (5u << 16) | __LINE__);
         return 0;
      }
      *extent = ALIGN_POT(*extent - offset, 4);
   }
   return agx_map_gpu(rsrc) + offset;''')+s[b:]
    s=replace(s,'#include "agx_win32_pipeline.inc"','#include "agx_win32_pipeline.inc"\n#include "agx_win32_asahi_batch.h"')
    sample_count='''
/* The sample count of the positions in force; 0, the standard ones, for
 * u_blitter's own draws: clears, copies and resolves cover whole pixels. */
static unsigned
agx_win32_sample_count(const struct agx_context *ctx)
{
   return ctx->blitter && ctx->blitter->running ? 0 : ctx->windows_sample_count;
}
'''
    s=replace(s,'#include "agx_win32_asahi_batch.h"','#include "agx_win32_asahi_batch.h"\n#include "agx_win32_sample_positions.h"\n'+sample_count)
    s=replace(s,'''   batch->uniforms.ppp_multisamplectl =
      agx_default_sample_positions(batch->tilebuffer_layout.nr_samples);''','''   batch->uniforms.ppp_multisamplectl = AgxWin32SamplePositionsWord(
      batch->tilebuffer_layout.nr_samples, agx_win32_sample_count(batch->ctx),
      batch->ctx->windows_sample_word,
      agx_default_sample_positions(batch->tilebuffer_layout.nr_samples));''')
    a,b=function(s,'agx_draw_vbo');decl=s.rfind('static void',0,a);signature=s[decl:a]
    renamed=signature.replace('agx_draw_vbo(','agx_draw_vbo_windows_body(')
    sample_positions='''/* Before an application's draw or clear takes its batch: ends a batch that
 * drew with other positions. A draw of u_blitter joins the batch as it is:
 * its caller (agx_clear) may hold that batch. */
void
agx_win32_sample_positions(struct agx_context *ctx)
{
   if (ctx->blitter && ctx->blitter->running)
      return;
   struct agx_batch *batch = agx_get_batch(ctx);
   if (!batch || !batch->initialized)
      return;
   unsigned samples = batch->tilebuffer_layout.nr_samples;
   uint32_t wanted = AgxWin32SamplePositionsWord(
      samples, agx_win32_sample_count(ctx), ctx->windows_sample_word,
      agx_default_sample_positions(samples));
   switch (AgxWin32SamplePositionsStep(batch->initialized, batch->draws,
                                       batch->uniforms.ppp_multisamplectl, wanted)) {
   case AGX_WIN32_SAMPLES_REWRITE:
      batch->uniforms.ppp_multisamplectl = wanted;
      break;
   case AGX_WIN32_SAMPLES_SPLIT:
      agx_flush_batch_for_reason(ctx, batch, "Sample positions");
      break;
   default:
      break;
   }
}

'''
    wrapper=signature+'''{
   struct agx_context *ctx = agx_context(pctx);
   AgxWin32AsahiPublishPages(agx_device(pctx->screen));
   /* EXP1061: Draw(0)/DrawIndexed(0) and zero-instance draws are D3D no-ops
    * that d3d10umd forwards unchanged; refusing them below poisoned the
    * context for good (Notepad: noise surfaces, no text). */
   if (!indirect && num_draws == 1 && draws &&
       (!draws[0].count || !info->instance_count))
      return;
   /* EXP1287: Asahi's CPU render condition flushes and retires the
    * predicate's writer -- the very batch this draw would enter. As
    * upstream, it is evaluated first, here before the batch is taken (the
    * body no longer evaluates it; DrawAuto and multi-draw re-enter here). */
   int (*bindings)(void *) = ctx->windows_draw_bindings;
   ctx->windows_draw_bindings = NULL;
   bool render = agx_render_condition_check(ctx);
   ctx->windows_draw_bindings = bindings;
   if (unlikely(!render))
      return;
   if (indirect && indirect->count_from_stream_output) {
      /* DrawAuto is expanded by upstream Asahi into a direct draw.  The graph
       * gate validates the exact count-from-XFB form before the CPU read; the
       * recursive direct call below owns normal batch creation and entry. */
      agx_draw_vbo_windows_body(pctx, info, drawid_offset, indirect, draws,
                                num_draws);
      return;
   }
   if (!AgxWin32AsahiBatchDrawAllowed(ctx, info, drawid_offset, indirect, draws, num_draws)) {
      AgxWin32AsahiBatchTraceDraw(ctx, ctx->batch, 1u);
      /* EXP1063: refused before any batch work; the backend decides whether
       * the draw is dropped or the context fails. */
      if (ctx->any_faults ||
          !AgxWin32AsahiBatchDrawRefused(ctx, info, indirect, draws, num_draws))
         return;
      ctx->any_faults = true; return;
   }
   /* EXP1189: as upstream, legalize feedback loops and transform-feedback
    * writes before taking the batch: they may flush the bound render
    * target's writer, i.e. this batch. Taken first, an empty batch was
    * reset under the entered draw (capsule freed), the body drew into a new
    * one and Leave faulted the context. Application heap bindings must join
    * the batch AFTER these flushes. Internal legalization draws must not
    * inherit application heaps, and the body must not legalize again after
    * those heaps have registered new readers. */
   ctx->windows_draw_bindings = NULL;
   agx_legalize_feedback_loops(ctx);
   agx_legalize_xfb(ctx);
   /* Like the legalization, before the application's bindings: it may end
    * the batch they would join. */
   if (unlikely(ctx->windows_sample_used) && !ctx->any_faults)
      agx_win32_sample_positions(ctx);
   bool bound = !ctx->any_faults &&
                (!bindings || bindings(ctx->windows_draw_bindings_data));
   ctx->windows_draw_bindings = bindings;
   if (!bound) {
      ctx->any_faults = true;
      return;
   }
   struct agx_batch *batch = agx_get_batch(ctx);
   /* One check per line: the fault receipt site names the refusing check. */
   if (!batch) {
      AgxWin32AsahiBatchTraceDraw(ctx, batch, 2u);
      ctx->any_faults = true; return;
   }
   if (!AgxWin32AsahiBatchPrepareDraw(batch,info,indirect,draws)) {
      AgxWin32AsahiBatchTraceDraw(ctx, batch, 2u);
      ctx->any_faults = true; return;
   }
   if (!AgxWin32AsahiBatchEnter(batch)) {
      AgxWin32AsahiBatchTraceDraw(ctx, batch, 2u);
      ctx->any_faults = true; return;
   }
   agx_draw_vbo_windows_body(pctx, info, drawid_offset, indirect, draws, num_draws);
   AgxWin32AsahiBatchTraceDraw(ctx, batch, 3u);
   if (!AgxWin32AsahiBatchLeave(batch)) {
      AgxWin32AsahiBatchTraceDraw(ctx, batch, 4u);
      ctx->any_faults = true;
   }
}
'''
    # EXP1202 receipt-only (GPUVA profile): time per phase of the native draw
    # body -- batch/index setup, shader variants, descriptors and uploads,
    # agx_encode_state (pipelines), VDM emission -- read by the ICD.
    drawbody=s[a:b]
    drawbody=replace(drawbody,
        '   if (unlikely(!agx_render_condition_check(ctx)))\n      return;\n\n','')
    drawbody=replace(drawbody,
        '   agx_legalize_feedback_loops(ctx);\n   agx_legalize_xfb(ctx);',
        '   /* The Windows wrapper legalizes before binding frontend heaps. */')
    def mark(text, line, phase, after):
        i=text.index(line)
        cut=i+len(line) if after else i
        return text[:cut]+'   AGX_WIN32_DRAW_PHASE(%d);\n'%phase+text[cut:]
    drawbody=mark(drawbody,'   struct agx_batch *batch = agx_get_batch(ctx);\n',0,True)
    drawbody=mark(drawbody,'   agx_batch_init_state(batch);\n',1,True)
    drawbody=mark(drawbody,'   agx_update_descriptors(batch, ctx->vs);\n',2,False)
    drawbody=mark(drawbody,'   uint8_t *out = agx_encode_state(batch, batch->vdm.current);\n',3,False)
    drawbody=mark(drawbody,'   uint8_t *out = agx_encode_state(batch, batch->vdm.current);\n',4,True)
    drawbody=mark(drawbody,'   batch->draws++;\n',5,False)
    phase_decl='''#ifdef APPLE_AGX_GPUVA_WINSYS
void AgxWin32AsahiDrawPhase(unsigned phase);
extern int AgxWin32AsahiDrawPhasesOn;
#define AGX_WIN32_DRAW_PHASE(i) \\
   do { if (unlikely(AgxWin32AsahiDrawPhasesOn)) AgxWin32AsahiDrawPhase(i); } while (0)
#else
#define AGX_WIN32_DRAW_PHASE(i) ((void)0)
#endif
'''
    s=s[:decl]+phase_decl+signature.rstrip()+';\n'+renamed+drawbody+'\n'+sample_positions+wrapper+s[b:]
    # A graphics GS batch temporarily owns the real CDM encoder. Switch the
    # active capture scope only around the upstream preraster launches.
    a,b=function(s,'agx_launch_gs_prerast');part=s[a:b]
    part=replace(part,'''   if (!batch->cdm.bo) {
      batch->cdm = agx_encoder_allocate(batch, dev);
   }
''','''   if (!batch->cdm.bo) {
      batch->cdm = agx_encoder_allocate(batch, dev);
   }
   if (!AgxWin32AsahiBatchComputeEnter(batch)) {
      ctx->any_faults = true; return;
   }
''')
    part=part[:-1]+'''   if (!AgxWin32AsahiBatchComputeLeave(batch)) {
      ctx->any_faults = true;
   }
}'''
    s=s[:a]+part+s[b:]
    a,b=function(s,'agx_launch_grid');part=s[a:b]
    part=replace(part,'   struct agx_batch *batch = agx_get_compute_batch(ctx);', '''   struct agx_batch *batch = agx_get_compute_batch(ctx);
#ifdef APPLE_AGX_GPUVA_WINSYS
   AgxWin32AsahiCaptureComputeRefs(batch, info);
#endif''')
    s=s[:a]+part+s[b:]
    # EXP1925: a failed decompression leaves the old, non-writeable layout.
    # Do not assert or bind it as though the transition had succeeded.
    s=replace(s,'''         agx_legalize_compression(ctx, rsrc, image->format);

         if (image->shader_access & PIPE_IMAGE_ACCESS_WRITE)''','''         agx_legalize_compression(ctx, rsrc, image->format);
         if (ctx->any_faults)
            return;

         if (image->shader_access & PIPE_IMAGE_ACCESS_WRITE)''')
    save(sp,s)
    pp='src/gallium/drivers/asahi/agx_pipe.c';s=(out/pp).read_text()
    # GPU timestamps: upstream agx_flush_compute names comp_start for the
    # end too, so comp_end -- which agx_batch_cleanup reads -- was never
    # written; the end goes to comp_end.
    s=replace(s,'      cmdbuf->ts.end.offset = timestamp_offset(batch, comp_start);',
              '      cmdbuf->ts.end.offset = timestamp_offset(batch, comp_end);')
    s=s.replace('#include <xf86drm.h>','/* Windows synchronization belongs to UMD. */')
    # u_drm.h contains pure modifier-array helpers and is portable.
    s=s.replace('#include "asahi/lib/decode.h"','#include "agx_device.h"\n#include "libagx_shaders.h"\n#include "asahi/lib/decode.h"')
    s=replace(s,'#include "agx_state.h"','#include "agx_state.h"\n#include "agx_win32_asahi_batch.h"')
    s=s.replace('#include "gallium/auxiliary/renderonly/renderonly.h"','')
    for excluded in ('agx_resource_from_handle','agx_resource_get_handle','agx_resource_get_param'):
        a,b=function(s,excluded);start=s.rfind('static ',0,a)
        s=s[:start]+'#ifndef _WIN32\n'+s[start:b]+'\n#endif\n'+s[b:]
    s=s.replace('   if (rsrc->scanout)\n      renderonly_scanout_destroy(rsrc->scanout, agx_screen->dev.ro);','')
    s=s.replace('   if (screen->dev.ro)\n      screen->dev.ro->destroy(screen->dev.ro);','')
    s=s.replace('strcasestr(util_get_process_name(), "ryujinx")', 'windows_strcasestr(util_get_process_name(), "ryujinx")')
    marker='#include "agx_win32_asahi_batch.h"'
    s=s.replace(marker,marker+'''\nstatic const char *windows_strcasestr(const char *s, const char *needle) {
   if (!s || !needle) return NULL;
   size_t n = strlen(needle);
   for (; *s; ++s) if (_strnicmp(s, needle, n) == 0) return s;
   return n ? NULL : s;
}
''',1)
    # Flush still calls the original native render finalization and cmdbuf
    # constructor. The internal DRM-named value is never sent to Linux APIs.
    s=body(s,'agx_flush_batch','''   if (!agx_batch_is_active(batch) || agx_batch_is_submitted(batch)) return;
   if (!batch->draws && !batch->cdm.bo &&
       !(batch->vdm.bo && (batch->clear || batch->initialized))) {
      if (!AgxWin32AsahiBatchAbort(batch)) { ctx->any_faults = true; return; }
      agx_batch_reset(ctx, batch);
      return;
   }
   /* G2: a compute-only batch (agx_get_compute_batch: buffer copies, query
    * copies, grid launches) is one compute command, as upstream submits it. */
   if (agx_batch_is_compute(batch)) {
      struct drm_asahi_cmd_compute compute_only;
      if (ctx->any_faults || !batch->cdm.bo || batch->vdm.bo) {
         ctx->any_faults = true;
         if (AgxWin32AsahiBatchAbort(batch)) agx_batch_reset(ctx, batch);
         return;
      }
      if (!AgxWin32AsahiBatchComputeEnter(batch)) {
         ctx->any_faults = true; return;
      }
      agx_flush_compute(ctx, batch, &compute_only);
      if (!AgxWin32AsahiBatchComputeLeave(batch) ||
          !AgxWin32AsahiBatchComputeFinalize(batch, batch->cdm.current)) {
         ctx->any_faults = true; return;
      }
      agx_batch_submit(ctx, batch, &compute_only, NULL);
      return;
   }
   if (ctx->any_faults || !batch->vdm.bo || !batch->initialized ||
       (!batch->draws && !batch->clear)) {
      ctx->any_faults = true;
      if (AgxWin32AsahiBatchAbort(batch)) agx_batch_reset(ctx, batch);
      return;
   }
   struct drm_asahi_cmd_compute compute_storage;
   struct drm_asahi_cmd_compute *compute = NULL;
   if (batch->cdm.bo) {
      if (!AgxWin32AsahiBatchComputeEnter(batch)) {
         ctx->any_faults = true; return;
      }
      agx_flush_compute(ctx, batch, &compute_storage);
      if (!AgxWin32AsahiBatchComputeLeave(batch)) {
         ctx->any_faults = true; return;
      }
      if (!AgxWin32AsahiBatchComputeFinalize(batch,batch->cdm.current)) {
         ctx->any_faults = true; return;
      }
      compute = &compute_storage;
   }
   /* D3D-G1: the render is finalized inside the batch scope whether or not
    * its draws launched compute work. */
   if (!AgxWin32AsahiBatchEnter(batch)) {
      ctx->any_faults = true;
      if (AgxWin32AsahiBatchAbort(batch)) agx_batch_reset(ctx, batch);
      return;
   }
   struct drm_asahi_cmd_render render;
#ifdef APPLE_AGX_GPUVA_WINSYS
   /* EXP1201 receipt-only: the kinds of batches submitted (framebuffer
    * size, draws bucket, clear mask, depth), counted by text by the ICD.
    * rc76: the D3D12 receipt folds digits to '#' (EXP2000 could not tell a
    * clear-only pass from a one-draw pass), so the draws bucket is a word
    * (none, one, few 2-9, tens, many), the clear and load masks letters
    * (Z depth, S stencil, a-h colour buffers 0-7; '-' none) and depth y/n. */
   char clear_letters[11], load_letters[11];
   for (unsigned m = 0; m < 2; ++m) {
      const unsigned bits = m ? batch->load & ~batch->clear : batch->clear;
      char *out = m ? load_letters : clear_letters;
      unsigned n = 0;
      if (bits & PIPE_CLEAR_DEPTH) out[n++] = 'Z';
      if (bits & PIPE_CLEAR_STENCIL) out[n++] = 'S';
      for (unsigned rt = 0; rt < PIPE_MAX_COLOR_BUFS; ++rt)
         if (bits & (PIPE_CLEAR_COLOR0 << rt)) out[n++] = (char)('a' + rt);
      if (!n) out[n++] = '-';
      out[n] = 0;
   }
   perf_debug_ctx(ctx, "submit %ux%u d%s c%s l%s z%s", batch->key.width,
                  batch->key.height,
                  !batch->draws ? "none" : batch->draws == 1 ? "one" :
                  batch->draws < 10 ? "few" : batch->draws < 100 ? "tens" : "many",
                  clear_letters, load_letters,
                  batch->key.zsbuf.texture != NULL ? "y" : "n");
#endif
   agx_flush_render(ctx, batch, &render);
#ifdef APPLE_AGX_GPUVA_WINSYS
   if (render.fragment_helper.binary) /* EXP1317 receipt-only */
      AgxWin32AsahiScratchReceipt(ctx, 1u, &render);
#endif
   if (!AgxWin32AsahiBatchLeave(batch)) { ctx->any_faults = true; return; }
   agx_batch_submit(ctx, batch, compute, &render);''')
    # CS 1.6 ICD (EXP1146): Mesa's GL frontend asks for a fence on glFinish
    # and SwapBuffers and waits on screen->fence_finish; the D3D10 frontend
    # never asks (it would have faulted every context). Windows batches
    # complete by event + stamp polling (agx_sync_batch), so a fence request
    # waits for every submitted batch and returns a fence that is signalled
    # by construction; a failed wait leaves the context faulted, no fence.
    # EXP1148: st/mesa calls flush_resource on the window back buffer before
    # SwapBuffers. Upstream converts a non-shareable BO into a SHARED one
    # (Linux dma-buf export); the Windows BO layer refuses AGX_BO_SHAREABLE,
    # so transition_resource got no resource and asserted. Windows shares
    # through kernel allocations, never BO export, and the ICD displays by
    # CPU readback: flushing the resource's writer is the whole contract.
    # The D3D10 frontend never calls flush_resource.
    s=body(s,'agx_flush_resource','''   agx_flush_writer(agx_context(pctx), agx_resource(pres), "flush_resource");''')
    # EXP1925: resource_create can fail under memory pressure. The release
    # UMD previously passed its NULL result into agx_flush_writer. Preserve
    # the old resource until every copy and its flush have succeeded, and
    # route failure through the existing sticky context-fault contract.
    s=replace(s,'''   struct agx_resource *new_res =
      agx_resource(pctx->screen->resource_create(pctx->screen, templ));

   assert(new_res);''','''   struct agx_context *ctx = agx_context(pctx);
   if (ctx->any_faults)
      return;

   struct agx_resource *new_res =
      agx_resource(pctx->screen->resource_create(pctx->screen, templ));
   if (!new_res) {
      ctx->any_faults = true;
      return;
   }''')
    s=replace(s,'''                               &rsrc->base, level, &box);
   }

   /* Flush the blits out''','''                               &rsrc->base, level, &box);
      if (ctx->any_faults) {
         pipe_resource_reference((struct pipe_resource **)&new_res, NULL);
         return;
      }
   }

   /* Flush the blits out''')
    s=replace(s,'''   agx_flush_writer(agx_context(pctx), new_res, "flush_resource");

   /* Copy the bind flags''','''   agx_flush_writer(ctx, new_res, "flush_resource");
   if (ctx->any_faults) {
      pipe_resource_reference((struct pipe_resource **)&new_res, NULL);
      return;
   }

   /* Copy the bind flags''')
    s=replace(s,'''   bool staging_blit = ail_is_level_logically_compressed(&rsrc->layout, level);''','''   bool staging_blit = ail_is_level_logically_compressed(&rsrc->layout, level);
#ifdef APPLE_AGX_GPUVA_WINSYS
   /* EXP1200 receipt-only: which textures the CPU writes through a staging
    * blit (counted by text by the ICD's perf-note receipt). */
   if (staging_blit && (usage & PIPE_MAP_WRITE))
      perf_debug_ctx(ctx, "CPU staging %ux%u f%u l%u v%u b%x w%u",
                     rsrc->base.width0, rsrc->base.height0,
                     (unsigned)rsrc->base.format, level,
                     (unsigned)agx_resource_valid(rsrc, level),
                     (unsigned)resource->bind,
                     (unsigned)(box->width == u_minify(rsrc->base.width0, level) &&
                                box->height == u_minify(rsrc->base.height0, level)));
#endif''')
    # EXP1195 (GPUVA profile): pipe fences are real. A flush that asks for
    # a fence submits like any flush and returns a fence holding the device's
    # newest accepted submission's completion fence (the GPU completes them in
    # order); fence_finish polls it with timeout 0 and waits otherwise. The
    # EXP1146 fence (sync every batch, return a signalled fence) blocked the
    # caller at fence creation -- glFenceSync and the ICD's present ring could
    # never test a fence without waiting. The D3D10 profile keeps EXP1146.
    s=replace(s,'static void\nagx_flush(struct pipe_context *pctx,','''#ifdef APPLE_AGX_GPUVA_WINSYS
#include "util/os_time.h"
struct agx_windows_fence {
   struct pipe_reference reference;
   struct agx_device *dev;
   uint64_t value; /* 0: nothing was submitted, signalled */
};

static void
agx_windows_fence_reference(struct pipe_screen *screen,
                            struct pipe_fence_handle **ptr,
                            struct pipe_fence_handle *fence)
{
   struct agx_windows_fence *old = (struct agx_windows_fence *)*ptr;
   struct agx_windows_fence *new_ = (struct agx_windows_fence *)fence;
   (void)screen;
   if (pipe_reference(old ? &old->reference : NULL,
                      new_ ? &new_->reference : NULL))
      free(old);
   *ptr = fence;
}

static bool
agx_windows_fence_finish(struct pipe_screen *screen, struct pipe_context *ctx,
                         struct pipe_fence_handle *fence, uint64_t timeout)
{
   struct agx_windows_fence *f = (struct agx_windows_fence *)fence;
   (void)screen; (void)ctx;
   if (!f) return false;
   if (AgxWin32AsahiFenceSignalled(f->dev, f->value)) return true;
   if (!timeout) return false;
   if (timeout == OS_TIMEOUT_INFINITE)
      return AgxWin32AsahiFenceWait(f->dev, f->value) != 0;
   int64_t end = os_time_get_nano() + (int64_t)MIN2(timeout, (uint64_t)INT64_MAX / 2);
   while (!AgxWin32AsahiFenceSignalled(f->dev, f->value)) {
      if (os_time_get_nano() >= end) return false;
      os_time_sleep(50);
   }
   return true;
}
#else
static char agx_windows_fence_storage;
#define AGX_WINDOWS_SIGNALLED_FENCE \\
   ((struct pipe_fence_handle *)&agx_windows_fence_storage)

static void
agx_windows_fence_reference(struct pipe_screen *screen,
                            struct pipe_fence_handle **ptr,
                            struct pipe_fence_handle *fence)
{
   (void)screen;
   *ptr = fence;
}

static bool
agx_windows_fence_finish(struct pipe_screen *screen, struct pipe_context *ctx,
                         struct pipe_fence_handle *fence, uint64_t timeout)
{
   (void)screen; (void)ctx; (void)timeout;
   return fence == AGX_WINDOWS_SIGNALLED_FENCE;
}
#endif

static void
agx_flush(struct pipe_context *pctx,''')
    s=body(s,'agx_flush','''   struct agx_context *ctx = agx_context(pctx);
   (void)flags;
#ifdef APPLE_AGX_GPUVA_WINSYS
   agx_flush_all(ctx, fence ? "Windows fence" : "Windows runtime flush");
   if (fence) {
      struct agx_windows_fence *f =
         ctx->any_faults ? NULL : calloc(1, sizeof(*f));
      if (f) {
         pipe_reference_init(&f->reference, 1);
         f->dev = agx_device(pctx->screen);
         f->value = AgxWin32AsahiNewestFence(ctx);
      }
      agx_windows_fence_reference(pctx->screen, fence, NULL);
      *fence = (struct pipe_fence_handle *)f;
   }
#else
   if (fence) {
      agx_sync_all(ctx, "Windows fence");
      *fence = ctx->any_faults ? NULL : AGX_WINDOWS_SIGNALLED_FENCE;
      return;
   }
   agx_flush_all(ctx, "Windows runtime flush");
#endif''')
    # Clear is native state mutation/upload; it uses the same batch capsule.
    a,b=function(s,'agx_clear');decl=s.rfind('static void',0,a);signature=s[decl:a]
    wrapper=signature+'''{
   struct agx_context *ctx = agx_context(pctx);
   /* Gallium clear masks: color_clear_mask carries 4 bits per colour buffer
    * (GL passes its whole ColorMask, 0xffffffff by default) and only buffer
    * 0's nibble applies here; stencil_clear_mask applies only with
    * PIPE_CLEAR_STENCIL (GL passes the stencil write mask, D3D10 passes 0).
    * Partial masks never reach pipe->clear (st/mesa clears with quads), and
    * the Asahi body ignores both masks. EXP1148: a GL glClear(COLOR|DEPTH)
    * was refused by the former D3D10-shaped guard and faulted the context.
    * Accepted: COLOR0..7, DEPTH and STENCIL, alone or together (a clear of
    * one depth-stencil plane loads the other, as on Linux);
    * each colour buffer cleared needs its whole nibble of color_clear_mask.
    * rc76: the D3D12 owner clears several attachments of a draw pass in one
    * call (agx_clear's per-buffer loop: every COLORn is a fast clear of
    * cbufs[n] with its own clamped colour, or a u_blitter quad). */
   const unsigned supported = PIPE_CLEAR_COLOR | PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL;
   bool shape = buffers && !(buffers & ~supported);
   bool color_ok = true;
   for (unsigned rt = 0; rt < PIPE_MAX_COLOR_BUFS; ++rt)
      if ((buffers & (PIPE_CLEAR_COLOR0 << rt)) &&
          ((color_clear_mask >> (4 * rt)) & 0xf) != 0xf) color_ok = false;
   bool depth_ok = !(buffers & PIPE_CLEAR_DEPTH) || (depth >= 0.0 && depth <= 1.0);
   bool stencil_ok = !(buffers & PIPE_CLEAR_STENCIL) ||
                     stencil_clear_mask == 0 || stencil_clear_mask == 0xff;
   /* EXP1287: as in agx_draw_vbo, the render condition is evaluated before
    * the batch is taken (upstream takes the batch first; the check may
    * retire it). A clear it skips touches no state. */
   if (!ctx->any_faults && unlikely(!agx_render_condition_check(ctx)))
      return;
   /* The draw this clear precedes may have other sample positions. The batch
    * must end here: agx_clear holds it across its slow clears' draws and
    * writes the fast ones into it afterwards. */
   if (unlikely(ctx->windows_sample_used) && !ctx->any_faults)
      agx_win32_sample_positions(ctx);
   if (ctx->any_faults || !shape || !color_ok || !depth_ok || !stencil_ok ||
       !color || scissor_state) { ctx->any_faults = true; return; }
   struct agx_batch *batch = agx_get_batch(ctx);
   if (!batch || !AgxWin32AsahiBatchEnter(batch)) { ctx->any_faults = true; return; }
   agx_clear_windows_body(pctx, buffers, color_clear_mask, stencil_clear_mask, scissor_state, color, depth, stencil);
   if (!AgxWin32AsahiBatchLeave(batch)) ctx->any_faults = true;
}
'''
    clearbody=replace(s[a:b],
        '   if (unlikely(!agx_render_condition_check(ctx)))\n      return;\n\n','')
    s=s[:decl]+signature.replace('agx_clear(','agx_clear_windows_body(')+clearbody+'\n'+wrapper+s[b:]
    a,b=function(s,'agx_create_context');part=s[a:b]
    start=part.index('   enum drm_asahi_priority');end=part.index('   pctx->destroy',start)
    part=part[:start]+'   /* Existing Windows context owns queue and synchronization. */\n'+part[end:]
    part=part.replace('   int ret;','')
    # D3D-G3 (EXP1283): the context keeps Mesa's query functions; without
    # them pipe->create_query is NULL (CreateQuery crashed) and
    # active_queries stays false (no draw would count).
    for line in ('   pctx->create_fence_fd = agx_create_fence_fd;','   pctx->fence_server_sync = agx_fence_server_sync;'):
        part=part.replace(line,'')
    start=part.index('   struct agx_device *dev = agx_device(screen);');end=part.index('   /* By default all samples',start)
    part=part[:start]+'''   ctx->in_sync_fd = -1;
   /* GPU timestamps: Mesa's per-batch timestamp slots. The winsys fills them
    * from the KMD (AgxWin32AsahiBatchTimestamps), so the object handle Asahi
    * binds for the kernel is only a nonzero marker the winsys strips. */
   ctx->timestamps = agx_bo_create(agx_device(screen),
      sizeof(struct agx_timestamps) * AGX_MAX_BATCHES, 0, AGX_BO_WRITEBACK,
      "Timestamp buffer");
   ctx->timestamp_handle = ctx->timestamps ? 1u : 0u;
'''+part[end:]
    s=s[:a]+part+s[b:]
    a,b=function(s,'agx_destroy_context');part=s[a:b]
    part=replace(part,'   agx_sync_all(ctx, "destroy context");','''   agx_sync_all(ctx, "destroy context");
#ifdef APPLE_AGX_GPUVA_WINSYS
   AgxWin32AsahiScratchReceipt(ctx, 2u, NULL); /* EXP1317 receipt-only */
#endif
   for (unsigned i = 0; i < AGX_MAX_BATCHES; ++i)
      if (ctx->batches.slots[i].windows_batch) return; /* retains pending context */''')
    start=part.index('   /* Lock around the syncobj destruction');end=part.index('   pipe_resource_reference(&ctx->heap',start)
    part=part[:start]+'   if (ctx->timestamps) agx_bo_unreference(dev, ctx->timestamps);\n'+part[end:]
    part=part.replace('   agx_destroy_command_queue(dev, ctx->queue_id);','')
    s=s[:a]+part+s[b:]
    # Build-only Linux entry is excluded; expose a Windows-native constructor
    # with explicit platform parameters and the existing allocation owner.
    a,b=function(s,'agx_screen_create');decl=s.rfind('struct pipe_screen *',0,a)
    old=s[decl:b]
    signature='''struct pipe_screen *
AgxWin32AsahiScreenCreate(AGX_WIN32_ASAHI_BACKEND *backend, AGX_WIN32_SCREEN *windows,
    const AGX_WIN32_ASAHI_OWNER_OPS *owners, void *owner,
    const AGX_WIN32_ASAHI_BATCH_OPS *batches,
    const struct drm_asahi_params_global *params)
'''
    original=s[a:b]
    start=original.index('   /* parse driconf');end=original.index('   screen->destroy =',start)
    original=original[:start]+'''   if (!params || params->gpu_generation != 13 || params->num_clusters_total != 1) {
      ralloc_free(agx_screen); return NULL;
   }
   if (!AgxWin32AsahiAttach(backend, &agx_screen->dev, windows, owners, owner, 0x1100000000ULL)) {
      ralloc_free(agx_screen); return NULL;
   }
   if (!AgxWin32AsahiBatchConfigure(backend, batches, owner)) {
      if (AgxWin32AsahiDetach(backend)) ralloc_free(agx_screen);
      return NULL;
   }
   agx_screen->dev.params = *params;
   agx_screen->dev.chip = AGX_CHIP_G13G;
   /* GPU timestamps: the winsys hands Mesa nanoseconds (it converts the
    * firmware's counter ticks with the KMD's frequency), so Asahi's
    * command_timestamp_frequency_hz is 1 GHz and the conversion 1/1. */
   agx_screen->dev.params.command_timestamp_frequency_hz = 1000000000ULL;
   agx_screen->dev.user_timestamp_to_ns.num = 1u;
   agx_screen->dev.user_timestamp_to_ns.den = 1u;
   /* EXP1162: GoldSrc picked a 4x multisampled GL framebuffer as soon as
    * the screen advertised one, before the KMD encoded any.
    * D3D-G5: an owner that sets Backend.Multisample advertises 2x/4x, which
    * the KMD encodes (utile_config log2, tib_blocks). */
   if (!backend->Multisample) agx_screen->dev.debug |= AGX_DBG_NOMSAA;
   /* The Linux driver's ASAHI_MESA_DEBUG=nocompress (agx_open_device, which
    * this Windows screen does not call): no lossless compression for the
    * resources this process creates (EXP1292 MSAA diagnosis). */
   {
      const char *asahi_debug = getenv("ASAHI_MESA_DEBUG");
      if (asahi_debug && strstr(asahi_debug, "nocompress"))
         agx_screen->dev.debug |= AGX_DBG_NOCOMPRESS;
   }
   /* GL_RENDERER / adapter name: Linux builds it from the kernel's
    * parameters (agx_device.c); the compiled Windows contract is G13G. */
   snprintf(agx_screen->dev.name, sizeof(agx_screen->dev.name), "Apple M1 (G13G)");
   agx_screen->dev.libagx_programs = libagx_g13g;
   agx_screen->dev.fd = -1;
   glsl_type_singleton_init_or_ref();
   u_rwlock_init(&agx_screen->destroy_lock);
   simple_mtx_init(&agx_screen->flush_seqid_lock, mtx_plain);
   agx_screen->heap_memory_percent = 1.0f;
'''+original[end:]
    for field in ('get_screen_fd','query_dmabuf_modifiers','query_memory_info','is_dmabuf_modifier_supported','resource_from_handle','resource_get_handle','resource_get_param','get_timestamp','fence_reference','fence_finish','fence_get_fd','get_device_uuid','get_driver_uuid','get_cl_cts_version'):
        original=re.sub(r'   screen->'+field+r' = [^;]+;\n','',original)
    original=original.replace('   agx_disk_cache_init(agx_screen);','')
    original=replace(original,'   screen->destroy =','''   screen->fence_reference = agx_windows_fence_reference;
   screen->fence_finish = agx_windows_fence_finish;
   screen->destroy =''')
    original=original.replace('   agx_init_compute_caps(screen);','')
    original=replace(original,'   agx_init_screen_caps(screen);','''   agx_init_screen_caps(screen);
   struct pipe_caps *windows_caps = (struct pipe_caps *)&screen->caps;
   windows_caps->occlusion_query = true;
   /* GPU timestamps (docs/superpowers/plans/2026-10-16-gpu-timestamps.md). */
   windows_caps->query_timestamp = true;
   windows_caps->query_time_elapsed = true;
   windows_caps->query_so_overflow = false;
   windows_caps->query_memory_info = false;
   windows_caps->query_pipeline_statistics_single = false;
   windows_caps->query_buffer_object = false;
   windows_caps->compute = false;
   windows_caps->max_stream_output_buffers = 0;
   windows_caps->stream_output_pause_resume = false;
   windows_caps->stream_output_interleave_buffers = false;''')
    original=replace(original,'''      struct agx_bo *bo =
         agx_bo_create(&agx_screen->dev, 16384, 0, 0, "Rodata");

      agx_pack_txf_sampler((struct agx_sampler_packed *)agx_bo_map(bo));

      agx_pack(&agx_screen->dev.txf_sampler, USC_SAMPLER, cfg) {
         cfg.start = 0;
         cfg.count = 1;
         cfg.buffer = bo->va->addr;
      }

      agx_screen->rodata = bo;''','''      struct agx_bo *bo =
         agx_bo_create(&agx_screen->dev, 16384, 0, 0, "Rodata");
      void *map = bo ? agx_bo_map(bo) : NULL;
      if (!bo || !map) {
         if (bo) agx_bo_unreference(&agx_screen->dev, bo);
         screen->destroy(screen);
         return NULL;
      }

      agx_pack_txf_sampler((struct agx_sampler_packed *)map);

      agx_pack(&agx_screen->dev.txf_sampler, USC_SAMPLER, cfg) {
         cfg.start = 0;
         cfg.count = 1;
         cfg.buffer = bo->va->addr;
      }

      agx_screen->rodata = bo;

      /* EXP1069: Asahi reads unbound vertex buffers, null textures and XFB
       * offsets from a zero page and discards null-image writes into a
       * scratch page; Linux binds both at fixed VAs in every VM. Windows has
       * no such per-VM mapping (EXP1068: an unbound vertex buffer hung the
       * GPU), so each device owns one of each as ordinary BOs. */
      struct agx_bo *zero = agx_bo_create(&agx_screen->dev, AGX_ZERO_PAGE_SIZE,
                                          0, 0, "Zero page");
      struct agx_bo *scratch = agx_bo_create(&agx_screen->dev,
                                             AGX_ZERO_PAGE_SIZE, 0, 0,
                                             "Scratch page");
      void *zero_map = zero ? agx_bo_map(zero) : NULL;
      void *scratch_map = scratch ? agx_bo_map(scratch) : NULL;
      if (!zero_map || !scratch_map) {
         if (zero) agx_bo_unreference(&agx_screen->dev, zero);
         if (scratch) agx_bo_unreference(&agx_screen->dev, scratch);
         screen->destroy(screen);
         return NULL;
      }
      memset(zero_map, 0, AGX_ZERO_PAGE_SIZE);
      memset(scratch_map, 0, AGX_ZERO_PAGE_SIZE);
      agx_screen->dev.zero_bo = zero;
      agx_screen->dev.scratch_bo = scratch;''')
    s=s[:decl]+signature+original+s[b:]
    a,b=function(s,'agx_destroy_screen');part=s[a:b]
    part=part.replace('   drmSyncobjDestroy(screen->dev.fd, screen->flush_syncobj);','')
    part=replace(part,'   agx_bo_unreference(&screen->dev, screen->rodata);','''   struct agx_bo *rodata = screen->rodata;
   screen->rodata = NULL;
   /* The owner retains zero-ref backing if deallocation fails. Relinquish the
    * screen's reference once; Detach/Collect is the only retry owner. */
   agx_bo_unreference(&screen->dev, rodata);
   struct agx_bo *zero_page = screen->dev.zero_bo;
   struct agx_bo *scratch_page = screen->dev.scratch_bo;
   screen->dev.zero_bo = NULL;
   screen->dev.scratch_bo = NULL;
   if (zero_page) agx_bo_unreference(&screen->dev, zero_page);
   if (scratch_page) agx_bo_unreference(&screen->dev, scratch_page);''')
    part=replace(part,'   u_transfer_helper_destroy(pscreen->transfer_helper);','')
    part=replace(part,'   agx_close_device(&screen->dev);','''   AGX_WIN32_ASAHI_BACKEND *backend = screen->dev.windows_private;
   if (!AgxWin32AsahiDetach(backend)) return;
   u_transfer_helper_destroy(pscreen->transfer_helper);
   pscreen->transfer_helper = NULL;
   glsl_type_singleton_decref();''')
    s=s[:a]+part+s[b:]
    s=replace(s,'   ctx->blitter = util_blitter_create(pctx);','''   ctx->blitter = util_blitter_create(pctx);
   if (ctx->blitter) ctx->blitter->use_single_triangle = true;''')
    save(pp,s)

    blit_path='src/gallium/drivers/asahi/agx_blit.c'
    blit=(out/blit_path).read_text()
    blit=replace(blit,'''   if (asahi_compute_blit_supported(info)) {''','''   /* EXP1925: legalization may have failed to allocate its replacement. */
   if (ctx->any_faults)
      return;

   if (asahi_compute_blit_supported(info)) {''')
    blit=replace(blit,'   if (asahi_compute_blit_supported(info)) {','''   if (!agx_device(pipe->screen)->windows_private &&
       asahi_compute_blit_supported(info)) {''')
    save(blit_path,blit)
    # Every compute-acquisition consumer must honor the fallible getter.
    # Apply after the lifecycle projections so these cover the shipped bodies.
    for path, expected, failure in (
            ('agx_blit.c', 1, 'return;'),
            ('agx_pipe.c', 2, 'return;'),
            ('agx_query.c', 1, 'return false;'),
            ('agx_state.c', 1, 'return;')):
        path = 'src/gallium/drivers/asahi/' + path
        text = (out/path).read_text()
        text, count = re.subn(
            r'(?m)^( +)(struct agx_batch \*batch = agx_get_compute_batch\([^;]+;)',
            lambda m: m[0] + '\n' + m[1] + 'if (!batch)\n' + m[1] + '   ' + failure,
            text)
        if count != expected:
            raise RuntimeError('Compute batch consumer count changed: ' + path)
        if path.endswith('agx_query.c'):
            # A failed GPU query is not permission to map/read after device loss.
            text=replace(text,'''      /* Else, fallback to CPU */''','''      if (ctx->any_faults)
         return;
      /* Else, fallback to CPU */''')
        save(path,text)
    project_query_timeline(out, save)
    project_d3d_robustness(out,save)
    project_crawl_bindful(out,save)
    project_soft_faults(out,save)
    project_compile_outside(out,save)
    project_pass_store(out,save)
    project_wait_timing(out,save)
    project_pass_end(out,save)
    project_pass_join(out,save)


def project_query_timeline(out, save):
    """RC40: immutable query generations and GPU timestamp resolves."""
    hp = 'src/gallium/drivers/asahi/agx_state.h'
    h = (out/hp).read_text()
    h = replace(h, 'struct agx_query {', '''struct agx_query {
#ifdef APPLE_AGX_GPUVA_WINSYS
   struct agx_query *windows_next;
   uint64_t windows_timestamp_seed;
   unsigned windows_timestamp_count;
   struct agx_bo *windows_timestamp_bos[AGX_MAX_BATCHES];
#endif''')
    h = replace(h, 'struct agx_context {', '''struct agx_context {
#ifdef APPLE_AGX_GPUVA_WINSYS
   struct agx_query *windows_retired_queries;
#endif''')
    # pipe_context must remain the first member (agx_context casts it).
    h = h.replace('''struct agx_context {
#ifdef APPLE_AGX_GPUVA_WINSYS
   struct agx_query *windows_retired_queries;
#endif
   struct pipe_context base;''', '''struct agx_context {
   struct pipe_context base;
#ifdef APPLE_AGX_GPUVA_WINSYS
   struct agx_query *windows_retired_queries;
#endif''')
    save(hp, h)
    qp = 'src/gallium/drivers/asahi/agx_query.c'
    query = (out/qp).read_text()
    query = replace(query, '#include "agx_state.h"', '''#include "agx_state.h"
#include "agx_win32_asahi_batch.h"
#ifdef APPLE_AGX_GPUVA_WINSYS
#include "agx_win32_query_timestamp.h"
static void agx_win32_query_release_snapshot(struct agx_context *, struct agx_query *);
static void agx_add_query_to_batch(struct agx_batch *, struct agx_query *);
#endif''')
    a, b = function(query, 'agx_destroy_query')
    part = query[a:b]
    part = replace(part, "   /* We don't reference count", '''#ifdef APPLE_AGX_GPUVA_WINSYS
   if (is_query_busy(ctx, query)) {
      query->windows_next = ctx->windows_retired_queries;
      ctx->windows_retired_queries = query;
      return;
   }
   agx_win32_query_release_snapshot(ctx, query);
#endif
   /* We don't reference count''')
    part = replace(part, '      sync_query_writers(ctx, query, "Occlusion query destroy");', '''#ifndef APPLE_AGX_GPUVA_WINSYS
      sync_query_writers(ctx, query, "Occlusion query destroy");
#endif''')
    query = query[:a] + part + query[b:]
    query = replace(query, 'static bool\nagx_begin_query', '''#ifdef APPLE_AGX_GPUVA_WINSYS
#include "agx_win32_query_lifecycle.h"
#endif

static bool
agx_begin_query''')
    a, b = function(query, 'agx_begin_query')
    part = query[a:b]
    part = replace(part, '   ctx->dirty |= AGX_DIRTY_QUERY;', '''#ifdef APPLE_AGX_GPUVA_WINSYS
   if (!agx_win32_query_reset(ctx, query))
      return false;
#endif
   ctx->dirty |= AGX_DIRTY_QUERY;''')
    part = replace(part, '   sync_query_writers(ctx, query, "Query overwritten");', '''#ifndef APPLE_AGX_GPUVA_WINSYS
   sync_query_writers(ctx, query, "Query overwritten");
#endif''')
    query = query[:a] + part + query[b:]
    a, b = function(query, 'agx_end_query')
    part = query[a:b]
    part = replace(part, '   case PIPE_QUERY_TIMESTAMP: {', '''   case PIPE_QUERY_TIMESTAMP: {
#ifdef APPLE_AGX_GPUVA_WINSYS
      /* Timestamp has End only: version before attaching this End's writers. */
      if (!agx_win32_query_reset(ctx, query))
         return false;
#endif''')
    part = replace(part, '      *value = agx_get_gpu_timestamp(dev);', '''      *value = agx_get_gpu_timestamp(dev);
#ifdef APPLE_AGX_GPUVA_WINSYS
      query->windows_timestamp_seed = *value;
      if (ctx->any_faults)
         return false;
#endif''')
    query = query[:a] + part + query[b:]
    query = replace(query, '''   if (query->type == PIPE_QUERY_TIMESTAMP ||
       query->type == PIPE_QUERY_TIME_ELAPSED)
      return false;''', '''   if (query->type == PIPE_QUERY_TIME_ELAPSED)
      return false;
#ifndef APPLE_AGX_GPUVA_WINSYS
   if (query->type == PIPE_QUERY_TIMESTAMP)
      return false;
#else
   /* D3D12 resolves U64. Preserve native GL conversion semantics for the
    * other query-buffer result types through their existing fallback. */
   if (query->type == PIPE_QUERY_TIMESTAMP && result_type != PIPE_QUERY_TYPE_U64)
      return false;
#endif''')
    query = replace(query, '''   /* The query source is read by the copy kernel, including the shared''', '''#ifdef APPLE_AGX_GPUVA_WINSYS
   if (query->type == PIPE_QUERY_TIMESTAMP) {
      STATIC_ASSERT(AGX_MAX_BATCHES == AGX_WIN32_QUERY_TIMESTAMP_MAX_SOURCES);
      if (query->windows_timestamp_count > AGX_MAX_BATCHES) {
         AgxWin32AsahiMarkContextFault(ctx, 40u);
         return false;
      }
      uint64_t addresses[AGX_MAX_BATCHES];
      for (unsigned i = 0; i < query->windows_timestamp_count; ++i) {
         struct agx_bo *bo = query->windows_timestamp_bos[i];
         agx_batch_add_bo(batch, bo);
         addresses[i] = bo->va->addr;
      }
      uint64_t sources = 0;
      if (query->windows_timestamp_count) {
         sources = agx_pool_upload_aligned(&batch->pool, addresses,
             query->windows_timestamp_count * sizeof(uint64_t), 8);
         if (!sources) {
            AgxWin32AsahiMarkContextFault(ctx, 41u);
            return false;
         }
      }
      agx_batch_writes_range(batch, rsrc, offset, 8);
      libagx_win32_query_timestamp(batch, agx_1d(1), AGX_BARRIER_ALL,
          sources, query->windows_timestamp_count, query->windows_timestamp_seed,
          agx_map_gpu(rsrc) + offset);
      return true;
   }
#endif
   /* The query source is read by the copy kernel, including the shared''')
    query = replace(query, '''   agx_batch_add_bo(batch, is_occlusion(query) ? ctx->oq->bo : query->bo);''', '''#ifdef APPLE_AGX_GPUVA_WINSYS
   /* Resolve readers must prevent CPU reset/free just like query writers. */
   agx_add_query_to_batch(batch, query);
#else
   agx_batch_add_bo(batch, is_occlusion(query) ? ctx->oq->bo : query->bo);
#endif''')
    a, b = function(query, 'agx_batch_add_timestamp_query')
    part = query[a:b]
    part = replace(part, '   if (q) {', '''   if (q) {
#ifdef APPLE_AGX_GPUVA_WINSYS
      if (q->type == PIPE_QUERY_TIMESTAMP && batch->initialized) {
         struct agx_bo *bo = AgxWin32AsahiBatchTimestampBo(batch);
         if (!bo || q->windows_timestamp_count >= AGX_MAX_BATCHES) {
            AgxWin32AsahiMarkContextFault(batch->ctx, 42u);
            return;
         }
         agx_bo_reference(bo);
         q->windows_timestamp_bos[q->windows_timestamp_count++] = bo;
      }
#endif''')
    query = query[:a] + part + query[b:]
    a, b = function(query, 'agx_finish_batch_queries')
    part = query[a:b]
    part = part[:-1] + '''#ifdef APPLE_AGX_GPUVA_WINSYS
   /* All saved CPU timestamp pointers have now been consumed. */
   AgxWin32AsahiQueryCleanup(batch->ctx);
#endif
}'''
    query = query[:a] + part + query[b:]
    # GPU-COLD-3 §9 (T): a ResolveQueryData range of timestamp queries with ONE launch
    # (agx_win32_query_timestamp.cl libagx_win32_query_timestamp_range); same sources, seeds,
    # flushes, BO references and destination writes as n single resolves above.
    query += '''
#ifdef APPLE_AGX_GPUVA_WINSYS
/* n (2..AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX) timestamp queries into n consecutive U64 at offset of prsrc.
 * 1 = recorded, 0 = not taken (any query not a GPU timestamp or over its source cap, or no compute batch):
 * the caller then resolves each query as before. A pool failure marks the context fault like the
 * single path. */
int
AgxWin32AsahiQueryResolveTimestampRange(struct pipe_context *pipe, struct pipe_query **queries,
                                        unsigned n, struct pipe_resource *prsrc, unsigned offset)
{
   struct agx_context *ctx = agx_context(pipe);
   if (n < 2 || n > AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX || !prsrc)
      return 0;
   for (unsigned i = 0; i < n; ++i) {
      struct agx_query *q = (struct agx_query *)queries[i];
      if (!q || q->type != PIPE_QUERY_TIMESTAMP || q->windows_timestamp_count > AGX_MAX_BATCHES)
         return 0;
   }
   for (unsigned i = 0; i < n; ++i)
      flush_query_writers(ctx, (struct agx_query *)queries[i], "timestamp range");
   struct agx_batch *batch = agx_get_compute_batch(ctx);
   if (!batch)
      return 0;
   agx_batch_init_state(batch);
   agx_dirty_all(ctx);
   struct agx_resource *rsrc = agx_resource(prsrc);
   struct agx_win32_query_timestamp_range_desc desc[AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX];
   for (unsigned i = 0; i < n; ++i) {
      struct agx_query *q = (struct agx_query *)queries[i];
      uint64_t addresses[AGX_MAX_BATCHES];
      for (unsigned s = 0; s < q->windows_timestamp_count; ++s) {
         struct agx_bo *bo = q->windows_timestamp_bos[s];
         agx_batch_add_bo(batch, bo);
         addresses[s] = bo->va->addr;
      }
      uint64_t sources = 0;
      if (q->windows_timestamp_count) {
         sources = agx_pool_upload_aligned(&batch->pool, addresses,
             q->windows_timestamp_count * sizeof(uint64_t), 8);
         if (!sources) {
            AgxWin32AsahiMarkContextFault(ctx, 41u);
            return 0;
         }
      }
      desc[i].addresses_gpu = sources;
      desc[i].seed = q->windows_timestamp_seed;
      desc[i].destination_gpu = agx_map_gpu(rsrc) + offset + 8ull * i;
      desc[i].count = q->windows_timestamp_count;
      desc[i].pad = 0;
   }
   const uint64_t descriptors = agx_pool_upload_aligned(&batch->pool, desc, n * sizeof(desc[0]), 8);
   if (!descriptors) {
      AgxWin32AsahiMarkContextFault(ctx, 43u);
      return 0;
   }
   agx_batch_writes_range(batch, rsrc, offset, 8u * n);
   libagx_win32_query_timestamp_range(batch, agx_1d(n), AGX_BARRIER_ALL, descriptors, n);
   return 1;
}

/* GPU-COLD-3 §9 (T), pipeline statistics: n (2..AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX) single-value statistics
 * queries (PIPE_QUERY_PIPELINE_STATISTICS_SINGLE, the owner's 11 per D3D12 statistics query) copied as U64 into n
 * consecutive U64 at offset with ONE launch. The range kernel with one source and seed 0 writes max(0, *source) =
 * *source: exactly libagx_copy_query_gl's U64 copy (bool_size 0) of query->ptr.gpu. Same writer flush and query
 * reference as the single path (agx_get_query_result_resource_gpu). 1 = recorded, 0 = not taken. */
int
AgxWin32AsahiQueryResolveCopyRange(struct pipe_context *pipe, struct pipe_query **queries,
                                   unsigned n, struct pipe_resource *prsrc, unsigned offset)
{
   struct agx_context *ctx = agx_context(pipe);
   if (n < 2 || n > AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX || !prsrc)
      return 0;
   for (unsigned i = 0; i < n; ++i) {
      struct agx_query *q = (struct agx_query *)queries[i];
      if (!q || q->type != PIPE_QUERY_PIPELINE_STATISTICS_SINGLE)
         return 0;
   }
   for (unsigned i = 0; i < n; ++i)
      flush_query_writers(ctx, (struct agx_query *)queries[i], "statistics range");
   struct agx_batch *batch = agx_get_compute_batch(ctx);
   if (!batch)
      return 0;
   agx_batch_init_state(batch);
   agx_dirty_all(ctx);
   struct agx_resource *rsrc = agx_resource(prsrc);
   uint64_t sources[AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX];
   for (unsigned i = 0; i < n; ++i) {
      struct agx_query *q = (struct agx_query *)queries[i];
      /* Resolve readers must prevent CPU reset/free just like query writers. */
      agx_add_query_to_batch(batch, q);
      sources[i] = q->ptr.gpu;
   }
   const uint64_t source_array = agx_pool_upload_aligned(&batch->pool, sources, n * sizeof(sources[0]), 8);
   if (!source_array) {
      AgxWin32AsahiMarkContextFault(ctx, 43u);
      return 0;
   }
   struct agx_win32_query_timestamp_range_desc desc[AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX];
   for (unsigned i = 0; i < n; ++i) {
      desc[i].addresses_gpu = source_array + 8ull * i;
      desc[i].seed = 0;
      desc[i].destination_gpu = agx_map_gpu(rsrc) + offset + 8ull * i;
      desc[i].count = 1;
      desc[i].pad = 0;
   }
   const uint64_t descriptors = agx_pool_upload_aligned(&batch->pool, desc, n * sizeof(desc[0]), 8);
   if (!descriptors) {
      AgxWin32AsahiMarkContextFault(ctx, 43u);
      return 0;
   }
   agx_batch_writes_range(batch, rsrc, offset, 8u * n);
   libagx_win32_query_timestamp_range(batch, agx_1d(n), AGX_BARRIER_ALL, descriptors, n);
   return 1;
}
#endif
'''
    save(qp, query)


def project_soft_faults(out,save):
    """RC82: GPU soft faults (winsys/agx_win32_soft_fault.h).

    The winsys reports DRM_ASAHI_FEATURE_SOFT_FAULTS in params.features only
    when the KMD reports soft faults active (AGX_WIN32_DEVICE_FEATURE_SOFT_FAULTS:
    device value Wom1SoftFaults = 1 and RegionC fault_control 0xb). Asahi's
    agx_has_soft_fault would then also make the compiler speculate texture
    instructions (agx_compile.c set_speculate), which the texture unit still
    faults on, and the vertex prolog read out-of-bounds attributes at address
    0 (agx_nir_lower_vbo.c), which Windows does not keep unmapped. On Windows
    it stays false; agx_win32_soft_faults(dev) reads the feature and
    agx_compile_nir lets the shader's memory loads speculate before
    agx_compile_shader_nir (where Asahi's set_speculate would run).
    """
    dp='src/asahi/lib/agx_device.h';device=(out/dp).read_text()
    device=replace(device,'''static inline bool
agx_has_soft_fault(struct agx_device *dev)
{
   return (dev->params.features & DRM_ASAHI_FEATURE_SOFT_FAULTS) &&
          !(dev->debug & AGX_DBG_NOSOFT);
}''','''/* RC82 (agx_win32_soft_fault.h): the feature as the KMD reported it. */
static inline bool
agx_win32_soft_faults(struct agx_device *dev)
{
   return (dev->params.features & DRM_ASAHI_FEATURE_SOFT_FAULTS) &&
          !(dev->debug & AGX_DBG_NOSOFT);
}

static inline bool
agx_has_soft_fault(struct agx_device *dev)
{
   /* RC82: no texture speculation, no address-0 vertex fetch on Windows. */
   (void)dev;
   return false;
}''')
    save(dp,device)
    sp='src/gallium/drivers/asahi/agx_state.c';state=(out/sp).read_text()
    state=replace(state,'#include "agx_win32_d3d_texture_crawl.h"\n',
        '#include "agx_win32_d3d_texture_crawl.h"\n#include "agx_win32_soft_fault.h"\n')
    a,b=function(state,'agx_compile_nir')
    state=state[:a]+replace(state[a:b],'''   agx_compile_shader_nir(nir, &key, &compiled->b);
''','''   if (agx_win32_soft_faults(dev))
      NIR_PASS(_, nir, agx_win32_speculate_soft_fault_loads);

   agx_compile_shader_nir(nir, &key, &compiled->b);
''')+state[b:]
    save(sp,state)


def project_compile_outside(out,save):
    """ASYNC_PSO: name the parts of a shader's creation that touch only that
    shader (the NIR passes of agx_shader_initialize and the compiler). An owner
    whose compile may run beside other work leaves its lock there
    (winsys/agx_d3d12_windows.cpp owner_compile_outside); buffers, variant
    tables, statistics and debug notes stay outside the brackets."""
    sp='src/gallium/drivers/asahi/agx_state.c';state=(out/sp).read_text()
    a,b=function(state,'agx_compile_nir')
    head=state.rindex('\n\n',0,a)+1
    body=replace(state[a:b],'''   if (agx_win32_soft_faults(dev))
''','''   agx_win32_compile_outside(1);
   if (agx_win32_soft_faults(dev))
''')
    body=replace(body,'''   agx_compile_shader_nir(nir, &key, &compiled->b);
''','''   agx_compile_shader_nir(nir, &key, &compiled->b);
   agx_win32_compile_outside(0);
''')
    state=state[:head]+'''
void (*AgxWin32CompileOutsideHook)(int leave);
static void
agx_win32_compile_outside(int leave)
{
   void (*hook)(int) = AgxWin32CompileOutsideHook;
   if (hook)
      hook(leave);
}
'''+state[head:a]+body+state[b:]
    call='''   agx_shader_initialize(dev, so, nir, ctx->support_lod_bias, ctx->robust,
                         ctx->windows_d3d_robust);
'''
    if state.count(call)!=2:
        raise RuntimeError('Native shader initialization callers changed')
    state=state.replace(call,'   agx_win32_compile_outside(1);\n'+call+'   agx_win32_compile_outside(0);\n')
    save(sp,state)


def project_pass_store(out,save):
    """EXP3286: the NIR passes of agx_shader_initialize run once per different
    shader, not once per pipeline (winsys/agx_win32_variant_cache.h
    agx_win32_pass_store_*). A creation whose input was seen before takes the
    record of that run (the hash the variant store is asked with, and the facts
    the passes left in the shader); the passes run from the kept input NIR only
    when agx_compile_variant needs their result.

    The key is BLAKE3 over all that the passes read: the serialized input NIR,
    the context's three robustness/bias flags, the device's debug flags, its
    crawl-bindful and soft-fault answers. agx_nir_options is one constant and
    the environment switches are constant in the process, as for the variant
    store. Geometry shaders are left out: their variants are not stored either.
    APPLE_AGX_D3D12_PASS_CACHE=0 runs the passes at every creation;
    APPLE_AGX_D3D12_PASS_CACHE_CHECK=1 runs them at every hit too and compares
    all of the record. Every library with this agx_state.c has the store, the
    switches and the receipt: the D3D10/11/12 UMDs and the OpenGL ICDs."""
    hp='src/gallium/drivers/asahi/agx_state.h'
    save(hp,replace((out/hp).read_text(),"""   uint8_t nir_blake3[BLAKE3_KEY_LEN];

""","""   uint8_t nir_blake3[BLAKE3_KEY_LEN];
   /* AGX_WIN32_PASS_*: how the passes run on early_serialized_nir */
   uint8_t windows_passes;

"""))
    sp='src/gallium/drivers/asahi/agx_state.c';state=(out/sp).read_text()
    state=replace(state,'#include "agx_win32_soft_fault.h"\n',
        '#include "agx_win32_disk_cache.h"\n#include "agx_win32_soft_fault.h"\n#include "agx_win32_variant_cache.h"\n'
        '#include "c11/threads.h"\n#include "util/mesa-blake3.h"\n')
    a,b=function(state,'agx_shader_initialize')
    whole=state[a:b]
    split='   /* We need to lower robustness before bindings, since robustness lowering\n'
    if whole.count(split)!=1: raise RuntimeError('Native lifecycle anchor mismatch: shader passes')
    at=whole.index(split)
    head=state.rindex('\n\n',0,a)+2
    passes=whole[at:]
    state=state[:head]+"""#define AGX_WIN32_PASS_LOD_BIAS 1u
#define AGX_WIN32_PASS_ROBUST   2u
#define AGX_WIN32_PASS_D3D      4u

/* The passes of agx_shader_initialize: they write only so and nir. */
static void
agx_win32_shader_passes(struct agx_device *dev, struct agx_uncompiled_shader *so,
                        nir_shader *nir, bool support_lod_bias, bool robust,
                        bool d3d_robust)
{
"""+passes+"""

/* What agx_win32_shader_passes leaves in so, without the NIR. */
struct agx_win32_pass_record {
   uint8_t nir_blake3[BLAKE3_KEY_LEN];
   uint8_t info[sizeof(((struct agx_uncompiled_shader *)0)->info)];
   uint32_t xfb_strides[4];
   uint32_t type;
   uint32_t crawl_bindful; /* receipt: samples step A moved */
   uint8_t has_xfb_info, uses_bindless_samplers;
   uint8_t zero[2];
};
/* Records are compared as bytes: no byte may be padding, whose value the
 * compiler is free to change. A new field of info belongs into this sum. */
static_assert(sizeof(((struct agx_uncompiled_shader *)0)->info) ==
                 2 * sizeof(uint64_t) + 4 * sizeof(uint8_t) + 3 * sizeof(uint32_t),
              "info has no padding");
static_assert(sizeof(struct agx_win32_pass_record) ==
                 BLAKE3_KEY_LEN + sizeof(((struct agx_uncompiled_shader *)0)->info) +
                    6 * sizeof(uint32_t) + 4 * sizeof(uint8_t),
              "a pass record has no padding");
static_assert(sizeof(struct agx_win32_pass_record) <= AGX_WIN32_PASS_RECORD_BYTES,
              "a pass record fits the store");
static_assert(sizeof(((struct agx_win32_pass_record *)0)->xfb_strides) ==
                 sizeof(((struct agx_uncompiled_shader *)0)->xfb_strides),
              "all strides are kept");

/* Read once, by several creating threads at a time. */
static bool agx_win32_pass_store_on, agx_win32_pass_store_checks;
static void
agx_win32_pass_store_read(void)
{
   const char *value = getenv("APPLE_AGX_D3D12_PASS_CACHE");
   agx_win32_pass_store_on = !(value && value[0] == '0' && !value[1]);
   value = getenv("APPLE_AGX_D3D12_PASS_CACHE_CHECK");
   agx_win32_pass_store_checks = value && value[0] == '1' && !value[1];
}

static once_flag agx_win32_pass_store_once = ONCE_FLAG_INIT;
static bool
agx_win32_pass_store_enabled(void)
{
   call_once(&agx_win32_pass_store_once, agx_win32_pass_store_read);
   return agx_win32_pass_store_on;
}

static bool
agx_win32_pass_store_check(void)
{
   call_once(&agx_win32_pass_store_once, agx_win32_pass_store_read);
   return agx_win32_pass_store_checks;
}

static void
agx_win32_pass_record_fill(struct agx_win32_pass_record *record,
                           const struct agx_uncompiled_shader *so, unsigned crawl_bindful)
{
   memset(record, 0, sizeof(*record));
   memcpy(record->nir_blake3, so->nir_blake3, sizeof(record->nir_blake3));
   memcpy(record->info, &so->info, sizeof(record->info));
   memcpy(record->xfb_strides, so->xfb_strides, sizeof(record->xfb_strides));
   record->type = (uint32_t)so->type;
   record->crawl_bindful = crawl_bindful;
   record->has_xfb_info = so->has_xfb_info;
   record->uses_bindless_samplers = so->uses_bindless_samplers;
}

static void
agx_win32_pass_record_apply(struct agx_uncompiled_shader *so,
                            const struct agx_win32_pass_record *record)
{
   memcpy(so->nir_blake3, record->nir_blake3, sizeof(so->nir_blake3));
   memcpy(&so->info, record->info, sizeof(so->info));
   memcpy(so->xfb_strides, record->xfb_strides, sizeof(so->xfb_strides));
   so->type = (mesa_shader_stage)record->type;
   so->has_xfb_info = record->has_xfb_info;
   so->uses_bindless_samplers = record->uses_bindless_samplers;
}

/* A record of an earlier run, whose checksum does not say who wrote it
 * (agx_win32_disk_cache.h): what is later a size, a count or an index is within
 * the state it indexes. */
static bool
agx_win32_pass_record_valid(const struct agx_win32_pass_record *record, mesa_shader_stage stage)
{
   struct agx_uncompiled_shader so;
   memcpy(&so.info, record->info, sizeof(so.info));
   if (record->type != (uint32_t)stage || record->has_xfb_info > 1 ||
       record->uses_bindless_samplers > 1 || record->zero[0] || record->zero[1])
      return false;
   for (unsigned i = 0; i < ARRAY_SIZE(record->xfb_strides); ++i)
      if (record->xfb_strides[i] > (record->has_xfb_info ? 2048u : 0u))
         return false;
   return so.info.cull_distance_size <= 8 &&
          *(const uint8_t *)&so.info.has_edgeflags <= 1 &&
          *(const uint8_t *)&so.info.uses_fbfetch <= 1 &&
          *(const uint8_t *)&so.info.windows_uses_draw_id <= 1 &&
          so.info.nr_bindful_textures <= PIPE_MAX_SHADER_SAMPLER_VIEWS &&
          so.info.nr_bindful_images <= PIPE_MAX_SHADER_IMAGES;
}

static bool
agx_win32_pass_key(struct agx_device *dev, const struct agx_uncompiled_shader *so,
                   mesa_shader_stage stage, uint8_t key[BLAKE3_KEY_LEN])
{
   if (stage == MESA_SHADER_GEOMETRY || so->early_serialized_nir.out_of_memory ||
       !agx_win32_pass_store_enabled())
      return false;
   const AGX_WIN32_ASAHI_BACKEND *windows = dev->windows_private;
   const uint64_t state[] = {
      so->windows_passes,
      dev->debug,
      windows && windows->D3dCrawlBindful ? 1u : 0u,
      agx_win32_soft_faults(dev) ? 1u : 0u,
      so->early_serialized_nir.size,
   };
   struct mesa_blake3 hash;
   _mesa_blake3_init(&hash);
   _mesa_blake3_update(&hash, state, sizeof(state));
   _mesa_blake3_update(&hash, so->early_serialized_nir.data, so->early_serialized_nir.size);
   _mesa_blake3_final(&hash, key);
   return true;
}

/* The passes once more, from the kept input NIR, into a copy of so whose
 * results start empty: some passes only ever set a field, and a value from the
 * record would hide the difference. */
static void
agx_win32_shader_passes_again(struct agx_device *dev, const struct agx_uncompiled_shader *so,
                              struct agx_uncompiled_shader *fresh,
                              struct agx_win32_pass_record *record)
{
   const unsigned moved = agx_win32_crawl_bindful_count; /* counted at the hit */
   struct blob_reader reader;
   *fresh = *so;
   memset(&fresh->serialized_nir, 0, sizeof(fresh->serialized_nir));
   memset(record, 0, sizeof(*record));
   agx_win32_pass_record_apply(fresh, record);
   blob_reader_init(&reader, so->early_serialized_nir.data, so->early_serialized_nir.size);
   nir_shader *nir = nir_deserialize(NULL, &agx_nir_options, &reader);
   agx_win32_shader_passes(dev, fresh, nir, so->windows_passes & AGX_WIN32_PASS_LOD_BIAS,
                           so->windows_passes & AGX_WIN32_PASS_ROBUST,
                           so->windows_passes & AGX_WIN32_PASS_D3D);
   ralloc_free(nir);
   agx_win32_pass_record_fill(record, fresh, agx_win32_crawl_bindful_count - moved);
   agx_win32_crawl_bindful_count = moved;
}

/* Runs the passes a stored record stood for: a variant must be compiled. They
 * work on a copy: another user of so may run while the owner's lock is left. */
static void
agx_win32_shader_passes_late(struct agx_device *dev, struct agx_uncompiled_shader *so)
{
   struct agx_uncompiled_shader fresh;
   struct agx_win32_pass_record kept, now;
   agx_win32_compile_outside(1);
   agx_win32_shader_passes_again(dev, so, &fresh, &now);
   agx_win32_compile_outside(0);
   if (so->serialized_nir.data) { /* the other user was first */
      blob_finish(&fresh.serialized_nir);
      return;
   }
   agx_win32_pass_record_fill(&kept, so, now.crawl_bindful);
   const bool differ = memcmp(&now, &kept, sizeof(now)) != 0;
   agx_win32_pass_store_late(differ);
   so->serialized_nir = fresh.serialized_nir;
   if (differ)
      agx_win32_pass_record_apply(so, &now);
}

"""+state[head:a]+whole[:at]+"""   so->windows_passes = (support_lod_bias ? AGX_WIN32_PASS_LOD_BIAS : 0) |
                        (robust ? AGX_WIN32_PASS_ROBUST : 0) |
                        (d3d_robust ? AGX_WIN32_PASS_D3D : 0);
   uint8_t key[BLAKE3_KEY_LEN];
   struct agx_win32_pass_record record;
   const bool keep = agx_win32_pass_key(dev, so, nir->info.stage, key);
   bool found = keep && agx_win32_pass_store_get(key, &record, sizeof(record));
   if (keep && !found) { /* an earlier run of the program made it */
      size_t size = 0;
      void *kept = agx_win32_disk_get(AGX_WIN32_DISK_PASSES, key, sizeof(key), &size);
      if (kept && size == sizeof(record)) {
         memcpy(&record, kept, sizeof(record));
         found = agx_win32_pass_record_valid(&record, nir->info.stage);
      }
      if (found)
         agx_win32_pass_store_put(key, &record, sizeof(record));
      else if (kept)
         agx_win32_disk_reject(AGX_WIN32_DISK_PASSES);
      free(kept);
   }
   if (found) {
      bool differ = false;
      if (agx_win32_pass_store_check()) {
         struct agx_uncompiled_shader fresh;
         struct agx_win32_pass_record now;
         agx_win32_shader_passes_again(dev, so, &fresh, &now);
         blob_finish(&fresh.serialized_nir);
         differ = memcmp(&now, &record, sizeof(now)) != 0;
         agx_win32_pass_store_late(differ);
      }
      if (!differ) {
         agx_win32_pass_record_apply(so, &record);
         agx_win32_crawl_bindful_count += record.crawl_bindful;
         return;
      }
   }

   const unsigned moved = agx_win32_crawl_bindful_count;
   agx_win32_shader_passes(dev, so, nir, support_lod_bias, robust, d3d_robust);
   if (!keep || so->serialized_nir.out_of_memory)
      return;
   agx_win32_pass_record_fill(&record, so, agx_win32_crawl_bindful_count - moved);
   agx_win32_pass_store_put(key, &record, sizeof(record));
   agx_win32_disk_put(AGX_WIN32_DISK_PASSES, key, sizeof(key), &record, sizeof(record));
}"""+state[b:]
    a,b=function(state,'agx_compile_variant')
    head=state.rindex('\n\n',0,a)+2
    state=state[:head]+"""static void agx_win32_shader_passes_late(struct agx_device *dev,
                                         struct agx_uncompiled_shader *so);

"""+state[head:a]+replace(state[a:b],"""   struct blob_reader reader;
   blob_reader_init(&reader, so->serialized_nir.data, so->serialized_nir.size);
""","""   if (!so->serialized_nir.data)
      agx_win32_shader_passes_late(dev, so);

   struct blob_reader reader;
   blob_reader_init(&reader, so->serialized_nir.data, so->serialized_nir.size);
""")+state[b:]
    save(sp,state)


def project_crawl_bindful(out,save):
    """T5b step A (winsys/agx_win32_d3d_texture_crawl.h
    agx_win32_d3d_crawl_bindful): after agx_nir_lower_texture has built the
    descriptor crawls, a sample whose binding-pass handle names table entry
    c < 16 takes texture state register c again.  Only a backend with
    D3dCrawlBindful (the D3D12 owner under APPLE_AGX_D3D12_CRAWL_BINDFUL=1)
    runs it; agx_win32_crawl_bindful_take() returns, and clears, the samples
    moved on this thread since the last call (the owner's compile receipt).
    """
    sp='src/gallium/drivers/asahi/agx_state.c';state=(out/sp).read_text()
    a,b=function(state,'agx_shader_initialize')
    state=state[:a]+replace(state[a:b],'''   NIR_PASS(_, nir, agx_nir_lower_texture);
''','''   NIR_PASS(_, nir, agx_nir_lower_texture);
   /* T5b step A (agx_win32_d3d_texture_crawl.h) */
   {
      const AGX_WIN32_ASAHI_BACKEND *windows_bindful = dev->windows_private;
      if (windows_bindful && windows_bindful->D3dCrawlBindful)
         NIR_PASS(_, nir, agx_win32_d3d_crawl_bindful, so->info.nr_bindful_textures,
                  &agx_win32_crawl_bindful_count);
   }
''')+state[b:]
    sig='\nagx_shader_initialize(struct agx_device *dev'
    if state.count(sig)!=1: raise RuntimeError('Native lifecycle anchor mismatch: agx_shader_initialize')
    head=state.rindex('\n\n',0,state.index(sig))+1
    state=state[:head]+'''
#ifdef _MSC_VER
#define AGX_WIN32_BINDFUL_TLS __declspec(thread)
#else
#define AGX_WIN32_BINDFUL_TLS _Thread_local
#endif
/* T5b step A: samples agx_win32_d3d_crawl_bindful moved on this thread */
static AGX_WIN32_BINDFUL_TLS unsigned agx_win32_crawl_bindful_count;

unsigned agx_win32_crawl_bindful_take(void);
unsigned
agx_win32_crawl_bindful_take(void)
{
   const unsigned count = agx_win32_crawl_bindful_count;
   agx_win32_crawl_bindful_count = 0;
   return count;
}
'''+state[head:]
    save(sp,state)


def project_d3d_robustness(out,save):
    """D3D-H6: D3D10/11 out-of-bounds buffer semantics for the D3D UMD.

    The D3D device's context was created with flags 0 (no robustness at
    all), and Asahi's only robustness is GL's: an out-of-bounds UBO/SSBO
    load reads offset 0, a store whose last component is out of bounds is
    dropped whole, vertex fetch clamps to element 0 and an unbound constant
    buffer slot keeps its previous base. A backend whose D3dRobustness is
    set (the D3D UMD, agx_d3d10_windows.cpp) makes its contexts robust with
    the D3D lowering (winsys/agx_win32_d3d_robustness.h), AGX_ROBUSTNESS_D3D
    vertex fetch and unbound constant buffers on the zero page. The OpenGL
    ICD keeps the robustness its contexts ask for.
    """
    hp='src/gallium/drivers/asahi/agx_state.h';h=(out/hp).read_text()
    h=replace(h,'''   bool support_lod_bias;
   bool robust;
''','''   bool support_lod_bias;
   bool robust;
   /* D3D-H6: D3D10/11 out-of-bounds semantics (implies robust) */
   bool windows_d3d_robust;
''')
    save(hp,h)
    pp='src/gallium/drivers/asahi/agx_pipe.c';pipe=(out/pp).read_text()
    pipe=replace(pipe,'''   ctx->robust = (flags & PIPE_CONTEXT_ROBUST_BUFFER_ACCESS);
''','''   ctx->robust = (flags & PIPE_CONTEXT_ROBUST_BUFFER_ACCESS);
   {
      AGX_WIN32_ASAHI_BACKEND *windows = agx_device(screen)->windows_private;
      ctx->windows_d3d_robust = windows && windows->D3dRobustness;
      if (ctx->windows_d3d_robust)
         ctx->robust = true;
   }
''')
    save(pp,pipe)
    sp='src/gallium/drivers/asahi/agx_state.c';state=(out/sp).read_text()
    state=replace(state,'#include "agx_state.h"\n',
        '#include "agx_state.h"\n#include "agx_win32_d3d_robustness.h"\n'
        '#include "agx_win32_d3d_texture_crawl.h"\n')
    a,b=function(state,'should_lower_robustness')
    state=state[:b]+'''

/* D3D-H6: UBO/SSBO loads and SSBO stores are lowered by
 * agx_win32_lower_d3d_buffer_access; buffer images and atomics as for GL
 * robustness, which gives D3D's rules (nothing written, result 0). */
static bool
agx_win32_should_lower_robustness_d3d(const nir_intrinsic_instr *intr,
                                      const void *data)
{
   const bool robust = true;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_store_ssbo:
      return false;
   default:
      return should_lower_robustness(intr, &robust);
   }
}'''+state[b:]
    state=replace(state,'''                      nir_shader *nir, bool support_lod_bias, bool robust)''',
        '''                      nir_shader *nir, bool support_lod_bias, bool robust,
                      bool d3d_robust)''')
    state=replace(state,'''   NIR_PASS(_, nir, nir_lower_robust_access, should_lower_robustness, &robust);''',
        '''   if (d3d_robust)
      NIR_PASS(_, nir, agx_win32_lower_d3d_buffer_access);
   NIR_PASS(_, nir, nir_lower_robust_access,
            d3d_robust ? agx_win32_should_lower_robustness_d3d : should_lower_robustness,
            &robust);''')
    # RC78 (winsys/agx_win32_d3d_texture_crawl.h): a D3D shader's descriptor
    # crawls of the per-draw texture table may run in the preamble; the table
    # agx_upload_textures fills holds nr_bindful_textures + 2 *
    # nr_bindful_images descriptors.
    state=replace(state,'''   NIR_PASS(_, nir, agx_nir_lower_texture);
''','''   /* T1: the D3D array-layer clamp without libagx_txs
    * (winsys/agx_win32_d3d_texture_crawl.h, APPLE_AGX_D3D_MAX_LAYER=1) */
   if (d3d_robust)
      NIR_PASS(_, nir, agx_win32_lower_d3d_layer_clamp);
   NIR_PASS(_, nir, agx_nir_lower_texture);
   if (d3d_robust)
      NIR_PASS(_, nir, agx_win32_speculate_texture_crawls,
               so->info.nr_bindful_textures + 2 * so->info.nr_bindful_images);
   /* M3: loop-invariant descriptor crawls (and their address math) leave
    * their loops; non-speculative (winsys/agx_win32_d3d_texture_crawl.h) */
   NIR_PASS(_, nir, agx_win32_hoist_loop_invariants);
   /* L4: loop-invariant constant-buffer loads under soft faults
    * (winsys/agx_win32_soft_fault.h, APPLE_AGX_D3D_LICM_CONST=1) */
   NIR_PASS(_, nir, agx_win32_hoist_constant_loads, agx_win32_soft_faults(dev));
''')
    call='   agx_shader_initialize(dev, so, nir, ctx->support_lod_bias, ctx->robust);'
    if state.count(call)!=2:
        raise RuntimeError('Native shader initialization callers changed')
    state=state.replace(call,'''   agx_shader_initialize(dev, so, nir, ctx->support_lod_bias, ctx->robust,
                         ctx->windows_d3d_robust);''')
    a,b=function(state,'agx_update_vs')
    state=state[:a]+replace(state[a:b],'''      .prolog.vs.robustness.level =
         ctx->robust ? AGX_ROBUSTNESS_GL : AGX_ROBUSTNESS_DISABLED,''','''      .prolog.vs.robustness.level =
         ctx->windows_d3d_robust ? AGX_ROBUSTNESS_D3D :
         ctx->robust ? AGX_ROBUSTNESS_GL : AGX_ROBUSTNESS_DISABLED,''')+state[b:]
    save(sp,state)
    up='src/gallium/drivers/asahi/agx_uniforms.c';uniforms=(out/up).read_text()
    a,b=function(uniforms,'agx_set_cbuf_uniforms')
    uniforms=uniforms[:a]+replace(uniforms[a:b],'''      unif->ubo_size[cb] = st->cb[cb].buffer_size;
   }
''','''      unif->ubo_size[cb] = st->cb[cb].buffer_size;
   }

   /* D3D-H6 (D3D11.3 7.5): a slot with nothing bound reads 0. The D3D
    * lowering clamps the offset to 0 and selects 0, but the load still reads
    * the slot's base: point every unbound slot at the device zero page with
    * size 0 on every upload (Asahi keeps an unbound slot's previous base and
    * size, or 0, an unmapped VA). */
   if (batch->ctx->windows_d3d_robust) {
      struct agx_bo *zero = agx_device(batch->ctx->base.screen)->zero_bo;

      for (unsigned cb = 0; cb < PIPE_MAX_CONSTANT_BUFFERS; ++cb) {
         if (!(st->cb_mask & BITFIELD_BIT(cb)) || !st->cb[cb].buffer) {
            unif->ubo_base[cb] = zero->va->addr;
            unif->ubo_size[cb] = 0;
         }
      }
   }
''')+uniforms[b:]
    save(up,uniforms)


def project_wait_timing(out, save):
    """RC42: preserve native bodies; bracket void sync/flush paths on all exits.

    Every affected TU includes the declaration-bearing Asahi adapter header.
    The clock/collector remains in the UMD; GL without a hook is inert.
    """
    groups = {
        'agx_batch.c': {
            'agx_sync_writer': 'AgxWaitSyncWriter',
            'agx_sync_readers': 'AgxWaitSyncReaders',
            'agx_flush_writer': 'AgxWaitFlush',
            'agx_flush_readers': 'AgxWaitFlush',
            'agx_flush_all': 'AgxWaitFlush',
            'agx_sync_all': 'AgxWaitSyncReaders',
        },
        'agx_pipe.c': {
            'agx_prepare_for_map': 'AgxWaitTransferMap',
            'agx_blit_to_staging': 'AgxWaitStagingBlit',
            'agx_blit_from_staging': 'AgxWaitStagingBlit',
            'agx_flush_batch': 'AgxWaitFlush',
        },
        'agx_query.c': {
            'agx_query_increment_cpu': 'AgxWaitQueryIncrement',
            'sync_query_writers': 'AgxWaitQueryWriters',
            'flush_query_writers': 'AgxWaitQueryWriters',
        },
    }
    for filename, sites in groups.items():
        path = 'src/gallium/drivers/asahi/' + filename
        text = (out/path).read_text()
        if '#include "agx_win32_asahi_bo.h"' not in text:
            text = replace(text, '#include "agx_state.h"',
                           '#include "agx_state.h"\n#include "agx_win32_asahi_bo.h"')
        for name, site in sites.items():
            a, b = function(text, name)
            original = text[a+1:b-1]
            # Only void returns are accepted, so a future return-type change
            # fails projection instead of accidentally evaluating it twice.
            if re.search(r'\breturn\s+[^;]+;', original):
                raise RuntimeError('Wait scope needs void function: ' + name)
            original = re.sub(r'\breturn\s*;',
                '{ AgxWin32WaitEnd(wait_token); return; }', original)
            timed = '{\n   unsigned wait_token = AgxWin32WaitBegin(' + site + ');' + original
            timed += '\n   AgxWin32WaitEnd(wait_token);\n}'
            text = text[:a] + timed + text[b:]
        if filename == 'agx_batch.c':
            text = replace(text,
                '   agx_sync_batch_for_reason(ctx, batch, "Too many batches");',
                '   unsigned slot_wait = AgxWin32WaitBegin(AgxWaitBatchSlot);\n'
                '   agx_sync_batch_for_reason(ctx, batch, "Too many batches");\n'
                '   AgxWin32WaitEnd(slot_wait);')
        save(path, text)


def project_pass_end(out, save):
    """PASS-END (agx_win32_pass_end.h, receipt only): the reason a flush function was given, for its length.

    Set on entry and restored on every exit, so a flush asked for an idle batch leaves nothing behind and a flush without
    a reason names none. One pointer load and two stores per call; nothing reads it unless the receipt is on.
    """
    hp = 'src/gallium/drivers/asahi/agx_state.h'
    h = (out/hp).read_text()
    h = replace(h, '   struct agx_query *windows_retired_queries;\n',
                '   struct agx_query *windows_retired_queries;\n   const char *windows_flush_cause;\n')
    save(hp, h)
    path = 'src/gallium/drivers/asahi/agx_batch.c'
    text = (out/path).read_text()
    for name in ('agx_flush_all', 'agx_sync_all', 'agx_flush_batch_for_reason', 'agx_sync_batch_for_reason',
                 'agx_flush_readers_except', 'agx_flush_writer_except'):
        a, b = function(text, name)
        original = text[a+1:b-1]
        if re.search(r'\breturn\b', original):
            raise RuntimeError('Pass end scope needs one exit: ' + name)
        text = (text[:a] + '{\n#ifdef APPLE_AGX_GPUVA_WINSYS\n   const char *const outer_cause = ctx->windows_flush_cause;\n'
                '   ctx->windows_flush_cause = reason;\n#endif' + original.rstrip() +
                '\n#ifdef APPLE_AGX_GPUVA_WINSYS\n   ctx->windows_flush_cause = outer_cause;\n#endif\n}' + text[b:])
    save(path, text)


def project_pass_join(out, save):
    """PASS-JOIN (agx_win32_pass_join.h): the sRGB and the linear view of one format share a render pass.

    batch->key stays the view that opened the pass. What a draw encodes with comes from the bound framebuffer.
    """
    hp = 'src/gallium/drivers/asahi/agx_state.h'
    h = (out/hp).read_text()
    h = replace(h, 'struct agx_batch {', '''struct agx_batch {
#ifdef APPLE_AGX_GPUVA_WINSYS
   /* PASS-JOIN (agx_win32_pass_join.h): changes of the views inside this pass, and the targets whose view now differs
    * from the key's */
   unsigned windows_joins, windows_join_view;
   bool windows_stencil_clear; /* STENCIL-CLEAR-JOIN: a stencil clear became this pass's clear value */
#endif''')
    prototype = 'void agx_decompress_inplace(struct agx_batch *batch, struct pipe_surface *surf,'
    h = replace(h, prototype, '#ifdef APPLE_AGX_GPUVA_WINSYS\n#include "agx_win32_pass_join.h"\n#endif\n\n' + prototype)
    if "u_framebuffer.h" not in h:
        h = replace(h, '#include "util/bitset.h"', '#include "util/bitset.h"\n#include "gallium/auxiliary/util/u_framebuffer.h"')
    save(hp, h)

    path = 'src/gallium/drivers/asahi/agx_batch.c'
    text = (out/path).read_text()
    a, b = function(text, 'agx_batch_init')
    text = text[:a] + replace(text[a:b], '   batch->draws = 0;\n', '''   batch->draws = 0;
#ifdef APPLE_AGX_GPUVA_WINSYS
   batch->windows_joins = batch->windows_join_view = 0;
   batch->windows_stencil_clear = false;
#endif
''') + text[b:]
    a, b = function(text, 'agx_get_batch_for_framebuffer')
    text = text[:a] + replace(text[a:b], '''         return candidate;
      }
   }

#ifdef APPLE_AGX_GPUVA_WINSYS
''', '''         return candidate;
      }
   }

#ifdef APPLE_AGX_GPUVA_WINSYS
   /* PASS-JOIN: an open pass that differs in the sRGB view only */
   struct agx_batch *joined = agx_win32_join_find(ctx, state);
   if (joined)
      return joined;
''') + text[b:]
    a, b = function(text, 'agx_get_batch')
    text = text[:a] + replace(text[a:b],
        '   assert(util_framebuffer_state_equal(&ctx->framebuffer, &ctx->batch->key));',
        '''#ifdef APPLE_AGX_GPUVA_WINSYS
   if (took)
      agx_win32_join_note(ctx->batch, &ctx->framebuffer);
   assert(ctx->batch->windows_join_view
             ? agx_win32_join_views(ctx->batch, &ctx->framebuffer)
             : util_framebuffer_state_equal(&ctx->framebuffer, &ctx->batch->key));
#else
   assert(util_framebuffer_state_equal(&ctx->framebuffer, &ctx->batch->key));
#endif''') + text[b:]
    a, b = function(text, 'agx_get_batch')
    text = text[:a] + replace(text[a:b], '   if (!ctx->batch || agx_batch_is_compute(ctx->batch)) {', '''   const bool took = !ctx->batch || agx_batch_is_compute(ctx->batch);
   if (took) {''') + text[b:]
    save(path, text)

    path = 'src/gallium/drivers/asahi/agx_state.c'
    text = (out/path).read_text()
    a, b = function(text, 'agx_update_fs')
    fs = text[a:b]
    # The view of this draw, not the one that opened the pass; equal without joined views.
    fs = replace(fs, 'key.rt_formats[i] = batch->key.cbufs[i].format;', 'key.rt_formats[i] = ctx->framebuffer.cbufs[i].format;')
    fs = replace(fs, 'link_key.epilog.fs.rt_formats[i] = batch->key.cbufs[i].format;',
                 'link_key.epilog.fs.rt_formats[i] = ctx->framebuffer.cbufs[i].format;')
    text = text[:a] + fs + text[b:]
    text = replace(text, '''   ctx->windows_draw_bindings = NULL;
   agx_legalize_feedback_loops(ctx);
''', '''   ctx->windows_draw_bindings = NULL;
#ifdef APPLE_AGX_GPUVA_WINSYS
   agx_win32_join_draw(ctx);
#endif
   agx_legalize_feedback_loops(ctx);
''')
    save(path, text)

    path = 'src/gallium/drivers/asahi/agx_pipe.c'
    text = (out/path).read_text()
    a, b = function(text, 'agx_clear')
    text = text[:a] + replace(text[a:b], '   struct agx_batch *batch = agx_get_batch(ctx);\n',
                              '#ifdef APPLE_AGX_GPUVA_WINSYS\n   agx_win32_join_clear(ctx, buffers);\n#endif\n   struct agx_batch *batch = agx_get_batch(ctx);\n') + text[b:]
    save(path, text)
