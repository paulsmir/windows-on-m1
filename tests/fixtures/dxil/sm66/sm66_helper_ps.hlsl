/* SM 6.6 IsHelperLane (dxc ps_6_6 main) */
RWByteAddressBuffer result : register(u1);
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    if (uv.x < 0.25) discard;
    bool helper = IsHelperLane();
    float v = helper ? 1.0 : 0.0;
    result.InterlockedAdd(0, helper ? 0x10000 : 1);
    return float4(v, ddx(v), ddy(v), QuadReadAcrossX(v));
}
