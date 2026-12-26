#!/usr/bin/env python3
"""RC33 projection onto the pinned native state producer and libagx bundle."""
import hashlib
import json
import re


# IE1a (mesa/winsys/agx_win32_expand_ahead.h): the expansion batch lookup
# needs agx_batch.c's static agx_get_batch_for_framebuffer.
EXPAND_OPEN = '''/* IE1a: opens and links R's expansion batch, before R's draw is entered:
 * a compute batch keyed by R's slot, which neither agx_get_compute_batch
 * nor any framebuffer produces, and never ctx->batch. */
struct agx_batch *
agx_win32_expand_open(struct agx_context *ctx, struct agx_batch *render)
{
   if (ctx->any_faults || !render || agx_batch_is_compute(render) ||
       !agx_batch_is_active(render))
      return NULL;
   struct pipe_framebuffer_state key = {.width = AGX_COMPUTE_BATCH_WIDTH};
   key.height = (uint16_t)(AGX_WIN32_EXPAND_KEY_HEIGHT + agx_batch_idx(render));
   struct agx_batch *expand = agx_get_batch_for_framebuffer(ctx, &key);
   if (ctx->any_faults || !expand)
      return NULL;
   if (!agx_batch_is_compute(expand) || !expand->cdm.bo || !expand->cdm.current ||
       (expand->windows_expand_owner && expand->windows_expand_owner != render)) {
      AgxWin32AsahiMarkContextFault(ctx, (5u << 16) | __LINE__);
      return NULL;
   }
   /* Making room may have evicted (submitted) R itself. */
   if (!agx_batch_is_active(render) || agx_batch_is_submitted(render)) {
      if (!expand->windows_expand_dispatches) {
         expand->windows_expand_owner = NULL;
         agx_batch_reset(ctx, expand);
      }
      return NULL;
   }
   expand->windows_expand_owner = render;
   render->windows_expand = expand;
   AgxWin32PerfNote("Expand ahead: expansion batch opened");
   return expand;
}

/* IE1a: the CPU shadow of [va, va + bytes) in R's pipeline pool, inside
 * what the pool handed out; NULL otherwise. */
const void *
agx_win32_expand_template_cpu(struct agx_batch *render, uint64_t va, size_t bytes)
{
   if (!va || !bytes)
      return NULL;
   util_dynarray_foreach(&render->pipeline_pool.bos, struct agx_bo *, entry) {
      struct agx_bo *bo = *entry;
      if (!bo || !bo->va || va < bo->va->addr)
         continue;
      const uint64_t offset = va - bo->va->addr;
      const size_t used = bo == render->pipeline_pool.transient_bo ?
         (size_t)render->pipeline_pool.transient_offset : bo->size;
      if (offset > used || bytes > used - (size_t)offset)
         continue;
      const uint8_t *map = (const uint8_t *)agx_bo_map(bo);
      return map ? map + (size_t)offset : NULL;
   }
   return NULL;
}

/* PF1 (agx_win32_expand_ahead.h): the context's open application compute
 * batch, looked up by agx_get_compute_batch's key and never created. */
struct agx_batch *
agx_win32_fold_compute(struct agx_context *ctx)
{
   const struct pipe_framebuffer_state key = {.width = AGX_COMPUTE_BATCH_WIDTH};
   unsigned i;
   foreach_active(ctx, i) {
      struct agx_batch *batch = &ctx->batches.slots[i];
      if (util_framebuffer_state_equal(&batch->key, &key))
         return agx_batch_is_submitted(batch) ? NULL : batch;
   }
   return NULL;
}

/* PF1: wb is the recorded writer of the resource (or of its stencil). */
bool
agx_win32_fold_writer(struct agx_context *ctx, struct agx_batch *wb,
                      struct pipe_resource *resource)
{
   struct agx_resource *rsrc = resource ? agx_resource(resource) : NULL;
   if (!rsrc || !rsrc->bo)
      return false;
   if (agx_writer_get(ctx, rsrc->bo->handle) == wb)
      return true;
   return rsrc->separate_stencil && rsrc->separate_stencil->bo &&
          agx_writer_get(ctx, rsrc->separate_stencil->bo->handle) == wb;
}

/* PF1: wb is the recorded writer of a target of the bound framebuffer. */
bool
agx_win32_fold_target(struct agx_context *ctx, struct agx_batch *wb)
{
   for (unsigned i = 0; i < ctx->framebuffer.nr_cbufs; ++i)
      if (agx_win32_fold_writer(ctx, wb, ctx->framebuffer.cbufs[i].texture))
         return true;
   return agx_win32_fold_writer(ctx, wb, ctx->framebuffer.zsbuf.texture);
}

/* PF1: render is the recorded writer of a BO wb uses; the rc105 scan
 * (agx_win32_submit_order.h) would then submit render before wb. */
bool
agx_win32_fold_render_writes(struct agx_context *ctx, struct agx_batch *wb,
                             struct agx_batch *render)
{
   uint8_t writers[AGX_MAX_BATCHES];
   const unsigned found = agx_win32_submit_order_writers(
      (const uint32_t *)wb->bo_list.set, wb->bo_list.bit_count,
      (const uint8_t *)ctx->writer.data, ctx->writer.size,
      (const uint32_t *)ctx->batches.active, AGX_MAX_BATCHES,
      agx_batch_idx(wb), writers);
   for (unsigned i = 0; i < found; ++i)
      if (writers[i] == agx_batch_idx(render))
         return true;
   return false;
}

/* PF1: a render reset while its sealed compute batch may still write the
 * render's stream outputs gives them to that batch, which retires them
 * (RC71 agx_win32_stream_scratch_retire) only after its kernels ran. */
void
agx_win32_fold_adopt(struct agx_batch *wb, struct agx_batch *render)
{
   struct agx_pool *from[2] = {&render->windows_stream_pool, &render->windows_stream_usc_pool};
   struct agx_pool *to[2] = {&wb->windows_stream_pool, &wb->windows_stream_usc_pool};
   for (unsigned kind = 0; kind < 2; ++kind) {
      util_dynarray_foreach(&from[kind]->bos, struct agx_bo *, entry)
         util_dynarray_append_typed(&to[kind]->bos, struct agx_bo *, *entry);
      util_dynarray_clear(&from[kind]->bos);
   }
}

'''


# PF1 (agx_win32_expand_ahead.h): every agx_batch.c flush that can reach a
# sealed compute batch. A hazard flush the render itself requests is
# deferred (agx_win32_fold_defers); every other one is labelled with its
# cause and goes through the seal-drop point at the top of agx_flush_batch.
# With the switch off no batch is sealed: every hook below is a no-op.
FOLD_FLUSHES = (
    # agx_flush_readers_except: readers before a write; except = the writer
    ('''      if (agx_batch_uses_bo(batch, rsrc->bo)) {
         perf_debug_ctx(ctx, "Flush reader due to: %s\\n", reason);''',
     '''      if (agx_batch_uses_bo(batch, rsrc->bo) &&
          !agx_win32_fold_defers(ctx, batch, except,
             except ? AGX_WIN32_FOLD_CAUSE_HAZARD : AGX_WIN32_FOLD_CAUSE_RESOURCE)) {
         perf_debug_ctx(ctx, "Flush reader due to: %s\\n", reason);'''),
    # agx_flush_writer_except: read-after-write; except = the reader
    ('''   if (writer && writer != except &&
       (agx_batch_is_active(writer) || agx_batch_is_submitted(writer))) {''',
     '''   if (writer && writer != except &&
       (agx_batch_is_active(writer) || agx_batch_is_submitted(writer)) &&
       !(agx_batch_is_active(writer) &&
         agx_win32_fold_defers(ctx, writer, except,
            except ? AGX_WIN32_FOLD_CAUSE_HAZARD : AGX_WIN32_FOLD_CAUSE_RESOURCE))) {'''),
    # agx_batch_writes_internal: write-after-write by the writing batch
    ('''   if (writer)
      agx_flush_writer(ctx, rsrc, "Multiple writers");''',
     '''   if (writer && !agx_win32_fold_defers(ctx, writer, batch, AGX_WIN32_FOLD_CAUSE_HAZARD))
      agx_flush_writer(ctx, rsrc, "Multiple writers");'''),
    ('''   assert(!writer || agx_batch_is_submitted(writer));''',
     '''   assert(!writer || agx_batch_is_submitted(writer) ||
          agx_win32_fold_owner(writer) == batch);'''),
    # agx_get_batch_for_framebuffer: batch-slot eviction
    ('''   agx_sync_batch_for_reason(ctx, batch, "Too many batches");''',
     '''   agx_win32_fold_cause(batch, AGX_WIN32_FOLD_CAUSE_EVICT);
   agx_sync_batch_for_reason(ctx, batch, "Too many batches");'''),
    # agx_flush_all
    ('''      if (reason)
         perf_debug_ctx(ctx, "Flushing due to: %s\\n", reason);

      agx_flush_batch(ctx, &ctx->batches.slots[idx]);''',
     '''      if (reason)
         perf_debug_ctx(ctx, "Flushing due to: %s\\n", reason);

      agx_win32_fold_cause(&ctx->batches.slots[idx], AGX_WIN32_FOLD_CAUSE_FLUSH_ALL);
      agx_flush_batch(ctx, &ctx->batches.slots[idx]);'''),
    # agx_sync_all
    ('''   foreach_active(ctx, idx) {
      agx_flush_batch(ctx, &ctx->batches.slots[idx]);
   }''',
     '''   foreach_active(ctx, idx) {
      agx_win32_fold_cause(&ctx->batches.slots[idx], AGX_WIN32_FOLD_CAUSE_FLUSH_ALL);
      agx_flush_batch(ctx, &ctx->batches.slots[idx]);
   }'''),
    # agx_get_compute_batch: new work never joins a sealed compute batch
    ('''agx_get_compute_batch(struct agx_context *ctx)
{
   if (ctx->any_faults)
      return NULL;
''',
     '''agx_get_compute_batch(struct agx_context *ctx)
{
   if (ctx->any_faults)
      return NULL;
   agx_win32_fold_dispatch(ctx);
   if (ctx->any_faults)
      return NULL;
'''),
)


def project_fold_flushes(s):
    s=once(s,'#include "agx_state.h"\n','#include "agx_state.h"\n#include "agx_win32_submit_order.h"\n')
    for old,new in FOLD_FLUSHES:
        s=once(s,old,new)
    return s


def once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('Ambiguous indirect stream anchor: '+old[:100])
    return text.replace(old,new,1)


def generated(project):
    winsys=project/'drivers/apple-agx/mesa/winsys'
    directory=winsys/'indirect-stream-generated'
    manifest=json.loads((directory/'manifest.json').read_text())
    for name in ('agx_win32_indirect_stream.cl','agx_win32_indirect_stream.h'):
        if hashlib.sha256((winsys/name).read_bytes()).hexdigest()!=manifest['inputs'][name]:
            raise RuntimeError('Regenerate indirect stream kernel after changing '+name)
    for name,sha in manifest['outputs'].items():
        if hashlib.sha256((directory/name).read_bytes()).hexdigest()!=sha:
            raise RuntimeError('Indirect stream generated output changed: '+name)
    return directory


def project_library_c(text, project):
    extra=(generated(project)/'agx_win32_stream_shaders.c').read_text()
    begin=extra.index('static const uint32_t ')
    end=extra.index('const uint32_t *libagx_g13g[')
    text=once(text,'#include "libagx_shaders.h"',
              '#include "libagx_shaders.h"\n'+extra[begin:end])
    for chip in ('g13g','g13x'):
        anchor='const uint32_t *libagx_'+chip+'[LIBAGX_NUM_PROGRAMS] = {'
        entry=extra[extra.index(anchor)+len(anchor):].split('};',1)[0]
        text=once(text,anchor,anchor+entry)
    return text


def project_sources(out, project, overlays):
    def save(path,text):
        (out/path).write_text(text)
        overlays.setdefault(path,{})['after_indirect_stream']=hashlib.sha256(text.encode()).hexdigest()

    extra=(generated(project)/'agx_win32_stream_shaders.h').read_text()
    extra=extra[extra.index('struct libagx_win32_indirect_stream_args {'):]
    extra=re.sub(r'enum libagx_program \{.*?\};','',extra,flags=re.S)
    extra=extra[:extra.index('extern const uint32_t *')]
    path='src/asahi/lib/libagx_shaders.h'
    h=(out/path).read_text()
    h=once(h,'    LIBAGX_NUM_PROGRAMS,',
           '    LIBAGX_WIN32_INDIRECT_STREAM,\n    LIBAGX_WIN32_INDIRECT_STREAM_MULTI,\n    LIBAGX_NUM_PROGRAMS,')
    save(path,h+'\n'+extra)

    path='src/gallium/drivers/asahi/agx_state.h'
    h=(out/path).read_text()
    h=once(h,'struct agx_encoder {', '''struct agx_encoder {
   /* CPU/GPU construction coordinates of the current linked chunk. */
   struct agx_ptr windows_chunk;''')
    h=once(h,'      bool uses_fbfetch;',
           '      bool uses_fbfetch;\n      bool windows_uses_draw_id;')
    h=once(h,'   void *windows_draw_bindings_data;', '''   void *windows_draw_bindings_data;
   struct agx_win32_indirect_stream *windows_indirect_stream;
   unsigned windows_indirect_path, windows_indirect_reason;
   unsigned windows_indirect_encode_us;
   /* PF1 (agx_win32_expand_ahead.h): this counted draw's fold outcome, and
    * the fold counters since the last present */
   unsigned windows_indirect_fold, windows_fold_counts[20];
   /* ONE-LAUNCH (agx_win32_expand_ahead.h): tables opened, draws appended, stream draws since the last present */
   unsigned windows_one_launch_counts[3];
   /* B-E: the D3D12 owner's per-draw gate said HOIST for this counted draw
    * (AgxWin32AsahiSetExpandBefore, cleared after the draw) */
   unsigned windows_expand_before;
   /* RC71: idle stream outputs of retired batches (agx_win32_stream_scratch.h) */
   struct agx_bo *windows_stream_spare[2][16];
   /* rc88: stream output bytes held by unretired batches, and their peak */
   unsigned long long windows_stream_live[2], windows_stream_peak[2];
   /* rc89: GPU-count feedback words, and what retired batches reported:
    * largest count, dispatches, dispatches past their capacity */
   struct agx_bo *windows_stream_feedback;
   unsigned long long windows_stream_observed, windows_stream_reports, windows_stream_overflows;
   /* rc89: capacity in records, and stream requests (bytes) since it changed */
   unsigned long long windows_stream_want, windows_stream_request_min[2], windows_stream_request_max[2];
   /* STREAM_KEEP (agx_win32_stream_scratch.h): receipt counters */
   unsigned long long windows_stream_keep_counts[4];''')
    h=once(h,'struct agx_batch {', '''struct agx_batch {
   /* GPU-produced data only: never CPU-mapped or shadow-published. */
   struct agx_pool windows_stream_pool, windows_stream_usc_pool;
   /* IE1a (agx_win32_expand_ahead.h): a render's open expansion batch, an
    * expansion batch's render, and its stream dispatches. */
   struct agx_batch *windows_expand, *windows_expand_owner;
   unsigned windows_expand_dispatches;
   /* ONE-LAUNCH (agx_win32_indirect_stream.h): the open multi-draw table in this batch's pool, the render batch
    * it was opened for, and the CDM position right after its launch. */
   struct agx_win32_stream_multi *windows_stream_multi;
   const struct agx_batch *windows_stream_multi_render;
   const uint8_t *windows_stream_multi_end;
   /* PF1 (same header): sealed as its render's expansion batch; the fold
    * marks, kept until reuse; the cause labelling its next flush. */
   bool windows_expand_fold;
   unsigned windows_fold_marks, windows_fold_cause;
   /* B-E (same header, APPLE_AGX_D3D12_EXPAND_BEFORE=1): a render's sealed
    * compute batch Wb while its kernels go to its own expansion batch E
    * (windows_expand) ahead of Wb: no kernels and no fold marks on Wb. */
   struct agx_batch *windows_expand_seal;''')
    h=once(h,'''void agx_decompress_inplace(struct agx_batch *batch, struct pipe_surface *surf,
                            const char *reason);''','''void agx_decompress_inplace(struct agx_batch *batch, struct pipe_surface *surf,
                            const char *reason);

#include "agx_win32_stream_scratch.h"
#include "agx_win32_expand_ahead.h"''')
    save(path,h)

    path='src/gallium/drivers/asahi/agx_batch.c'
    s=(out/path).read_text()
    s=once(s,'return (struct agx_encoder){.bo = bo, .current = map, .end = map + bo->size};',
           '''return (struct agx_encoder){.bo = bo, .current = map, .end = map + bo->size,
      .windows_chunk = {map, bo->va->addr}};''')
    s=once(s,'   agx_pool_init(&batch->pool, dev, "Batch pool", AGX_WIN32_BO_SHADOW, true);',
           '''   agx_pool_init(&batch->windows_stream_pool, dev, "GPU indirect VDM",
                 AGX_WIN32_BO_GPU_ONLY, false);
   agx_pool_init(&batch->windows_stream_usc_pool, dev, "GPU indirect USC",
                 AGX_WIN32_BO_GPU_ONLY | AGX_BO_LOW_VA, false);
   agx_pool_init(&batch->pool, dev, "Batch pool", AGX_WIN32_BO_SHADOW, true);''')
    # IE1a: no batch starts linked to an expansion batch or render.
    s=once(s,'   batch->incoherent_writes = false;\n',
           '''   batch->windows_expand = NULL;
   batch->windows_expand_owner = NULL;
   batch->windows_expand_dispatches = 0;
   batch->windows_stream_multi = NULL;
   batch->windows_stream_multi_render = NULL;
   batch->windows_stream_multi_end = NULL;
   batch->windows_expand_fold = false;
   batch->windows_fold_marks = 0;
   batch->windows_fold_cause = 0;
   batch->windows_expand_seal = NULL;
   batch->incoherent_writes = false;
''')
    # IE1a: unlink; a render reset with an open expansion batch aborts it.
    s=once(s,'   agx_bo_unreference(dev, screen->rodata);\n   agx_bo_unreference(dev, batch->vdm.bo);',
           '''   agx_win32_expand_cleanup(ctx, batch);
   agx_bo_unreference(dev, screen->rodata);
   agx_bo_unreference(dev, batch->vdm.bo);''')
    s=once(s,'void\nagx_flush_all(struct agx_context *ctx, const char *reason)\n', EXPAND_OPEN+
           'void\nagx_flush_all(struct agx_context *ctx, const char *reason)\n')
    s=project_fold_flushes(s)
    # RC71: the retired batch gives its stream outputs back to the context.
    s=once(s,'   agx_pool_cleanup(&batch->pipeline_pool);',
           '''   agx_pool_cleanup(&batch->pipeline_pool);
   agx_win32_stream_scratch_retire(ctx, &batch->windows_stream_pool, 0);
   agx_win32_stream_scratch_retire(ctx, &batch->windows_stream_usc_pool, 1);''')
    save(path,s)

    path='src/gallium/drivers/asahi/agx_pipe.c'
    s=(out/path).read_text()
    s=once(s,'   agx_scratch_fini(&ctx->scratch_cs);',
           '   agx_scratch_fini(&ctx->scratch_cs);\n   agx_win32_stream_scratch_fini(ctx);')
    save(path,s)

    path='src/asahi/lib/pool.c'
    s=(out/path).read_text()
    s=once(s,'#include "pool.h"','#include "pool.h"\n#include "agx_win32_asahi_bo.h"')
    s=once(s,'''   void *mapped = agx_bo_map(bo);
   if (!mapped) return (struct agx_ptr){0};''',
           '''   bool gpu_only = pool->create_flags & AGX_WIN32_BO_GPU_ONLY;
   void *mapped = gpu_only ? NULL : agx_bo_map(bo);
   if (!mapped && !gpu_only) return (struct agx_ptr){0};''')
    s=once(s,'      .cpu = (char *)mapped + offset,',
           '      .cpu = mapped ? (char *)mapped + offset : NULL,')
    save(path,s)

    path='src/gallium/drivers/asahi/agx_win32_pipeline.inc'
    s=(out/path).read_text()
    s=once(s,'      agx_usc_uniform(&b, cs->push[i].uniform, cs->push[i].length,', '''      if (phys_stage == MESA_SHADER_VERTEX && ctx->windows_indirect_stream &&
          table == AGX_SYSVAL_TABLE_PARAMS) {
         if (cs->push[i].offset || cs->push[i].length != 4) {
            AgxWin32AsahiMarkContextFault(ctx, (5u << 16) | __LINE__);
            return 0;
         }
         ctx->windows_indirect_stream->params_offset = b.head - (uint8_t *)t.cpu;
         ctx->windows_indirect_stream->params_uniform = cs->push[i].uniform;
      }
      agx_usc_uniform(&b, cs->push[i].uniform, cs->push[i].length,''')
    s=once(s,'   return agx_usc_addr(dev, t.gpu);', '''   if (phys_stage == MESA_SHADER_VERTEX && ctx->windows_indirect_stream) {
      ctx->windows_indirect_stream->usc_template = t.gpu;
      ctx->windows_indirect_stream->usc_bytes = b.head - (uint8_t *)t.cpu;
   }
   return agx_usc_addr(dev, t.gpu);''')
    save(path,s)

    path='src/gallium/drivers/asahi/agx_state.c'
    s=(out/path).read_text()
    # RC69: keep the exact native VS block of the template draw; each GPU
    # record repeats it with only its own pipeline word.
    s=once(s,'''      /* Pad up to a multiple of 8 bytes */
      memset(out, 0, 4);
      out += 4;
   }''', '''      /* Pad up to a multiple of 8 bytes */
      memset(out, 0, 4);
      out += 4;
      if (ctx->windows_indirect_stream) {
         memcpy(ctx->windows_indirect_stream->vs_state,
                out - sizeof(ctx->windows_indirect_stream->vs_state),
                sizeof(ctx->windows_indirect_stream->vs_state));
         ctx->windows_indirect_stream->vs_state_valid = true;
      }
   }''')
    s=once(s,'   enc->end = enc->current + size;',
           '   enc->end = enc->current + size;\n   enc->windows_chunk = T;')
    s=once(s,'''   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   if (nir->info.stage == MESA_SHADER_FRAGMENT)''', '''   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   so->info.windows_uses_draw_id =
      BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_DRAW_ID);

   if (nir->info.stage == MESA_SHADER_FRAGMENT)''')
    s=once(s,'#include "agx_win32_pipeline.inc"',
           '#include "agx_win32_indirect_stream.h"\n#include "util/os_time.h"\n#include "agx_win32_pipeline.inc"')
    s=once(s,'#include "agx_win32_counted_indirect.h"\n\n','')
    s=once(s,'static void\nagx_draw_vbo_windows_body(',
           '#include "agx_win32_counted_indirect.h"\n\nstatic void\nagx_draw_vbo_windows_body(')
    s=once(s,'''   out = (void *)agx_vdm_draw((uint32_t *)out, 0 /* ignored for now */, draw,
                              agx_primitive_for_pipe(info->mode));''', '''   if (ctx->windows_indirect_stream) {
      out = agx_win32_emit_indirect_stream(batch, ctx->windows_indirect_stream,
                                            draw, agx_primitive_for_pipe(info->mode), out);
      if (!out) return;
   } else {
      out = (void *)agx_vdm_draw((uint32_t *)out, 0 /* ignored for now */, draw,
                                 agx_primitive_for_pipe(info->mode));
   }''')
    # The stream kernel counts all emitted records; native IA would count
    # the template record once more (and count it even when GPU count is zero).
    s=once(s, '   if (ctx->active_queries && !ctx->in_tess &&',
           '   if (!ctx->windows_indirect_stream && ctx->active_queries && !ctx->in_tess &&')
    s=once(s,'   agx_dirty_reset_graphics(ctx);', '''   agx_dirty_reset_graphics(ctx);
   /* The last GPU-selected USC differs from the CPU's template. Restore it
    * on the next ordinary draw, even if application state is unchanged. */
   if (ctx->windows_indirect_stream)
      ctx->dirty |= AGX_DIRTY_VS;''')
    # Edit only the public wrapper; native fallback bodies remain intact.
    split=s.rindex('static void\nagx_draw_vbo(')
    prefix,s=s[:split],s[split:]
    s=once(s,'   if (indirect && indirect->indirect_draw_count) {', '''   struct agx_win32_indirect_stream stream = {0};
   struct pipe_draw_indirect_info stream_indirect;
   if (bindings && indirect && !indirect->count_from_stream_output &&
       (indirect->indirect_draw_count || indirect->draw_count > 1)) {
      unsigned reason = agx_win32_stream_fallback(ctx, info, drawid_offset, num_draws);
      ctx->windows_indirect_reason = reason;
      if (!reason) {
         if (!agx_win32_stream_inputs_valid(info, indirect)) {
            AgxWin32AsahiMarkContextFault(ctx, (5u << 16) | __LINE__);
            return;
         }
         ctx->windows_draw_bindings = NULL;
         agx_win32_stream_flush_inputs(ctx, indirect);
         ctx->windows_draw_bindings = bindings;
         if (ctx->any_faults) return;
         stream.indirect = indirect;
         stream.mode = info->mode;
         stream.params_offset = UINT32_MAX;
         stream_indirect = *indirect;
         stream_indirect.draw_count = 1;
         stream_indirect.indirect_draw_count = NULL;
         stream_indirect.indirect_draw_count_offset = 0;
         indirect = &stream_indirect;
      } else {
         perf_debug_ctx(ctx, "GPU indirect stream fallback %u", reason);
      }
   }
   if (indirect && indirect->indirect_draw_count) {''')
    anchor='''   agx_draw_vbo_windows_body(pctx, info, drawid_offset, indirect, draws, num_draws);
   AgxWin32AsahiBatchTraceDraw(ctx, batch, 3u);'''
    s=once(s,anchor,'''   uint64_t encode_start = os_time_get_nano();
   if (stream.indirect) {
      ctx->windows_indirect_stream = &stream;
      ctx->dirty |= AGX_DIRTY_VS;
   }
   agx_draw_vbo_windows_body(pctx, info, drawid_offset, indirect, draws, num_draws);
   ctx->windows_indirect_stream = NULL;
   if (stream.indirect) {
      uint64_t us = (os_time_get_nano() - encode_start) / 1000u;
      ctx->windows_indirect_encode_us = MIN2(us, UINT32_MAX);
   }
   AgxWin32AsahiBatchTraceDraw(ctx, batch, 3u);''')
    save(path,prefix+s)
