/* SPDX-License-Identifier: MIT */
/*
 * sha256_i: one SHA-256 implementation shared by the Windows bench (b17bench.exe) and a macOS build,
 * so both OSes can hash with the same code (PWR11 plan row B17). On ARM64 it uses the ARMv8 SHA2
 * instructions through the ACLE intrinsics; elsewhere a scalar fallback keeps the self-test runnable
 * on an x64 builder. sha256_i_backend() says which path was compiled.
 */
#ifndef SHA256_I_H
#define SHA256_I_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t len;  /* bytes absorbed */
    size_t fill;   /* bytes pending in buf */
} sha256_i_ctx;

void sha256_i_init(sha256_i_ctx *c);
void sha256_i_update(sha256_i_ctx *c, const void *data, size_t n);
void sha256_i_final(sha256_i_ctx *c, uint8_t out[32]);
const char *sha256_i_backend(void);

#endif
