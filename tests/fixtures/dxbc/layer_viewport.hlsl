struct V { float4 pos : SV_Position; float4 color : COLOR; uint layer : SV_RenderTargetArrayIndex; uint view : SV_ViewportArrayIndex; };
V vs(uint id : SV_VertexID, uint inst : SV_InstanceID) {
    V o;
    o.pos = float4(float2(id & 1, id >> 1) * 4 - 1, 0, 1);
    o.color = float4(inst, id, 0, 1);
    o.layer = inst & 3; o.view = inst >> 2;
    return o;
}
float4 ps(V i) : SV_Target { return i.color + float4(0, 0, i.layer, i.view); }
