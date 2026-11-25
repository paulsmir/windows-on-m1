#ifndef APPLE_AGX_SGX_POWER_LEVERS_H
#define APPLE_AGX_SGX_POWER_LEVERS_H
/*
 * Path-B levers C2 / C3 (EXP2915, PATHB2-EXP2915.md; default absent, one variable each).
 *
 * C2: SGX tunables after GFX power-on. Offsets are relative to the J313 SGX window base 0x204000000 (the KMD's SgxBase).
 *   mode 1 (macOS): the 50 writes macOS 15.7.8 makes to win0+0x1000000.. between the GFX.pstate power-on and its
 *     +0xd14000 poke, in its order and with its values (EXP2915 hv.log lines 3280-3329, extracted into
 *     .local/experiments/m1n1-macos-hv/pathb2-sgx-1578/c2c3-sgx-writes.tsv sha256
 *     4c0821708cf1c086575644a13e643e2518172f9d14aca38c7034df7dc867b377, seq 1..50, all 32-bit, AP-written).
 *   mode 2 (Asahi): the 7 read-modify-write entries upstream m1n1 applies for t8103 on its Linux path only
 *     (src/tunables_static.c t8103_agx_entry, kboot_boot -> tunables_apply_static); our Windows path never calls it.
 *     Their set values equal macOS's mode-1 values at the same offsets.
 * C3: re-poke +0xd14000 = 0x70001 before a firmware doorbell that follows at least ThresholdMs without a doorbell
 *   (macOS writes it before FwCtl / pipe / DevCtrl doorbells after quiet, median 28 ms; 205 times, 2 during GravityMark).
 */
#include <stdbool.h>

#define APPLE_AGX_SGX_TUNABLES_OFF 0u
#define APPLE_AGX_SGX_TUNABLES_MACOS 1u
#define APPLE_AGX_SGX_TUNABLES_ASAHI 2u
#define APPLE_AGX_SGX_MACOS_POWER_ON_WRITES 50u
#define APPLE_AGX_SGX_ASAHI_POWER_ON_ENTRIES 7u
#define APPLE_AGX_SGX_WAKE_POKE_OFFSET 0xd14000u
#define APPLE_AGX_SGX_WAKE_POKE_VALUE 0x00070001u
#define APPLE_AGX_SGX_WAKE_POKE_MAX_MS 1000u

typedef struct _APPLE_AGX_SGX_WRITE { unsigned int Offset, Value; } APPLE_AGX_SGX_WRITE;
typedef struct _APPLE_AGX_SGX_MASK { unsigned int Offset, Clear, Set; } APPLE_AGX_SGX_MASK;
extern const APPLE_AGX_SGX_WRITE AppleAgxSgxMacosPowerOn[APPLE_AGX_SGX_MACOS_POWER_ON_WRITES];
extern const APPLE_AGX_SGX_MASK AppleAgxSgxAsahiPowerOn[APPLE_AGX_SGX_ASAHI_POWER_ON_ENTRIES];

typedef unsigned int (*APPLE_AGX_SGX_READ32)(void *Context, unsigned int Offset);
typedef void (*APPLE_AGX_SGX_WRITE32)(void *Context, unsigned int Offset, unsigned int Value);

/* Applies the mode's sequence (the GPU must be powered); returns the number of writes issued, 0 for OFF or an unknown
 * mode (nothing touched). */
unsigned int AppleAgxSgxApplyPowerOnTunables(unsigned int Mode, APPLE_AGX_SGX_READ32 Read, APPLE_AGX_SGX_WRITE32 Write,
                                             void *Context);
/* C3 decision: ThresholdMs 0 = off; otherwise due when LastMs is 0 (no doorbell yet) or NowMs - LastMs >= ThresholdMs. */
bool AppleAgxSgxWakePokeDue(unsigned int ThresholdMs, unsigned long long NowMs, unsigned long long LastMs);
#endif
