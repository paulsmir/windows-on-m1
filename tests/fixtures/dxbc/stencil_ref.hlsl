struct O { float4 color : SV_Target; uint stencil : SV_StencilRef; };
Texture2D<uint> source : register(t0);
O main(float4 p : SV_Position) {
    O o;
    o.stencil = source.Load(int3(p.xy, 0));
    if (o.stencil == 255) discard;
    o.color = o.stencil * (1.0 / 255.0);
    return o;
}
