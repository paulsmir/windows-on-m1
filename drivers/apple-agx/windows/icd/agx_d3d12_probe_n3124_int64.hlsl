// INT64 probe step (dxc -T cs_6_0): 64-bit integers. Each record gives the operands, each operation stores its 64-bit result;
// the CPU repeats every operation (n24_int64_want in agx_d3d12_probe.c, the same numbering).
cbuffer Root : register(b0) { uint64_t k; int64_t m; };
struct Record { uint64_t a; int64_t b; int64_t x; uint64_t y; float fx; float fy; uint s; uint pad; }; // 48 bytes
ByteAddressBuffer input : register(t0);
StructuredBuffer<Record> records : register(t1); // the same buffer
RWByteAddressBuffer output : register(u0);

uint64_t load64(uint at) { const uint2 w = input.Load2(at); return ((uint64_t)w.y << 32) | w.x; }
void put(uint i, uint op, uint64_t v) { output.Store2((i * 40 + op) * 8, uint2((uint)v, (uint)(v >> 32))); }

[numthreads(64, 1, 1)]
void cs_arith(uint i : SV_DispatchThreadID)
{
    const uint at = i * 48;
    const uint64_t a = load64(at), b = load64(at + 8), y = load64(at + 24);
    const int64_t sa = (int64_t)a, sb = (int64_t)b, x = (int64_t)load64(at + 16);
    const float2 f = asfloat(input.Load2(at + 32));
    const uint s = input.Load(at + 40);
    put(i, 0, a + b);
    put(i, 1, a - b);
    put(i, 2, a * b);
    put(i, 3, (uint64_t)(uint)a * (uint64_t)(uint)b);
    put(i, 4, (uint64_t)((int64_t)(int)(uint)a * (int64_t)(int)(uint)b));
    put(i, 5, a * b + k);
    put(i, 6, (uint64_t)-sa);
    put(i, 7, a << s);
    put(i, 8, a >> s);
    put(i, 9, (uint64_t)(sa >> s));
    put(i, 10, (a << s) | (a >> ((64 - s) & 63)));
    put(i, 11, a & b);
    put(i, 12, a | b);
    put(i, 13, a ^ b);
    put(i, 14, ~a);
    put(i, 15, (a < b ? 1u : 0u) | (a <= b ? 2u : 0u) | (a > b ? 4u : 0u) | (a >= b ? 8u : 0u) | (a == b ? 16u : 0u) |
               (a != b ? 32u : 0u) | (sa < sb ? 64u : 0u) | (sa <= sb ? 128u : 0u) | (sa > sb ? 256u : 0u) | (sa >= sb ? 512u : 0u));
    put(i, 16, min(a, b));
    put(i, 17, max(a, b));
    put(i, 18, (uint64_t)min(sa, sb));
    put(i, 19, (uint64_t)max(sa, sb));
    put(i, 20, (uint64_t)abs(sa));
    put(i, 21, (uint64_t)(uint)a);
    put(i, 22, (uint64_t)(int64_t)(int)(uint)a);
    put(i, 23, sa < sb ? a : k);
    put(i, 24, asuint((float)x));
    put(i, 25, asuint((float)y));
    put(i, 26, (uint64_t)(int64_t)f.x);
    put(i, 27, (uint64_t)f.y);
    put(i, 28, (uint64_t)(sa + m));
    put(i, 29, records[i].a ^ (uint64_t)records[i].b);
    output.Store<uint64_t>((i * 40 + 30) * 8, input.Load<uint64_t>(at + 8));
}
[numthreads(64, 1, 1)]
void cs_divide(uint i : SV_DispatchThreadID)
{
    const uint64_t a = load64(i * 48), b = load64(i * 48 + 8);
    const int64_t sa = (int64_t)a, sb = (int64_t)b;
    // the CPU leaves out the two cases without a defined result: a divisor of 0, and INT64_MIN / -1
    const bool none = b == 0, overflow = sa == (int64_t)0x8000000000000000ull && sb == -1;
    const uint64_t d = none ? 1 : b;
    const int64_t sd = none || overflow ? 1 : sb;
    put(i, 31, a / d);
    put(i, 32, a % d);
    put(i, 33, (uint64_t)(sa / sd));
    put(i, 34, (uint64_t)(sa % sd));
    put(i, 35, a / 10);
    put(i, 36, a % 1000);
    put(i, 37, (uint64_t)(sa / -7));
    put(i, 38, (uint64_t)(sa % 1000003));
    put(i, 39, a / k);
}
