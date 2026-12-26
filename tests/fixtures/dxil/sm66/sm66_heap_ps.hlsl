/* SM 6.6 dynamic resources beside an ordinary table (dxc ps_6_6 main) */
cbuffer Root : register(b0) { uint material; uint scene; uint samp; };
Texture2D<float4> shadow : register(t0);
struct Material { uint albedo, normal; float2 scale; float4 tint; };
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0, nointerpolation uint instance : INSTANCE) : SV_Target {
    ConstantBuffer<Material> m = ResourceDescriptorHeap[NonUniformResourceIndex(material + instance)];
    Texture2D<float4> albedo = ResourceDescriptorHeap[NonUniformResourceIndex(m.albedo)];
    Texture2D<float4> normal = ResourceDescriptorHeap[NonUniformResourceIndex(m.normal)];
    SamplerState s = SamplerDescriptorHeap[samp];
    SamplerComparisonState cmp = SamplerDescriptorHeap[samp + 1];
    Texture2D<float> depth = ResourceDescriptorHeap[scene];
    return albedo.Sample(s, uv * m.scale) * m.tint + normal.SampleBias(s, uv, 1) + shadow.Load(int3(pos.xy, 0)) +
           depth.SampleCmp(cmp, uv, 0.5);
}
