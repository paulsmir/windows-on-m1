// 100 samplers and 160 textures, each declared by itself. dxc: -T cs_6_0 -E main (fxc takes 16 samplers)
#define TEN(h, t) M(h##t##0) M(h##t##1) M(h##t##2) M(h##t##3) M(h##t##4) M(h##t##5) M(h##t##6) M(h##t##7) M(h##t##8) M(h##t##9)
#define FIFTY(h) TEN(h, 0) TEN(h, 1) TEN(h, 2) TEN(h, 3) TEN(h, 4)
#define HUNDRED(h) FIFTY(h) TEN(h, 5) TEN(h, 6) TEN(h, 7) TEN(h, 8) TEN(h, 9)
RWTexture2D<float> u : register(u0);
#define M(n) Texture2D<float> t##n : register(t##n); SamplerState s##n : register(s##n);
HUNDRED(1)
#undef M
#define M(n) Texture2D<float> t##n : register(t##n);
FIFTY(2) TEN(2, 5)
#undef M
#define M(n) u[uint2(n - 100, 0)] = t##n.SampleLevel(s##n, 0.5, 0);
void sampled() { HUNDRED(1) }
#undef M
#define M(n) u[uint2(n - 100, 0)] = t##n.SampleLevel(s100, 0.5, 0);
[numthreads(1, 1, 1)] void main() { sampled(); FIFTY(2) TEN(2, 5) }
