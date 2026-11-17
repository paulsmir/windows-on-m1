/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_VALUE_H
#define APPLE_SMC_VALUE_H
/*
 * Typed decode of SMC key payloads. Integer keys are little-endian on Apple silicon
 * (proxyclient smc.py TYPE_MAP "<"); B0RM on older firmware is the exception and is
 * handled in smc_battery. IEEE-754 single floats ("flt ") are converted to scaled
 * integers without the FPU (kernel code must not touch FP state without saving it);
 * the algorithm follows the observable behaviour of Asahi macsmc-power.c
 * apple_smc_read_f32_scaled (GPL-2.0-only OR MIT; MIT option, The Asahi Linux Contributors),
 * with round-toward-zero and saturation.
 */
#include "smc_proto.h"

enum smc_status smc_decode_u(const smc_u8 *b, smc_u32 size, smc_u64 *out);  /* LE, size 1/2/4/8 */
enum smc_status smc_decode_s(const smc_u8 *b, smc_u32 size, smc_s64 *out);  /* LE, sign-extended */
smc_u16 smc_be16(const smc_u8 *b);
/* flt -> value * scale, truncated toward zero, saturated to [INT32_MIN, INT32_MAX].
 * NaN -> SMC_E_INVAL. */
enum smc_status smc_f32_scaled(smc_u32 bits, smc_s32 scale, smc_s32 *out);
/* Integer-like payload types the battery table accepts: unsigned (uiNN) and signed (siNN, only
 * for keys the table reads as signed), flag, and hex_ (opaque bitfields). flt, ch8 and ioft are
 * refused: a float read as an integer would be wrong. */
int smc_type_is_integer(smc_u32 type, smc_u8 is_signed);
/* Checks that a key's info matches the table (size, type) and is readable, not a function. */
int smc_key_info_matches(const struct smc_key_info *info, smc_u8 size, smc_u32 type);

#endif
