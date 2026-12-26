struct S { uint64_t a; int64_t b; uint c; uint d; };
cbuffer C : register(b0) { uint64_t k; int64_t m; uint n; };
StructuredBuffer<S> src : register(t0);
RWStructuredBuffer<uint64_t> dst : register(u0);
RWByteAddressBuffer raw : register(u1);
[numthreads(64, 1, 1)] void arith(uint i : SV_DispatchThreadID) {
    const S s = src[i];
    uint64_t r = s.a + k * (uint64_t)s.b;
    r ^= (s.a << (s.c & 63)) | (s.a >> (s.d & 63));
    r += (uint64_t)(s.b >> (s.c & 63));
    r -= s.a / (k | 1) + (uint64_t)(s.b % (m | 1));
    if (s.b < m) r = ~r;
    if (s.a >= k) r += (uint64_t)(int64_t)(float)s.b;
    r += countbits((uint)(s.a >> 32)) + (uint64_t)max(s.b, m) + min(s.a, k);
    dst[i] = r;
    raw.Store<uint64_t>(i * 8, raw.Load<uint64_t>(i * 8 + 4096) + r);
}
groupshared uint64_t shared_v[64];
[numthreads(64, 1, 1)] void local(uint i : SV_DispatchThreadID, uint l : SV_GroupIndex) {
    shared_v[l] = src[i].a;
    GroupMemoryBarrierWithGroupSync();
    dst[i] = shared_v[63 - l] * k;
}
[numthreads(64, 1, 1)] void wave(uint i : SV_DispatchThreadID) {
    const uint64_t a = src[i].a; const int64_t b = src[i].b;
    uint64_t r = WaveActiveSum(a) + WavePrefixSum(a) + WaveReadLaneFirst(a) + WaveReadLaneAt(a, 3);
    r ^= WaveActiveMax(a) + (uint64_t)WaveActiveMin(b) + WaveActiveProduct(a) + WaveActiveBitXor(a) + WaveActiveBitAnd(a);
    r += WaveActiveAllEqual(a) ? 1 : 0;
    r += QuadReadAcrossX(a);
    dst[i] = r;
}
float4 ps(float4 p : SV_Position, nointerpolation uint2 v : V) : SV_Target {
    uint64_t x = ((uint64_t)v.x << 32) | v.y;
    x = x * k + (uint64_t)m;
    return float4((float)x, (float)(uint)(x >> 32), (uint)x, 1);
}
