// D3D12 GATHER / MSARRAY / CENTROID: the AGX instruction fields whose largest
// values a signed (MSVC ABI) enum bit-field cannot hold: gather component,
// 2D MS array dimension, centroid interpolation.
// fxc /O3, /Vn g_agx_d3d12_probe_msabi_<entry> -> agx_d3d12_probe_msabi_<entry>.h
//   /T cs_5_0 /E cs_gather, cs_msarray    /T vs_5_0 /E vs_full, vs_edge    /T ps_5_0 /E ps_sample, ps_edge
RWStructuredBuffer<float4> o : register(u0);
cbuffer constants : register(b0) { int2 moved; float reference; uint slice; };

Texture2D<float4> colors : register(t0);
Texture2D<float> depths : register(t1);
SamplerState point_clamp : register(s0);
SamplerComparisonState less_equal : register(s1);

[numthreads(1, 1, 1)]
void cs_gather()
{
    const float2 uv = 0.5; // the footprint of a 4x4 texture is texels 1..2
    o[0] = colors.GatherRed(point_clamp, uv);
    o[1] = colors.GatherGreen(point_clamp, uv);
    o[2] = colors.GatherBlue(point_clamp, uv);
    o[3] = colors.GatherAlpha(point_clamp, uv);
    o[4] = colors.GatherRed(point_clamp, uv, int2(1, -1));
    o[5] = colors.GatherGreen(point_clamp, uv, int2(1, -1));
    o[6] = colors.GatherBlue(point_clamp, uv, int2(1, -1));
    o[7] = colors.GatherAlpha(point_clamp, uv, int2(1, -1));
    o[8] = colors.GatherRed(point_clamp, uv, moved);
    o[9] = colors.GatherGreen(point_clamp, uv, moved);
    o[10] = colors.GatherBlue(point_clamp, uv, moved);
    o[11] = colors.GatherAlpha(point_clamp, uv, moved);
    o[12] = colors.GatherRed(point_clamp, uv, int2(-1, -1), int2(1, -1), int2(1, 1), int2(-1, 1));
    o[13] = colors.GatherGreen(point_clamp, uv, int2(-1, -1), int2(1, -1), int2(1, 1), int2(-1, 1));
    o[14] = colors.GatherBlue(point_clamp, uv, int2(-1, -1), int2(1, -1), int2(1, 1), int2(-1, 1));
    o[15] = colors.GatherAlpha(point_clamp, uv, int2(-1, -1), int2(1, -1), int2(1, 1), int2(-1, 1));
    o[16] = depths.GatherCmp(less_equal, uv, reference);
    o[17] = depths.GatherCmp(less_equal, uv, reference, int2(1, -1));
    o[18] = depths.GatherCmp(less_equal, uv, reference, moved);
}

Texture2DMSArray<float4> layers : register(t0);

[numthreads(8, 8, 2)]
void cs_msarray(uint3 id : SV_DispatchThreadID)
{
    uint width, height, elements, samples;
    layers.GetDimensions(width, height, elements, samples);
    if (!any(id)) o[0] = float4(width, height, elements, samples);
    for (uint s = 0; s < 4; ++s)
        o[1 + ((id.z * 8 + id.y) * 8 + id.x) * 4 + s] = layers.Load(id, s);
}

float4 vs_full(uint v : SV_VertexID) : SV_Position
{
    return float4(v == 1 ? 3 : -1, v == 2 ? -3 : 1, 0, 1);
}

float4 ps_sample(float4 position : SV_Position, uint s : SV_SampleIndex) : SV_Target
{
    return float4(floor(position.xy), slice, s + 1);
}

// covers x < 4.3 pixels of an 8 pixel wide target; both inputs are the x of the place they are evaluated at
struct Edge { float4 position : SV_Position; centroid float inside : INSIDE; float centre : CENTRE; };

Edge vs_edge(uint v : SV_VertexID)
{
    const float x = v == 0 ? -3.0 : 0.075, y = v == 0 ? 0.0 : v == 1 ? 2.0 : -2.0;
    Edge e;
    e.position = float4(x, y, 0, 1);
    e.inside = e.centre = (x + 1) * 4;
    return e;
}

float4 ps_edge(Edge e) : SV_Target
{
    return float4(e.inside, e.centre, 0, 1);
}
