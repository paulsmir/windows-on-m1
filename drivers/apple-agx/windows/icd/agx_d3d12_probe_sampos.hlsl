// The SAMPOS probe steps (agx_d3d12_probe_sampos.h): programmable sample positions and the modes of
// ResolveSubresourceRegion. Each entry point is compiled twice, DXIL (dxc, 6_0) and DXBC (fxc, 5_1); the build lines
// are in agx_d3d12_probe_sampos.build.txt.
cbuffer Root : register(b0) { uint4 g; };

// SPCOVER: instance i is pixel (i % 16, i / 16) of a 16x16 target. Its quad covers of this pixel the columns 0..x and
// the rows 0..y of the 16x16 grid of sample positions, with edges half way between two positions.
float4 vs_cells(uint id : SV_VertexID, uint i : SV_InstanceID) : SV_Position
{
    const float2 pixel = float2(i & 15, i >> 4);
    const uint right = (id == 1 || id == 3 || id == 4) ? 1 : 0, down = (id == 2 || id == 4 || id == 5) ? 1 : 0;
    const float2 at = pixel - 1.0 / 32.0 + float2(right, down) * (pixel + 1.0) / 16.0;
    return float4(at.x / 8.0 - 1.0, 1.0 - at.y / 8.0, 0, 1);
}
uint4 ps_word() : SV_Target { return g; }

// SPDEPTH: z = 1/4 + x/64 + y/128, x and y in pixels of a 16x16 viewport
float4 vs_slope(uint id : SV_VertexID) : SV_Position
{
    const float2 at = float2(id == 1 ? 32 : 0, id == 2 ? 32 : 0);
    return float4(at.x / 8.0 - 1.0, 1.0 - at.y / 8.0, 0.25 + at.x / 64.0 + at.y / 128.0, 1);
}

// RRMODE, RRMODEZS: another value for every pixel and sample; g.x is the sample that the pipeline's sample mask selects
uint value(float4 p)
{
    uint h = ((uint)p.x * 64 + (uint)p.y) * 4 + g.x + 1;
    h *= 0x9E3779B1u; h ^= h >> 15; h *= 0x85EBCA77u;
    return h ^ (h >> 13);
}
uint ps_uint(float4 p : SV_Position) : SV_Target { return value(p); }
int ps_sint(float4 p : SV_Position) : SV_Target { return asint(value(p)); }
float ps_float(float4 p : SV_Position) : SV_Target { return (float)(asint(value(p) >> 8) - 8388608); } // fxc: a hexadecimal literal is unsigned
float ps_depth(float4 p : SV_Position) : SV_Depth { return (float)(value(p) >> 16) / 65536.0; }
struct DepthStencil { float depth : SV_Depth; uint ref : SV_StencilRef; };
DepthStencil ps_zs(float4 p : SV_Position)
{
    const uint h = value(p);
    DepthStencil o;
    o.depth = (float)(h >> 16) / 65536.0;
    o.ref = h & 255;
    return o;
}
float4 vs_all(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3.0 : -1.0, id == 1 ? 3.0 : -1.0, 0, 1); }

// one word per sample: g.x samples of a 16x16 texture
Texture2DMS<uint4> words : register(t0);
Texture2DMS<float> depths : register(t0);
RWByteAddressBuffer o : register(u0);
[numthreads(16, 16, 1)]
void cs_words(uint3 id : SV_DispatchThreadID)
{
    for (uint s = 0; s < g.x; ++s) o.Store((s * 256 + id.y * 16 + id.x) * 4, words.Load(int2(id.xy), s).x);
}
[numthreads(16, 16, 1)]
void cs_depths(uint3 id : SV_DispatchThreadID)
{
    for (uint s = 0; s < g.x; ++s) o.Store((s * 256 + id.y * 16 + id.x) * 4, asuint(depths.Load(int2(id.xy), s)));
}
