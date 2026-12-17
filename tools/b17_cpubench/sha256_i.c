/* SPDX-License-Identifier: MIT */
/* sha256_i: see sha256_i.h. FIPS 180-4 SHA-256; ARMv8 SHA2 intrinsics on ARM64, scalar elsewhere. */
#include "sha256_i.h"
#include <string.h>

#if defined(SHA256_I_FORCE_SCALAR)
#define SHA256_I_ARM 0
#elif defined(_M_ARM64)
#include <arm64_neon.h>
#define SHA256_I_ARM 1
#elif defined(__aarch64__) && defined(__ARM_FEATURE_SHA2)
#include <arm_neon.h>
#define SHA256_I_ARM 1
#else
#define SHA256_I_ARM 0
#endif

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#if SHA256_I_ARM
/* Fully unrolled: 16 groups of 4 rounds; the message schedule for group g+4 is produced while group g runs. */
#define RND4(g, m0, m1, m2, m3, upd)                                      \
    do {                                                                  \
        uint32x4_t wk = vaddq_u32(m0, k[g]);                              \
        uint32x4_t t = abcd;                                              \
        if (upd)                                                          \
            m0 = vsha256su1q_u32(vsha256su0q_u32(m0, m1), m2, m3);        \
        abcd = vsha256hq_u32(abcd, efgh, wk);                             \
        efgh = vsha256h2q_u32(efgh, t, wk);                               \
    } while (0)

static void blocks(uint32_t h[8], const uint8_t *p, size_t nblk)
{
    uint32x4_t abcd = vld1q_u32(&h[0]), efgh = vld1q_u32(&h[4]);
    uint32x4_t k[16];
    int i;
    for (i = 0; i < 16; i++)
        k[i] = vld1q_u32(&K[4 * i]);
    while (nblk--) {
        uint32x4_t a0 = abcd, e0 = efgh;
        uint32x4_t m0 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p)));
        uint32x4_t m1 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16)));
        uint32x4_t m2 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 32)));
        uint32x4_t m3 = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 48)));
        RND4(0, m0, m1, m2, m3, 1);
        RND4(1, m1, m2, m3, m0, 1);
        RND4(2, m2, m3, m0, m1, 1);
        RND4(3, m3, m0, m1, m2, 1);
        RND4(4, m0, m1, m2, m3, 1);
        RND4(5, m1, m2, m3, m0, 1);
        RND4(6, m2, m3, m0, m1, 1);
        RND4(7, m3, m0, m1, m2, 1);
        RND4(8, m0, m1, m2, m3, 1);
        RND4(9, m1, m2, m3, m0, 1);
        RND4(10, m2, m3, m0, m1, 1);
        RND4(11, m3, m0, m1, m2, 1);
        RND4(12, m0, m1, m2, m3, 0);
        RND4(13, m1, m2, m3, m0, 0);
        RND4(14, m2, m3, m0, m1, 0);
        RND4(15, m3, m0, m1, m2, 0);
        abcd = vaddq_u32(abcd, a0);
        efgh = vaddq_u32(efgh, e0);
        p += 64;
    }
    vst1q_u32(&h[0], abcd);
    vst1q_u32(&h[4], efgh);
}
#else
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void blocks(uint32_t h[8], const uint8_t *p, size_t nblk)
{
    while (nblk--) {
        uint32_t w[64], a, b, c, d, e, f, g, hh;
        int i;
        for (i = 0; i < 16; i++)
            w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
        for (i = 16; i < 64; i++) {
            uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
        for (i = 0; i < 64; i++) {
            uint32_t t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        p += 64;
    }
}
#endif

const char *sha256_i_backend(void)
{
    return SHA256_I_ARM ? "armv8-sha2" : "scalar";
}

void sha256_i_init(sha256_i_ctx *c)
{
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(c->h, iv, sizeof(iv));
    c->len = 0;
    c->fill = 0;
}

void sha256_i_update(sha256_i_ctx *c, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    c->len += n;
    if (c->fill) {
        size_t take = 64 - c->fill < n ? 64 - c->fill : n;
        memcpy(c->buf + c->fill, p, take);
        c->fill += take;
        p += take;
        n -= take;
        if (c->fill < 64)
            return;
        blocks(c->h, c->buf, 1);
        c->fill = 0;
    }
    if (n >= 64) {
        blocks(c->h, p, n / 64);
        p += n & ~(size_t)63;
        n &= 63;
    }
    if (n) {
        memcpy(c->buf, p, n);
        c->fill = n;
    }
}

void sha256_i_final(sha256_i_ctx *c, uint8_t out[32])
{
    uint64_t bits = c->len * 8;
    uint8_t pad[72] = {0x80};
    size_t padlen = (c->fill < 56) ? 56 - c->fill : 120 - c->fill;
    uint8_t lenbe[8];
    int i;
    for (i = 0; i < 8; i++)
        lenbe[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_i_update(c, pad, padlen);
    sha256_i_update(c, lenbe, 8);
    for (i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(c->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(c->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(c->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)c->h[i];
    }
}
