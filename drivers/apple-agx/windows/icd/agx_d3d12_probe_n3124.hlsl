// The N3124 probe steps (functions new in driver package 3124). One file, many entry points; the build line of each is
// in agx_d3d12_probe_n3124.build.txt. The graphics entry points are compiled twice: DXIL (dxc, 6_0) and DXBC (fxc, 5_1).
cbuffer Root : register(b0) { uint4 g; };

// a quad of 6 vertices over pixels x 0..11, y 4..15 of a 16x16 viewport
float2 corner(uint id)
{
    const uint right = (id == 1 || id == 3 || id == 4) ? 1 : 0, down = (id == 2 || id == 4 || id == 5) ? 1 : 0;
    return float2(right ? 0.5 : -1.0, down ? -1.0 : 0.5);
}

// ---- VPRTVS, VPRTDS: slice and viewport chosen without a geometry shader
struct Layered {
    float4 pos : SV_Position;
    nointerpolation uint inst : INST;
    uint layer : SV_RenderTargetArrayIndex;
    uint view : SV_ViewportArrayIndex;
};
Layered layered(float4 pos, uint inst)
{
    Layered o;
    o.pos = pos;
    o.inst = inst;
    o.layer = (inst + 1) & 3;
    o.view = 3 - (inst >> 2);
    return o;
}
Layered vs_layer(uint id : SV_VertexID, uint inst : SV_InstanceID) { return layered(float4(corner(id), 0, 1), inst); }
uint4 ps_layer(Layered i) : SV_Target { return uint4(i.inst + 1, i.layer + 0x40, i.view + 0x80, 0xAA); }

struct Control { float4 pos : POS; uint inst : INST; };
struct Factors { float edges[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
Control vs_patch(uint id : SV_VertexID, uint inst : SV_InstanceID)
{
    Control o;
    o.pos = float4(corner(id), 0, 1);
    o.inst = inst;
    return o;
}
Factors factors(InputPatch<Control, 3> patch)
{
    Factors o;
    o.edges[0] = o.edges[1] = o.edges[2] = o.inside = 2;
    return o;
}
[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("factors")]
Control hs_layer(InputPatch<Control, 3> patch, uint i : SV_OutputControlPointID) { return patch[i]; }
[domain("tri")]
Layered ds_layer(Factors f, float3 uvw : SV_DomainLocation, const OutputPatch<Control, 3> p)
{
    return layered(uvw.x * p[0].pos + uvw.y * p[1].pos + uvw.z * p[2].pos, p[0].inst);
}

// ---- VP16E, VP16D: sixteen viewports, chosen by a geometry shader or by the vertex shader
struct Plain { float4 pos : SV_Position; nointerpolation uint inst : INST; };
// four components, so that the viewport index has a register of its own: an AMD driver (32.0.21045) loses a value that a
// geometry shader packs beside it
struct Viewed { float4 pos : SV_Position; nointerpolation uint4 user : INST; uint view : SV_ViewportArrayIndex; };
Plain vs_plain(uint id : SV_VertexID, uint inst : SV_InstanceID)
{
    Plain o;
    o.pos = float4(corner(id), 0.25, 1);
    o.inst = inst;
    return o;
}
[maxvertexcount(3)]
void gs_view(triangle Plain i[3], inout TriangleStream<Viewed> stream)
{
    for (uint v = 0; v < 3; ++v) {
        Viewed o;
        o.pos = i[v].pos;
        o.user = uint4(i[v].inst + 1, 0x77, 0xAA, 0);
        o.view = 15 - i[v].inst;
        stream.Append(o);
    }
}
Viewed vs_view(uint id : SV_VertexID, uint inst : SV_InstanceID)
{
    Viewed o;
    o.pos = float4(corner(id), 0.25, 1);
    o.user = uint4(inst + 1, 0x77, 0xAA, 0);
    o.view = 15 - inst;
    return o;
}
uint4 ps_view(Viewed i) : SV_Target { return uint4(i.user.x, i.view + 0x40, i.user.yz); }

// ---- SREF: the stencil reference of each pixel
float4 vs_full(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3.0 : -1.0, id == 1 ? 3.0 : -1.0, 0, 1); }
struct Stencilled { uint4 color : SV_Target; uint ref : SV_StencilRef; };
Stencilled ps_sref(float4 p : SV_Position)
{
    Stencilled o;
    o.ref = ((uint)p.x * 7 + (uint)p.y * 29 + 3) & 255;
    o.color = uint4(o.ref, 0x11, 0x22, 0xAA);
    return o;
}
uint4 ps_const() : SV_Target { return g; }

// ---- RRGN, RRGNDEP: sources whose samples differ; g.x is the sample that the pipeline's sample mask selects
float4 ps_samples(float4 p : SV_Position) : SV_Target
{
    const uint x = (uint)p.x, y = (uint)p.y;
    return float4(4 * ((x * 3 + y * 5) & 31) + 8 * g.x, 4 * x + 4 * g.x, 4 * y + 16 * g.x, 200 + 12 * g.x) / 255.0;
}
float ps_depth(float4 p : SV_Position) : SV_Depth
{
    return ((uint)p.y * 32 + (uint)p.x + 1 + 1024 * g.x) / 8192.0;
}
Texture2DMS<float> samples : register(t0);
RWByteAddressBuffer sample_words : register(u0);
[numthreads(8, 8, 1)]
void cs_samples(uint3 id : SV_DispatchThreadID)
{
    for (uint s = 0; s < 4; ++s) sample_words.Store((s * 1024 + id.y * 32 + id.x) * 4, asuint(samples.Load(int2(id.xy), s)));
}

// PLVIEW: one slice of a depth or stencil view, all four channels. g: width, height, slice, first byte of the output
Texture2DArray<float4> plane_depth : register(t0);
Texture2DArray<uint4> plane_stencil : register(t0);
[numthreads(8, 8, 1)]
void cs_plane_depth(uint3 id : SV_DispatchThreadID)
{
    if (id.x < g.x && id.y < g.y)
        sample_words.Store4(g.w + (id.y * g.x + id.x) * 16, asuint(plane_depth.Load(int4(id.xy, g.z, 0))));
}
[numthreads(8, 8, 1)]
void cs_plane_stencil(uint3 id : SV_DispatchThreadID)
{
    if (id.x < g.x && id.y < g.y)
        sample_words.Store4(g.w + (id.y * g.x + id.x) * 16, plane_stencil.Load(int4(id.xy, g.z, 0)));
}
