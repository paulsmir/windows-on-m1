// The probe steps GSLAYER2, GSLAYER, GSLAYERM, GSLAYERX, GSLAYERP, GSLAYERD and D16READ: one render of several layers, the layer
// chosen by a geometry shader. Build lines: agx_d3d12_probe_layers.build.txt; every entry point as DXIL and as DXBC.
cbuffer Root : register(b0) { uint4 g; }; // layers, width, height, 0

struct Corner { float2 at : AT; uint inst : INST; };
Corner vs_corner(uint id : SV_VertexID, uint inst : SV_InstanceID)
{
    Corner o;
    o.at = float2(id == 1 || id == 3 || id == 4, id == 2 || id == 4 || id == 5);
    o.inst = inst;
    return o;
}
// every layer has a rectangle of its own size, on pixel boundaries: x < 4 + 4 * (layer % (w / 4 - 1)), y likewise
float4 place(float2 at, uint layer, float z)
{
    const float2 size = 4 + 4 * (layer % (g.yz / 4 - 1));
    return float4(at.x * 2 * size.x / g.y - 1, 1 - at.y * 2 * size.y / g.z, z, 1);
}
// four components each, so that no value shares a register with the layer
struct Layered { float4 pos : SV_Position; nointerpolation uint4 user : INST; uint layer : SV_RenderTargetArrayIndex; };
void emit(triangle Corner i[3], inout TriangleStream<Layered> stream, uint layer, float z)
{
    for (uint v = 0; v < 3; ++v) {
        Layered o;
        o.pos = place(i[v].at, layer, z);
        o.user = uint4(layer, i[v].inst, 0, 0);
        o.layer = layer;
        stream.Append(o);
    }
    stream.RestartStrip();
}
[maxvertexcount(3)] // one instance, one layer
void gs_select(triangle Corner i[3], inout TriangleStream<Layered> stream) { emit(i, stream, (i[0].inst * 5 + 1) % g.x, 0.5); }
[maxvertexcount(18)] // every triangle into all six layers, as cube shadow maps are drawn
void gs_all(triangle Corner i[3], inout TriangleStream<Layered> stream)
{
    for (uint layer = 0; layer < 6; ++layer) emit(i, stream, layer, 0.5);
}
[maxvertexcount(18)] // layer n receives the instances 0..n, each at its own depth
void gs_depth(triangle Corner i[3], inout TriangleStream<Layered> stream)
{
    for (uint layer = i[0].inst; layer < 6; ++layer) emit(i, stream, layer, ((i[0].inst * 3 + layer) % 7 + 1) / 16.0);
}
uint4 color(Layered i)
{
    return uint4(i.user.x & 255, i.layer >> 8 | 0x40, ((uint)i.pos.x + 3 * (uint)i.pos.y + 7 * i.user.y) & 255, 0xAA);
}
uint4 ps_uint(Layered i) : SV_Target { return color(i); }
float4 ps_unorm(Layered i) : SV_Target { return color(i) / 255.0; }

float4 vs_whole(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3.0 : -1.0, id == 1 ? 3.0 : -1.0, 0, 1); }
float ps_d16(float4 p : SV_Position) : SV_Depth { return (((uint)p.y * 40 + (uint)p.x) * 61 + 7 + 3001 * g.x) % 65536 / 65535.0; }

TextureCube<float> cube : register(t0);
SamplerState nearest : register(s0);
SamplerComparisonState less_equal : register(s1);
RWByteAddressBuffer words : register(u0);
[numthreads(8, 8, 6)] // every texel of every face by its direction: the depth, and whether 0.3 passes less-equal
void cs_cube(uint3 id : SV_DispatchThreadID)
{
    const float2 p = (2 * id.xy + 1) / (float2)g.yz - 1;
    const float3 dir = id.z == 0 ? float3(1, -p.y, -p.x) : id.z == 1 ? float3(-1, -p.y, p.x) : id.z == 2 ? float3(p.x, 1, p.y)
                     : id.z == 3 ? float3(p.x, -1, -p.y) : id.z == 4 ? float3(p.x, -p.y, 1) : float3(-p.x, -p.y, -1);
    words.Store2(((id.z * g.z + id.y) * g.y + id.x) * 8,
                 uint2(asuint(cube.SampleLevel(nearest, dir, 0)), asuint(cube.SampleCmpLevelZero(less_equal, dir, 0.3))));
}
