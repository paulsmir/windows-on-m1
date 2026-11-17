/*
 * Trace harness: feeds a deterministic V/I sense scenario through the
 * integer speaker-protection model and prints one line per block
 *   <block> <state> <gain_cdb> <coil_mdeg> <magnet_mdeg>
 * tests/test_apple_audio_core.py compares it with an independent float
 * implementation of the documented equations (DESIGN.md section 4).
 * Also prints NCO register triples for a list of rates:  nco <rate> <div> <inc1> <inc2>
 */
#include <stdio.h>
#include <stdlib.h>

#include "apple_audio_hw.h"
#include "speaker_protection.h"
#include "apple_audio_machine.h"
#include "apple_dart.h"

#define BLOCK 4096u

int main(int argc, char **argv)
{
    static int16_t frames[BLOCK * 4];
    struct sp_ctx ctx;
    uint64_t now = 10000000ull;
    uint64_t pt = (uint64_t)BLOCK * 10000000ull / 48000u;
    int cold = argc > 1 ? atoi(argv[1]) : 1;
    uint32_t b, f;
    static const uint32_t rates[] = {2822400u, 3072000u, 5644800u, 6144000u, 12288000u};

    for (f = 0; f < sizeof(rates) / sizeof(rates[0]); f++) {
        struct aa_nco_regs r;
        if (AaNcoCompute(900000000ull, rates[f], &r) == 0)
            printf("nco %u %u %u %u\n", rates[f], r.div, r.inc1, r.inc2);
    }

    {
        static const uint64_t pas[] = {0x830000000ull, 0x9ffffc000ull, 0x818004000ull};
        for (f = 0; f < 3u; f++)
            printf("dart %llu %llu %llu %u %u\n", (unsigned long long)pas[f],
                   (unsigned long long)AaDartPte(pas[f]), (unsigned long long)AaDartL1Entry(pas[f]),
                   AA_DART_REG_TCR(2), AA_DART_REG_TTBR(2, 0));
    }

    SpInit(&ctx, AaMachineFind("j313", 4)->protection, cold);
    SpSense(&ctx, 1, now);
    SpPlayback(&ctx, 1, now);
    for (b = 0; b < 400; b++) {
        /* amplitude ramps 0 -> 0.15 FS over the first 200 blocks, then holds;
         * current lags voltage slightly to exercise signed products. */
        int32_t amp = (int32_t)(b < 200 ? b : 200) * 4915 / 200;
        for (f = 0; f < BLOCK; f++) {
            int32_t phase = (int32_t)(f % 96u) - 48; /* triangle-ish carrier */
            int32_t v = amp * (48 - (phase < 0 ? -phase : phase) * 2) / 48;
            int32_t i = v * 31 / 32;
            frames[f * 4 + 0] = (int16_t)i;
            frames[f * 4 + 1] = (int16_t)v;
            frames[f * 4 + 2] = (int16_t)(i / 2);
            frames[f * 4 + 3] = (int16_t)v;
        }
        now += pt;
        SpProcessBlock(&ctx, frames, BLOCK, 48000u, now);
        printf("%u %d %d %lld %lld\n", b, (int)ctx.state, ctx.group_gain_cdb,
               (long long)(ctx.s[0].t_coil_ndeg / 1000000), (long long)(ctx.s[0].t_magnet_ndeg / 1000000));
    }
    return 0;
}
