/*
 * The D3D11 video processor.
 *
 * WINDOWS CONTRACT: the video processor part of D3DWDDM2_0DDI_VIDEODEVICEFUNCS
 * (d3d10umddi.h), whose semantics are ID3D11VideoDevice's and
 * ID3D11VideoContext(1)'s (Microsoft Learn).
 *
 * AGX CONTRACT: the GPU has no fixed function converter; the texture unit
 * filters both planes of a planar texture (agx_d3d11_planar.cpp) and compute
 * writes images.
 *
 * TRANSLATION: VideoProcessorBlt is one compute dispatch per stream
 * (agx_video_cs.hlsl) into a texture of the processor, then the frontend's
 * ordinary blit to the output.
 *
 * The DDI's documented failures are DXGI_ERROR_UNSUPPORTED for a view and
 * E_OUTOFMEMORY for a blit: any other code is a driver error to the runtime.
 *
 * Only what is implemented is reported: no decoder profiles, no
 * deinterlacing (interlaced streams are shown as whole frames), no PQ, HLG
 * or linear-light content, no planar output.
 *
 * SPDX-License-Identifier: MIT
 */
#include "gallium/frontends/d3d10umd/Device.h"
#include "gallium/frontends/d3d10umd/Format.h"
#include "gallium/frontends/d3d10umd/Resource.h"
#include "gallium/frontends/d3d10umd/State.h"

#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/u_sampler.h"

#include "agx_d3d11_ddi.h"
#include "agx_d3d11_planar.h"
#include "agx_d3d11_video.h"
#include "agx_video_cs.h"
#include "dxbc_to_nir.h"

namespace {

/* ----- the formats the video processor takes and writes ----- */

struct VideoFormat {
   DXGI_FORMAT format;
   bool ycbcr;
   UINT bits, padding;       /* code bits, and zero bits below them */
   bool alpha, input, output;
};

const VideoFormat *
video_format(DXGI_FORMAT format)
{
   static const VideoFormat formats[] = {
      {DXGI_FORMAT_NV12, true, 8, 0, false, true, false},
      {DXGI_FORMAT_P010, true, 10, 6, false, true, false},
      {DXGI_FORMAT_P016, true, 16, 0, false, true, false},
      {DXGI_FORMAT_B8G8R8A8_UNORM, false, 8, 0, true, true, true},
      {DXGI_FORMAT_B8G8R8X8_UNORM, false, 8, 0, false, true, true},
      {DXGI_FORMAT_R8G8B8A8_UNORM, false, 8, 0, true, true, true},
      {DXGI_FORMAT_R10G10B10A2_UNORM, false, 10, 0, true, true, true},
   };
   for (const VideoFormat &entry : formats)
      if (entry.format == format && (!entry.ycbcr || AgxD3d11PlanarEnabled()))
         return &entry;
   return NULL;
}

/* ------------------------------------------------------------------ */
/* Video processor                                                    */

#define AGX_VIDEO_STREAMS 8u
/* The constants' slot while the processor runs: above the API's and the
 * translator's own (DXBC_HEAP_TABLE_CB), so no application binding is lost. */
#define AGX_VIDEO_CB_SLOT 15u

struct VideoStream {
   bool has_source, has_dest;
   struct agx_video_rect source, dest;
   struct agx_video_colour ycbcr, rgb; /* by the kind of the input format */
   bool blend;                         /* off until asked for */
   float alpha;                        /* planar alpha */
   UINT rotation;                      /* quarter turns clockwise */
};

struct VideoProcessor {
   Device *device;
   void *shader, *sampler;
   struct pipe_resource *target; /* the composition, blitted to the output */
   bool has_target_rect;
   struct agx_video_rect target_rect;
   struct agx_video_colour colour; /* of the output */
   float background[4];
   bool background_ycbcr;
   VideoStream streams[AGX_VIDEO_STREAMS];
};

struct VideoInputView {
   Resource *resource;           /* the runtime's resource, planar or not */
   const VideoFormat *format;
   UINT layer, level;
   struct pipe_sampler_view *views[2];
};

struct VideoOutputView {
   Resource *resource;
   const VideoFormat *format;
   UINT layer, level;
};

struct agx_video_rect
video_rect(const RECT *rect)
{
   struct agx_video_rect out = {rect->left, rect->top, rect->right, rect->bottom};
   return out;
}

VideoProcessor *
video_processor(D3D11_1DDI_HVIDEOPROCESSOR handle)
{
   return static_cast<VideoProcessor *>(handle.pDrvPrivate);
}

VideoStream *
video_stream(D3D11_1DDI_HVIDEOPROCESSOR handle, UINT stream)
{
   VideoProcessor *processor = video_processor(handle);
   return processor && stream < AGX_VIDEO_STREAMS ? &processor->streams[stream] : NULL;
}

SIZE_T APIENTRY
CalcPrivateVideoProcessorEnumSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *)
{
   return sizeof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC);
}

HRESULT APIENTRY
CreateVideoProcessorEnum(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *args,
                         D3D11_1DDI_HVIDEOPROCESSORENUM hEnum, D3D11_1DDI_HRTVIDEOPROCESSORENUM)
{
   static volatile LONG count;
   UINT values[6] = {(UINT)args->Desc.InputFrameFormat, args->Desc.InputWidth, args->Desc.InputHeight,
                     args->Desc.OutputWidth, args->Desc.OutputHeight, (UINT)args->Desc.Usage};
   AgxD3d11Receipt(&count, "measure-video-processor-enum", values, 6u);
   memcpy(hEnum.pDrvPrivate, &args->Desc, sizeof(args->Desc));
   return S_OK;
}

void APIENTRY
DestroyVideoProcessorEnum(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM)
{
}

void APIENTRY
CheckVideoProcessorFormat(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, DXGI_FORMAT format,
                          UINT *support)
{
   const VideoFormat *video = video_format(format);
   *support = !video ? 0u :
      (video->input ? (UINT)D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT : 0u) |
      (video->output ? (UINT)D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT : 0u);
}

void APIENTRY
CheckVideoProcessorFormatConversion(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
                                    D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION *check)
{
   const VideoFormat *in = video_format(check->InputFormat), *out = video_format(check->OutputFormat);
   struct agx_video_colour from, to;
   check->Supported = in && in->input && out && out->output &&
      agx_video_dxgi_colour((unsigned)check->InputColorSpace, &from) &&
      agx_video_dxgi_colour((unsigned)check->OutputColorSpace, &to) &&
      (from.matrix != AGX_VIDEO_RGB) == in->ycbcr && to.matrix == AGX_VIDEO_RGB;
}

void APIENTRY
GetVideoProcessorCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
                      D3D11_1DDI_VIDEO_PROCESSOR_CAPS *caps)
{
   memset(caps, 0, sizeof(*caps));
   caps->DeviceCaps = D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_RGB_RANGE_CONVERSION |
                      D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION |
                      D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_NOMINAL_RANGE;
   caps->FeatureCaps = D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION |
                       D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_STREAM;
   caps->RateConversionCapsCount = 1;
   caps->MaxInputStreams = AGX_VIDEO_STREAMS;
   caps->MaxStreamStates = AGX_VIDEO_STREAMS;
}

/* One entry: frames as they come, no past or future frames. */
void APIENTRY
GetVideoProcessorRateConversionCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM, UINT,
                                    D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *caps)
{
   memset(caps, 0, sizeof(*caps));
}

SIZE_T APIENTRY
CalcPrivateVideoProcessorSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *)
{
   return sizeof(VideoProcessor);
}

void
video_processor_release(VideoProcessor *processor)
{
   struct pipe_context *pipe = processor->device->pipe;
   if (processor->shader)
      pipe->delete_compute_state(pipe, processor->shader);
   if (processor->sampler)
      pipe->delete_sampler_state(pipe, processor->sampler);
   pipe_resource_reference(&processor->target, NULL);
   processor->shader = processor->sampler = NULL;
}

HRESULT APIENTRY
CreateVideoProcessor(D3D10DDI_HDEVICE hDevice, const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *,
                     D3D11_1DDI_HVIDEOPROCESSOR hProcessor, D3D11_1DDI_HRTVIDEOPROCESSOR)
{
   VideoProcessor *processor = video_processor(hProcessor);
   memset(processor, 0, sizeof(*processor));
   Device *device = processor->device = CastDevice(hDevice);
   struct pipe_context *pipe = device->pipe;
   processor->colour = agx_video_legacy_colour(false, 0, 0, 0);
   processor->background[3] = 1.0f;
   for (VideoStream &stream : processor->streams) {
      stream.ycbcr = agx_video_legacy_colour(true, 0, 0, 0);
      stream.rgb = agx_video_legacy_colour(false, 0, 0, 0);
      stream.alpha = 1.0f;
   }
   struct dxbc_nir_error error = {};
   struct nir_shader *nir = dxbc_translate_tokens(agx_video_cs,
      pipe->screen->nir_options[MESA_SHADER_COMPUTE], &error);
   if (nir && dxbc_nir_move_constant_buffer(nir, 0, AGX_VIDEO_CB_SLOT)) {
      struct pipe_compute_state state = {};
      state.ir_type = PIPE_SHADER_IR_NIR;
      state.prog = nir;
      processor->shader = pipe->create_compute_state(pipe, &state);
   }
   struct pipe_sampler_state sampler = {};
   sampler.wrap_s = sampler.wrap_t = sampler.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   sampler.min_img_filter = sampler.mag_img_filter = PIPE_TEX_FILTER_LINEAR;
   sampler.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
   processor->sampler = pipe->create_sampler_state(pipe, &sampler);
   const HRESULT hr = processor->shader && processor->sampler ? S_OK : E_OUTOFMEMORY;
   UINT values[3] = {nir != NULL, error.opcode, error.offset};
   AgxD3d10WindowsDiagnostic(FAILED(hr) ? "reject-video-processor" : "measure-video-processor", hr,
                             values, 3u);
   if (FAILED(hr))
      video_processor_release(processor);
   return hr;
}

void APIENTRY
DestroyVideoProcessor(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor)
{
   video_processor_release(video_processor(hProcessor));
}

/* ----- state ----- */

void APIENTRY
SetOutputTargetRect(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, BOOL enable,
                    const RECT *rect)
{
   VideoProcessor *processor = video_processor(hProcessor);
   processor->has_target_rect = enable && rect;
   if (processor->has_target_rect)
      processor->target_rect = video_rect(rect);
}

void APIENTRY
SetOutputBackgroundColor(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, BOOL ycbcr,
                         const D3D11_1DDI_VIDEO_COLOR *colour)
{
   VideoProcessor *processor = video_processor(hProcessor);
   memcpy(processor->background, colour, sizeof(processor->background));
   processor->background_ycbcr = ycbcr != FALSE;
}

void APIENTRY
SetOutputColorSpace(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                    const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *space)
{
   video_processor(hProcessor)->colour = agx_video_legacy_colour(false, space->RGB_Range, 0, 0);
}

/* A colour space CheckVideoProcessorFormatConversion refuses keeps the
 * previous one and leaves a receipt. */
void
video_dxgi_colour(UINT space, bool ycbcr_allowed, struct agx_video_colour *ycbcr,
                  struct agx_video_colour *rgb)
{
   struct agx_video_colour colour;
   if (agx_video_dxgi_colour(space, &colour) && (ycbcr_allowed || colour.matrix == AGX_VIDEO_RGB)) {
      *(colour.matrix == AGX_VIDEO_RGB ? rgb : ycbcr) = colour;
      return;
   }
   UINT values[2] = {space, ycbcr_allowed};
   AgxD3d10WindowsDiagnostic("reject-video-processor-colour", E_NOTIMPL, values, 2u);
}

void APIENTRY
SetOutputColorSpace1(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                     D3DDDI_COLOR_SPACE_TYPE space)
{
   VideoProcessor *processor = video_processor(hProcessor);
   video_dxgi_colour((UINT)space, false, NULL, &processor->colour);
}

void APIENTRY
SetStreamColorSpace(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, UINT index,
                    const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *space)
{
   VideoStream *stream = video_stream(hProcessor, index);
   if (!stream)
      return;
   stream->ycbcr = agx_video_legacy_colour(true, 0, space->YCbCr_Matrix, space->Nominal_Range);
   stream->rgb = agx_video_legacy_colour(false, space->RGB_Range, 0, 0);
}

void APIENTRY
SetStreamColorSpace1(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, UINT index,
                     D3DDDI_COLOR_SPACE_TYPE space)
{
   VideoStream *stream = video_stream(hProcessor, index);
   if (stream)
      video_dxgi_colour((UINT)space, true, &stream->ycbcr, &stream->rgb);
}

void APIENTRY
SetStreamSourceRect(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, UINT index, BOOL enable,
                    const RECT *rect)
{
   VideoStream *stream = video_stream(hProcessor, index);
   if (!stream)
      return;
   stream->has_source = enable && rect;
   if (stream->has_source)
      stream->source = video_rect(rect);
}

void APIENTRY
SetStreamDestRect(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, UINT index, BOOL enable,
                  const RECT *rect)
{
   VideoStream *stream = video_stream(hProcessor, index);
   if (!stream)
      return;
   stream->has_dest = enable && rect;
   if (stream->has_dest)
      stream->dest = video_rect(rect);
}

void APIENTRY
SetStreamAlpha(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, UINT index, BOOL enable,
               FLOAT alpha)
{
   VideoStream *stream = video_stream(hProcessor, index);
   if (stream) {
      stream->blend = enable != FALSE;
      stream->alpha = alpha > 1.0f ? 1.0f : alpha > 0.0f ? alpha : 0.0f;
   }
}

void APIENTRY
SetStreamRotation(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOR hProcessor, UINT index, BOOL enable,
                  D3D11_1DDI_VIDEO_PROCESSOR_ROTATION rotation)
{
   VideoStream *stream = video_stream(hProcessor, index);
   if (stream)
      stream->rotation = enable ? (UINT)rotation & 3u : 0u;
}

/* ----- views ----- */

SIZE_T APIENTRY
CalcPrivateVideoProcessorInputViewSize(D3D10DDI_HDEVICE, const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *)
{
   return sizeof(VideoInputView);
}

SIZE_T APIENTRY
CalcPrivateVideoProcessorOutputViewSize(D3D10DDI_HDEVICE,
                                        const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *)
{
   return sizeof(VideoOutputView);
}

/* A format the caller may read or write, one level and one slice of a
 * texture of this device. */
const VideoFormat *
video_view_format(Device *device, Resource *resource, UINT level, UINT layer)
{
   const VideoFormat *format = resource ? video_format(resource->Format) : NULL;
   const AgxPlanar *planar = AgxD3d11Planar(resource);
   const struct pipe_resource *storage = !resource ? NULL :
      planar ? planar->plane[0].resource : resource->resource;
   return format && storage && resource->owner_device == device &&
          (storage->target == PIPE_TEXTURE_2D || storage->target == PIPE_TEXTURE_2D_ARRAY) &&
          storage->nr_samples <= 1 && level <= storage->last_level && layer < storage->array_size ?
          format : NULL;
}

/* The sampler views of an input view, renewed when a swap chain gave the
 * resource another storage. */
bool
video_input_views(Device *device, VideoInputView *view)
{
   AgxPlanar *planar = AgxD3d11Planar(view->resource);
   for (UINT p = 0; p < (planar ? 2u : 1u); ++p) {
      const Resource *source = planar ? &planar->plane[p] : view->resource;
      struct pipe_resource *storage = source->resource;
      if (!storage)
         return false;
      if (view->views[p] && view->views[p]->texture == storage)
         continue;
      if (view->views[p])
         pipe_sampler_view_reference(&view->views[p], NULL);
      static const enum pipe_format planes[2][2] = {{PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8G8_UNORM},
                                                    {PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R16G16_UNORM}};
      const enum pipe_format format = planar ? planes[planar->layout.element[0] - 1u][p] :
                                               util_format_linear(storage->format);
      struct pipe_sampler_view desc;
      u_sampler_view_default_template(&desc, storage, format);
      desc.target = PIPE_TEXTURE_2D;
      desc.u.tex.first_level = desc.u.tex.last_level = view->level;
      desc.u.tex.first_layer = desc.u.tex.last_layer = view->layer;
      view->views[p] = device->pipe->create_sampler_view(device->pipe, storage, &desc);
      if (!view->views[p])
         return false;
   }
   return true;
}

HRESULT APIENTRY
CreateVideoProcessorInputView(D3D10DDI_HDEVICE hDevice,
                              const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *args,
                              D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView,
                              D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW)
{
   Device *device = CastDevice(hDevice);
   VideoInputView *view = static_cast<VideoInputView *>(hView.pDrvPrivate);
   memset(view, 0, sizeof(*view));
   view->resource = CastResource(args->hDrvResource);
   view->level = args->MipSlice;
   view->layer = args->FirstArraySlice;
   view->format = video_view_format(device, view->resource, view->level, view->layer);
   if (!view->format || !view->format->input || args->FourCC || !video_input_views(device, view)) {
      for (UINT p = 0; p < 2; ++p)
         if (view->views[p])
            pipe_sampler_view_reference(&view->views[p], NULL);
      UINT values[4] = {view->resource ? (UINT)view->resource->Format : ~0u, args->FourCC,
                        args->MipSlice, args->FirstArraySlice};
      AgxD3d10WindowsDiagnostic("reject-video-processor-input", DXGI_ERROR_UNSUPPORTED, values, 4u);
      return DXGI_ERROR_UNSUPPORTED;
   }
   return S_OK;
}

void APIENTRY
DestroyVideoProcessorInputView(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView)
{
   VideoInputView *view = static_cast<VideoInputView *>(hView.pDrvPrivate);
   for (UINT p = 0; p < 2; ++p)
      if (view->views[p])
         pipe_sampler_view_reference(&view->views[p], NULL);
}

HRESULT APIENTRY
CreateVideoProcessorOutputView(D3D10DDI_HDEVICE hDevice,
                               const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *args,
                               D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView,
                               D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW)
{
   VideoOutputView *view = static_cast<VideoOutputView *>(hView.pDrvPrivate);
   memset(view, 0, sizeof(*view));
   view->resource = CastResource(args->hDrvResource);
   view->level = args->MipSlice;
   view->layer = args->FirstArraySlice;
   view->format = video_view_format(CastDevice(hDevice), view->resource, view->level, view->layer);
   if (view->format && view->format->output)
      return S_OK;
   UINT values[3] = {view->resource ? (UINT)view->resource->Format : ~0u, args->MipSlice,
                     args->FirstArraySlice};
   AgxD3d10WindowsDiagnostic("reject-video-processor-output", DXGI_ERROR_UNSUPPORTED, values, 3u);
   return DXGI_ERROR_UNSUPPORTED;
}

void APIENTRY
DestroyVideoProcessorOutputView(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW)
{
}

/* ----- the blit ----- */

/* The composition texture: as deep as the output, at least as large. */
bool
video_target(VideoProcessor *processor, enum pipe_format format, UINT width, UINT height)
{
   struct pipe_resource *current = processor->target;
   if (current && current->format == format && current->width0 >= width && current->height0 >= height)
      return true;
   struct pipe_screen *screen = processor->device->pipe->screen;
   struct pipe_resource templat = {};
   templat.target = PIPE_TEXTURE_2D;
   templat.format = format;
   templat.width0 = width;
   templat.height0 = (uint16_t)height;
   templat.depth0 = templat.array_size = 1;
   templat.usage = PIPE_USAGE_DEFAULT;
   templat.bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET | PIPE_BIND_SHADER_IMAGE;
   pipe_resource_reference(&processor->target, NULL);
   processor->target = screen->resource_create(screen, &templat);
   return processor->target != NULL;
}

/* One pass over `area` (output pixels). */
void
video_dispatch(struct pipe_context *pipe, struct agx_video_constants *constants,
               struct agx_video_rect area)
{
   constants->area[0] = area.left;
   constants->area[1] = area.top;
   constants->area[2] = area.right - area.left;
   constants->area[3] = area.bottom - area.top;
   struct pipe_constant_buffer cb = {};
   cb.user_buffer = constants;
   cb.buffer_size = sizeof(*constants);
   pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, AGX_VIDEO_CB_SLOT, &cb);
   struct pipe_grid_info info = {};
   info.work_dim = 3;
   info.block[0] = info.block[1] = 8;
   info.block[2] = 1;
   info.grid[0] = ((UINT)constants->area[2] + 7u) / 8u;
   info.grid[1] = ((UINT)constants->area[3] + 7u) / 8u;
   info.grid[2] = 1;
   pipe->launch_grid(pipe, &info);
   pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
}

HRESULT APIENTRY
VideoProcessorBlt(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                  D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOutput, UINT, UINT streamCount,
                  const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *streams)
{
   Device *device = CastDevice(hDevice);
   struct pipe_context *pipe = device->pipe;
   VideoProcessor *processor = video_processor(hProcessor);
   VideoOutputView *output = static_cast<VideoOutputView *>(hOutput.pDrvPrivate);
   struct pipe_resource *destination = output ? output->resource->resource : NULL;
   if (!processor || !processor->shader || !destination || (streamCount && !streams) ||
       streamCount > AGX_VIDEO_STREAMS) {
      UINT values[2] = {destination != NULL, streamCount};
      AgxD3d10WindowsDiagnostic("reject-video-processor-blt", E_OUTOFMEMORY, values, 2u);
      return E_OUTOFMEMORY;
   }
   struct agx_video_rect whole = {0, 0, (int32_t)u_minify(destination->width0, output->level),
                                  (int32_t)u_minify(destination->height0, output->level)};
   const struct agx_video_rect target = processor->has_target_rect ?
      agx_video_rect_clip(processor->target_rect, whole) : whole;
   if (agx_video_rect_empty(&target))
      return S_OK;
   const UINT width = (UINT)(target.right - target.left), height = (UINT)(target.bottom - target.top);
   const enum pipe_format format = output->format->bits == 10u ? PIPE_FORMAT_R10G10B10A2_UNORM :
                                                                PIPE_FORMAT_R8G8B8A8_UNORM;
   if (!video_target(processor, format, width, height)) {
      UINT values[2] = {width, height};
      AgxD3d10WindowsDiagnostic("reject-video-processor-blt", E_OUTOFMEMORY, values, 2u);
      return E_OUTOFMEMORY;
   }
   float range[2];
   agx_video_from_rgb(&processor->colour, output->format->bits, range);

   /* predication is for draws, dispatches and copies of the application */
   Query *predicate = device->pPredicate;
   if (predicate)
      pipe->render_condition(pipe, NULL, false, PIPE_RENDER_COND_WAIT);

   struct pipe_image_view image = {};
   image.resource = processor->target;
   image.format = format;
   image.access = image.shader_access = PIPE_IMAGE_ACCESS_READ_WRITE;
   pipe->bind_compute_state(pipe, processor->shader);
   pipe->bind_sampler_states(pipe, MESA_SHADER_COMPUTE, 0, 1, &processor->sampler);
   pipe->set_shader_images(pipe, MESA_SHADER_COMPUTE, 0, 1, 0, &image);

   /* the background where no opaque stream covers the target */
   bool covered = false;
   HRESULT hr = S_OK;
   for (UINT i = 0; i < streamCount && !covered; ++i) {
      const VideoInputView *input =
         static_cast<const VideoInputView *>(streams[i].hInputSurface.pDrvPrivate);
      const VideoStream &state = processor->streams[i];
      if (!streams[i].Enable || !input)
         continue;
      const struct agx_video_rect clipped =
         agx_video_rect_clip(state.has_dest ? state.dest : whole, target);
      float weights[2];
      covered = !agx_video_blend(state.blend, input->format->alpha, state.alpha, weights) &&
                !memcmp(&clipped, &target, sizeof(target));
      break; /* only the first stream can replace the background */
   }
   if (!covered) {
      struct agx_video_constants constants;
      memset(&constants, 0, sizeof(constants));
      float rgb[3] = {processor->background[0], processor->background[1], processor->background[2]};
      if (processor->background_ycbcr) {
         /* 8-bit code values over 255, BT.709 of the studio range */
         const struct agx_video_colour colour = agx_video_legacy_colour(true, 0, 1, 0);
         float m[3][4];
         agx_video_to_rgb(&colour, agx_video_unorm_depth(8, 0), m);
         for (UINT r = 0; r < 3; ++r)
            rgb[r] = m[r][0] * processor->background[0] + m[r][1] * processor->background[1] +
                     m[r][2] * processor->background[2] + m[r][3];
      }
      for (UINT r = 0; r < 3; ++r)
         constants.fill[r] = CLAMP(rgb[r], 0.0f, 1.0f) * range[0] + range[1];
      constants.fill[3] = 1.0f;
      constants.mode[0] = 1;
      constants.mode[2] = target.left;
      constants.mode[3] = target.top;
      video_dispatch(pipe, &constants, target);
   }

   UINT drawn = 0;
   for (UINT i = 0; i < streamCount && SUCCEEDED(hr); ++i) {
      VideoInputView *input = static_cast<VideoInputView *>(streams[i].hInputSurface.pDrvPrivate);
      const VideoStream &state = processor->streams[i];
      if (!streams[i].Enable || !input)
         continue;
      if (!video_input_views(device, input)) {
         hr = E_OUTOFMEMORY;
         break;
      }
      const struct pipe_resource *storage = input->views[0]->texture;
      const UINT source_width = u_minify(storage->width0, input->level);
      const UINT source_height = u_minify(storage->height0, input->level);
      struct agx_video_rect source = {0, 0, (int32_t)source_width, (int32_t)source_height};
      if (state.has_source)
         source = agx_video_rect_clip(state.source, source);
      const struct agx_video_rect dest = state.has_dest ? state.dest : whole;
      const struct agx_video_rect area = agx_video_rect_clip(dest, target);
      if (agx_video_rect_empty(&source) || agx_video_rect_empty(&dest) || agx_video_rect_empty(&area))
         continue;
      const struct agx_video_colour &colour = input->format->ycbcr ? state.ycbcr : state.rgb;
      struct agx_video_constants constants;
      memset(&constants, 0, sizeof(constants));
      agx_video_sampling(&constants, source, dest, state.rotation, source_width, source_height,
                         input->format->ycbcr, colour.top_left);
      agx_video_to_rgb(&colour, agx_video_unorm_depth(input->format->bits, input->format->padding),
                       constants.to_rgb);
      constants.scale_chroma[3] =
         agx_video_primaries(colour.wide, processor->colour.wide, constants.primaries) ? 1.0f : 0.0f;
      constants.output[0] = range[0];
      constants.output[1] = range[1];
      constants.mode[1] = agx_video_blend(state.blend, input->format->alpha, state.alpha, &constants.output[2]);
      constants.mode[2] = target.left;
      constants.mode[3] = target.top;
      struct pipe_sampler_view *views[2] = {input->views[0],
                                            input->views[1] ? input->views[1] : input->views[0]};
      pipe->set_sampler_views(pipe, MESA_SHADER_COMPUTE, 0, 2, 0, views);
      video_dispatch(pipe, &constants, area);
      ++drawn;
   }
   pipe->set_constant_buffer(pipe, MESA_SHADER_COMPUTE, AGX_VIDEO_CB_SLOT, NULL);
   AgxD3d11RestoreCompute(device);
   if (predicate)
      pipe->render_condition(pipe, predicate->handle, device->PredicateValue ? true : false,
                             (predicate->Flags & D3D10DDI_QUERY_MISCFLAG_PREDICATEHINT) ?
                             PIPE_RENDER_COND_NO_WAIT : PIPE_RENDER_COND_WAIT);
   if (SUCCEEDED(hr)) {
      struct pipe_blit_info info = {};
      info.src.resource = processor->target;
      info.src.format = format;
      info.dst.resource = destination;
      info.dst.format = util_format_linear(destination->format);
      info.dst.level = output->level;
      info.dst.box.x = target.left;
      info.dst.box.y = target.top;
      info.dst.box.z = (int)output->layer;
      info.src.box.width = info.dst.box.width = (int)width;
      info.src.box.height = info.dst.box.height = (int)height;
      info.src.box.depth = info.dst.box.depth = 1;
      info.mask = PIPE_MASK_RGBA;
      info.filter = PIPE_TEX_FILTER_NEAREST;
      pipe->blit(pipe, &info);
      pipe->flush(pipe, NULL, 0);
      hr = AgxD3d10WindowsFlushStatus(device->windows);
   }
   static volatile LONG count;
   UINT values[7] = {streamCount, drawn, width, height, (UINT)output->format->format, !covered, (UINT)hr};
   AgxD3d11Receipt(&count, FAILED(hr) ? "reject-video-processor-blt" : "measure-video-processor-blt", values, 7u);
   return hr;
}

} /* namespace */

bool
AgxD3d11VideoProcessorEnabled(void)
{
   return AgxD3d11SwitchOn("APPLE_AGX_D3D11_VIDEO_PROCESSOR");
}

UINT
AgxD3d11VideoFormatSupport(DXGI_FORMAT format)
{
   const VideoFormat *video = AgxD3d11VideoProcessorEnabled() ? video_format(format) : NULL;
   return !video ? 0u : (video->input ? D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT : 0u) |
                        (video->output ? D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT : 0u);
}

void
AgxD3d11VideoProcessorFill(D3DWDDM2_0DDI_VIDEODEVICEFUNCS *f)
{
   f->pfnCalcPrivateVideoProcessorEnumSize = CalcPrivateVideoProcessorEnumSize;
   f->pfnCreateVideoProcessorEnum = CreateVideoProcessorEnum;
   f->pfnDestroyVideoProcessorEnum = DestroyVideoProcessorEnum;
   f->pfnCheckVideoProcessorFormat = CheckVideoProcessorFormat;
   f->pfnCheckVideoProcessorFormatConversion = CheckVideoProcessorFormatConversion;
   f->pfnGetVideoProcessorCaps = GetVideoProcessorCaps;
   f->pfnGetVideoProcessorRateConversionCaps = GetVideoProcessorRateConversionCaps;
   f->pfnCalcPrivateVideoProcessorSize = CalcPrivateVideoProcessorSize;
   f->pfnCreateVideoProcessor = CreateVideoProcessor;
   f->pfnDestroyVideoProcessor = DestroyVideoProcessor;
   f->pfnVideoProcessorSetOutputTargetRect = SetOutputTargetRect;
   f->pfnVideoProcessorSetOutputBackgroundColor = SetOutputBackgroundColor;
   f->pfnVideoProcessorSetOutputColorSpace = SetOutputColorSpace;
   f->pfnVideoProcessorSetOutputColorSpace1 = SetOutputColorSpace1;
   f->pfnVideoProcessorSetStreamColorSpace = SetStreamColorSpace;
   f->pfnVideoProcessorSetStreamColorSpace1 = SetStreamColorSpace1;
   f->pfnVideoProcessorSetStreamSourceRect = SetStreamSourceRect;
   f->pfnVideoProcessorSetStreamDestRect = SetStreamDestRect;
   f->pfnVideoProcessorSetStreamAlpha = SetStreamAlpha;
   f->pfnVideoProcessorSetStreamRotation = SetStreamRotation;
   f->pfnVideoProcessorBlt = VideoProcessorBlt;
   f->pfnCalcPrivateVideoProcessorInputViewSize = CalcPrivateVideoProcessorInputViewSize;
   f->pfnCreateVideoProcessorInputView = CreateVideoProcessorInputView;
   f->pfnDestroyVideoProcessorInputView = DestroyVideoProcessorInputView;
   f->pfnCalcPrivateVideoProcessorOutputViewSize = CalcPrivateVideoProcessorOutputViewSize;
   f->pfnCreateVideoProcessorOutputView = CreateVideoProcessorOutputView;
   f->pfnDestroyVideoProcessorOutputView = DestroyVideoProcessorOutputView;
}
