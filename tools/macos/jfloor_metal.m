// Metal twin of the D3D12 JFLOOR probe step (drivers/apple-agx/windows/icd/agx_d3d12_probe_jfloor.h; architect
// 2026-11-26, GPU line ROW1-WORK-DEFICIT.md): the job floor, i.e. the fixed GPU cost of one job by job kind.
// Same shapes, same N = 64 jobs per shape, one job = one MTLCommandBuffer with one encoder, all N committed back to
// back with no CPU wait between them:
//   D1   one 1-thread dispatch (kernel stores one word), serial compute encoder
//   D2N  two such dispatches in a concurrent encoder, no barrier
//   D2B  two such dispatches in a concurrent encoder, memoryBarrierWithScope:buffers between
//   R1   one 4-vertex strip draw into a 64x64 RGBA8 target (load / store, no clear)
//   R1B  the same with a buffer memory barrier (fragment -> vertex) before the draw
//   EI   one indirect draw (drawPrimitives:indirectBuffer:, arguments {4,1,0,0} written by the CPU). Metal has no
//        counted indirect draw in a render encoder; D3D12's EI is counted (max 2, count 1)
//   EIB  the same with the barrier before it
//   L1K/L2K/L4K/L8K (v2, 2026-11-27) render ladder: one job = one instanced 4-vertex strip draw, m = 1024..8192
//        full-target quads, additive blend (every layer shaded); JFLOOR_LADDER = least-squares intercept of
//        period(m) over the rungs above 2x the R1 period = the fixed per-render-job GPU cost. Same rule as the D3D12
//        probe, so the two intercepts subtract directly.
// P6 hold: 1 s of W56 filler command buffers (the CLKTWIN kernel, R = 10000; two in flight) before each shape and one
// filler committed behind the timed N, as clktwin_metal.m.
// Per shape (median over the N jobs, the first two excluded), microseconds of MTLCommandBuffer GPU time (host clock):
//   period   GPUEndTime(i) - GPUEndTime(i-1)   throughput cost of one job (compare with the D3D12 firmware period)
//   span     GPUEndTime - GPUStartTime of a second, serial pass (commit + wait per job): one job alone on the GPU
//   gap      GPUStartTime(i) - GPUEndTime(i-1)
//   submit   CPU time of the commit loop per job; period <= submit -> SUBMIT_BOUND
// Output: JFLOOR_SHAPE lines in the D3D12 probe's format (ta_us / pre_us print -1), then
// METAL_JFLOOR: PASS|FAIL. tools/agx_jfloor_compare.py takes both outputs.
// Build (host Mac or the J313, Xcode command-line tools' clang; no download, no Metal compiler binary: the MSL is
// compiled at run time by Metal.framework):
//   clang -fobjc-arc -O2 -mmacosx-version-min=13.0 -framework Metal -framework Foundation jfloor_metal.m -o jfloor_metal
// Run on the J313 (macOS, under hv_control v4c or bare): ./jfloor_metal > jfloor-metal.txt
//   while it runs: sudo powermetrics --samplers gpu_power -i 250 -n 60 > jfloor-pm.txt  (expect ~1278 MHz active)
// JFLOOR_QUICK=1: N = 8, 0.1 s hold (self-test only, not a measurement).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdlib.h>
#include <string.h>

static NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
  "kernel void floor1(device uint *o [[buffer(0)]], uint id [[thread_position_in_grid]]) { o[0] = id + 1u; }\n"
  "kernel void sweep(device uint *o [[buffer(0)]], uint id [[thread_position_in_grid]]) { o[id & 16383u] = id + 1u; }\n"
  "struct P { uint R; float a; float b; };\n"
  "[[max_total_threads_per_threadgroup(1024)]] kernel void filler(device uint *o [[buffer(0)]], constant P &p [[buffer(1)]],\n"
  "  uint id [[thread_position_in_grid]]) {\n"
  "  float t = (float)id; float x0 = 1.0f + t * 1e-7f, x1 = 1.0f + t * 2e-7f, x2 = 1.0f + t * 3e-7f, x3 = 1.0f + t * 4e-7f;\n"
  "  for (uint i = 0; i < p.R; ++i) { for (uint u = 0; u < 8; ++u) {\n"
  "    x0 = fma(x0, p.a, p.b); x1 = fma(x1, p.a, p.b); x2 = fma(x2, p.a, p.b); x3 = fma(x3, p.a, p.b); } }\n"
  "  o[id] = as_type<uint>(x0 + x1 + x2 + x3); }\n"
  "struct V { float2 pos [[attribute(0)]]; float4 col [[attribute(1)]]; };\n"
  "struct O { float4 pos [[position]]; float4 col; };\n"
  "vertex O vs(V v [[stage_in]]) { O o; o.pos = float4(v.pos, 0.0, 1.0); o.col = v.col; return o; }\n"
  "fragment float4 ps(O i [[stage_in]]) { return i.col; }\n";

#define SHAPES 15
#define LADDER0 7
#define LADDER_N 4
#define SWEEP0 11
#define SWEEP_N 4
#define SWEEP_THREADS 1048576u
static const char *names[SHAPES] = {"D1", "D2N", "D2B", "R1", "R1B", "EI", "EIB", "L1K", "L2K", "L4K", "L8K",
                                    "GS1024", "GS256", "GS64", "GS32"};
static const unsigned ladder[LADDER_N] = {1024u, 2048u, 4096u, 8192u};
static const unsigned sweep_local[SWEEP_N] = {1024u, 256u, 64u, 32u};

static int cmpd(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}
static void stats(double *v, unsigned n, double out[3]) {
  out[0] = out[1] = out[2] = -1.0;
  if (!n) return;
  qsort(v, n, sizeof(*v), cmpd);
  out[0] = v[n / 2]; out[1] = v[n / 10]; out[2] = v[(n * 9) / 10];
}

int main(void) { @autoreleasepool {
  const int quick = getenv("JFLOOR_QUICK") != NULL;
  const unsigned N = quick ? 8u : 64u;
  const double hold_s = quick ? 0.1 : 1.0;
  id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
  if (!dev) { printf("METAL_JFLOOR: FAIL no device\n"); return 1; }
  NSError *err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&err];
  if (!lib) { printf("METAL_JFLOOR: FAIL compile %s\n", err.localizedDescription.UTF8String); return 1; }
  id<MTLComputePipelineState> k1 = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"floor1"] error:&err];
  id<MTLComputePipelineState> ks = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"sweep"] error:&err];
  id<MTLComputePipelineState> kf = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"filler"] error:&err];
  MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
  MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
  vd.attributes[0].format = MTLVertexFormatFloat2; vd.attributes[0].offset = 0; vd.attributes[0].bufferIndex = 0;
  vd.attributes[1].format = MTLVertexFormatFloat4; vd.attributes[1].offset = 8; vd.attributes[1].bufferIndex = 0;
  vd.layouts[0].stride = 24;
  rd.vertexFunction = [lib newFunctionWithName:@"vs"]; rd.fragmentFunction = [lib newFunctionWithName:@"ps"];
  rd.vertexDescriptor = vd; rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
  id<MTLRenderPipelineState> rp = [dev newRenderPipelineStateWithDescriptor:rd error:&err];
  rd.colorAttachments[0].blendingEnabled = YES;
  rd.colorAttachments[0].sourceRGBBlendFactor = rd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
  rd.colorAttachments[0].destinationRGBBlendFactor = rd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
  id<MTLRenderPipelineState> ap = [dev newRenderPipelineStateWithDescriptor:rd error:&err];
  if (!k1 || !ks || !kf || !rp || !ap) { printf("METAL_JFLOOR: FAIL pipeline %s\n", err.localizedDescription.UTF8String); return 1; }
  id<MTLCommandQueue> q = [dev newCommandQueueWithMaxCommandBufferCount:256];
  id<MTLBuffer> uav = [dev newBufferWithLength:65536 options:MTLResourceStorageModePrivate];
  id<MTLBuffer> fout = [dev newBufferWithLength:(56u * 1024u * 4u) options:MTLResourceStorageModePrivate];
  const float verts[4][6] = {{-1, -1, 0, 1, 0, 1}, {-1, 1, 0, 1, 0, 1}, {1, -1, 0, 1, 0, 1}, {1, 1, 0, 1, 0, 1}};
  id<MTLBuffer> vb = [dev newBufferWithBytes:verts length:sizeof(verts) options:MTLResourceStorageModeShared];
  const MTLDrawPrimitivesIndirectArguments ia = {4, 1, 0, 0};
  id<MTLBuffer> args = [dev newBufferWithBytes:&ia length:sizeof(ia) options:MTLResourceStorageModeShared];
  MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                 width:64 height:64 mipmapped:NO];
  td.usage = MTLTextureUsageRenderTarget; td.storageMode = MTLStorageModePrivate;
  id<MTLTexture> rt = [dev newTextureWithDescriptor:td];
  struct { unsigned R; float a, b; } fp = {10000u, 0.999f, 0.001f};
  printf("JFLOOR metal device=%s N=%u shapes=%d%s\n", dev.name.UTF8String, N, SHAPES, quick ? " QUICK (not a measurement)" : "");
  id<MTLCommandBuffer> (^filler)(void) = ^{
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
    [c setComputePipelineState:kf]; [c setBuffer:fout offset:0 atIndex:0]; [c setBytes:&fp length:sizeof(fp) atIndex:1];
    [c dispatchThreadgroups:MTLSizeMake(56, 1, 1) threadsPerThreadgroup:MTLSizeMake(1024, 1, 1)];
    [c endEncoding]; [cb commit]; return cb; };
  unsigned complete = 0;
  double rung_period[LADDER_N] = {-1, -1, -1, -1}, r1_period = -1, sweep_span[SWEEP_N] = {-1, -1, -1, -1};
  for (int s = 0; s < SHAPES; ++s) {
    id<MTLCommandBuffer> (^encode)(void) = ^{
        id<MTLCommandBuffer> cb = [q commandBuffer];
        if (s >= SWEEP0) {
          id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
          const unsigned l = sweep_local[s - SWEEP0];
          [c setComputePipelineState:ks]; [c setBuffer:uav offset:0 atIndex:0];
          [c dispatchThreadgroups:MTLSizeMake(SWEEP_THREADS / l, 1, 1) threadsPerThreadgroup:MTLSizeMake(l, 1, 1)];
          [c endEncoding];
        } else if (s <= 2) {
          id<MTLComputeCommandEncoder> c = s == 0 ? [cb computeCommandEncoder]
                                                  : [cb computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent];
          [c setComputePipelineState:k1]; [c setBuffer:uav offset:0 atIndex:0];
          [c dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
          if (s >= 1) {
            if (s == 2) [c memoryBarrierWithScope:MTLBarrierScopeBuffers];
            [c dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
          }
          [c endEncoding];
        } else {
          MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
          pd.colorAttachments[0].texture = rt; pd.colorAttachments[0].loadAction = MTLLoadActionLoad;
          pd.colorAttachments[0].storeAction = MTLStoreActionStore;
          id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pd];
          if (s == 4 || s == 6)
            [r memoryBarrierWithScope:MTLBarrierScopeBuffers afterStages:MTLRenderStageFragment beforeStages:MTLRenderStageVertex];
          [r setRenderPipelineState:s >= LADDER0 ? ap : rp]; [r setVertexBuffer:vb offset:0 atIndex:0];
          if (s >= LADDER0)
            [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4 instanceCount:ladder[s - LADDER0]];
          else if (s <= 4) [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
          else [r drawPrimitives:MTLPrimitiveTypeTriangleStrip indirectBuffer:args indirectBufferOffset:0];
          [r endEncoding];
        }
        return cb; };
    NSMutableArray<id<MTLCommandBuffer>> *cbs = [NSMutableArray arrayWithCapacity:N];
    for (unsigned i = 0; i < N; ++i) [cbs addObject:encode()];
    // P6 hold: fillers, two in flight
    id<MTLCommandBuffer> inflight[2] = {nil, nil};
    unsigned fill = 0;
    NSDate *t0 = [NSDate date];
    while (-[t0 timeIntervalSinceNow] < hold_s) {
      if (inflight[fill]) [inflight[fill] waitUntilCompleted];
      inflight[fill] = filler(); fill ^= 1u;
    }
    if (inflight[fill]) [inflight[fill] waitUntilCompleted];
    NSDate *c0 = [NSDate date];
    for (unsigned i = 0; i < N; ++i) [cbs[i] commit];
    const double submit_us = -[c0 timeIntervalSinceNow] * 1e6 / (double)N;
    inflight[fill] = filler(); fill ^= 1u;
    [cbs[N - 1] waitUntilCompleted];
    double v[64], period[3], span[3], gap[3];
    unsigned n = 0, k = 0, bad = 0;
    for (unsigned i = 0; i < N; ++i) if (cbs[i].status == MTLCommandBufferStatusCompleted && cbs[i].GPUEndTime > 0) ++n; else ++bad;
    k = 0; for (unsigned i = 2; i < N; ++i) if (cbs[i].GPUEndTime > cbs[i - 1].GPUEndTime) v[k++] = (cbs[i].GPUEndTime - cbs[i - 1].GPUEndTime) * 1e6;
    stats(v, k, period);
    /* span: a second, serial pass (commit, wait) so GPUStartTime does not overlap the previous command buffer
     * (back to back, Metal pipelines command buffers and GPUStartTime can precede the previous GPUEndTime) */
    k = 0;
    for (unsigned i = 0; i < N; ++i) {
      id<MTLCommandBuffer> cb = encode();
      [cb commit]; [cb waitUntilCompleted];
      if (i >= 2 && cb.status == MTLCommandBufferStatusCompleted && cb.GPUEndTime > cb.GPUStartTime)
        v[k++] = (cb.GPUEndTime - cb.GPUStartTime) * 1e6;
      else if (cb.status != MTLCommandBufferStatusCompleted) ++bad;
    }
    stats(v, k, span);
    k = 0; for (unsigned i = 2; i < N; ++i) if (cbs[i].GPUStartTime >= cbs[i - 1].GPUEndTime) v[k++] = (cbs[i].GPUStartTime - cbs[i - 1].GPUEndTime) * 1e6;
    stats(v, k, gap);
    printf("JFLOOR_SHAPE %s n %u period_us %.2f p10 %.2f p90 %.2f span_us %.2f gap_us %.2f ta_us -1.00 pre_us -1.00 "
           "submit_us %.2f lost %u%s\n", names[s], n, period[0], period[1], period[2], span[0], gap[0], submit_us, bad,
           period[0] >= 0.0 && period[0] <= submit_us ? " SUBMIT_BOUND" : "");
    if (s == 3) r1_period = period[0];
    if (s >= LADDER0 && s < SWEEP0) rung_period[s - LADDER0] = period[0];
    if (s >= SWEEP0) sweep_span[s - SWEEP0] = span[0];
    if (n + 2u >= N && !bad) ++complete;
    if (inflight[0]) [inflight[0] waitUntilCompleted];
    if (inflight[1]) [inflight[1] waitUntilCompleted];
  }
  {
    double sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0, a = -1, b = -1, r2 = -1;
    unsigned v = 0;
    for (int r = 0; r < LADDER_N; ++r) {
      const double x = ladder[r] / 1000.0, y = rung_period[r];
      if (y <= 0 || r1_period <= 0 || y <= 2.0 * r1_period) continue;
      sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y; ++v;
    }
    if (v >= 2 && v * sxx - sx * sx > 0) {
      const double vy = v * syy - sy * sy;
      b = (v * sxy - sx * sy) / (v * sxx - sx * sx); a = (sy - b * sx) / v;
      r2 = vy > 0 ? (v * sxy - sx * sy) * (v * sxy - sx * sy) / ((v * sxx - sx * sx) * vy) : 1.0;
    }
    printf("JFLOOR_LADDER rungs %u intercept_us %.2f slope_us_per_kinst %.3f r2 %.4f r1_period_us %.2f\n", v, a, b, r2, r1_period);
  }
  {
    double sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0, a = -1, b = -1, r2 = -1;
    unsigned v = 0;
    for (int g = 0; g < SWEEP_N; ++g) {
      const double x = (double)(SWEEP_THREADS / sweep_local[g]), y = sweep_span[g];
      if (y <= 0) continue;
      sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y; ++v;
    }
    if (v >= 2 && v * sxx - sx * sx > 0) {
      const double vy = v * syy - sy * sy;
      b = (v * sxy - sx * sy) / (v * sxx - sx * sx); a = (sy - b * sx) / v;
      r2 = vy > 0 ? (v * sxy - sx * sy) * (v * sxy - sx * sy) / ((v * sxx - sx * sx) * vy) : 1.0;
    }
    printf("JFLOOR_SWEEP points %u per_group_ns %.3f intercept_us %.2f r2 %.4f threads %u\n", v, b * 1000.0, a, r2, SWEEP_THREADS);
  }
  printf("METAL_JFLOOR: %s shapes_complete=%u/%d\n", complete == SHAPES ? "PASS" : "FAIL", complete, SHAPES);
  return complete == SHAPES ? 0 : 1;
} }
