#include "apple_agx_sgx_power_levers.h"

/* EXP2915 macOS 15.7.8, seq 1..50 of c2c3-sgx-writes.tsv (see the header). */
const APPLE_AGX_SGX_WRITE AppleAgxSgxMacosPowerOn[APPLE_AGX_SGX_MACOS_POWER_ON_WRITES] = {
    {0x1000000, 0x10u}, {0x1000030, 0x50014u}, {0x1000034, 0xa003cu},
    {0x1000400, 0x40010001u}, {0x1000600, 0x1ffffffu}, {0x1000738, 0x140034u},
    {0x1000798, 0x14003cu}, {0x1000800, 0x101u}, {0x1000410, 0x1100u},
    {0x1000420, 0x1100u}, {0x1000430, 0x1100u}, {0x1008000, 0x9u},
    {0x1000820, 0x80u}, {0x1008008, 0x7u}, {0x1008014, 0x1u},
    {0x1008018, 0x1u}, {0x1000748, 0x1u}, {0x1008208, 0x2u},
    {0x1008280, 0x20u}, {0x1008288, 0x3u}, {0x100828c, 0xcu},
    {0x1008290, 0x18u}, {0x1008294, 0x30u}, {0x1008298, 0x78u},
    {0x100829c, 0xffu}, {0x10082b8, 0x1u}, {0x10082bc, 0x1u},
    {0x10082c0, 0x1u}, {0x10007a8, 0x1u}, {0x100820c, 0x5u},
    {0x1008284, 0x20u}, {0x10082a0, 0x3u}, {0x10082a4, 0xcu},
    {0x10082a8, 0x18u}, {0x10082ac, 0x30u}, {0x10082b0, 0x78u},
    {0x10082b4, 0xffu}, {0x10082b8, 0x3u}, {0x10082bc, 0x2u},
    {0x10082c0, 0x3u}, {0x1008210, 0x0u}, {0x1008408, 0xdu},
    {0x1008418, 0x3u}, {0x100841c, 0x0u}, {0x1008420, 0xffffffffu},
    {0x1008424, 0x0u}, {0x1008428, 0xfffu}, {0x10082b8, 0x7u},
    {0x10082bc, 0x4u}, {0x10082c0, 0x7u},
};

/* Upstream m1n1 src/tunables_static.c t8103_agx_entry (base 0x205000000 = SgxBase + 0x1000000). */
const APPLE_AGX_SGX_MASK AppleAgxSgxAsahiPowerOn[APPLE_AGX_SGX_ASAHI_POWER_ON_ENTRIES] = {
    {0x1000030, 0xffffffffu, 0x50014u}, {0x1000034, 0xffffffffu, 0xa003cu},
    {0x1000400, 0x400103ffu, 0x40010001u}, {0x1000600, 0x1ffffffu, 0x1ffffffu},
    {0x1000738, 0x1ff01ffu, 0x140034u}, {0x1000798, 0x1ff01ffu, 0x14003cu},
    {0x1000800, 0x100u, 0x100u},
};

unsigned int AppleAgxSgxApplyPowerOnTunables(unsigned int mode, APPLE_AGX_SGX_READ32 read, APPLE_AGX_SGX_WRITE32 write,
                                             void *context)
{
    unsigned int i;
    if (!write) return 0u;
    if (mode == APPLE_AGX_SGX_TUNABLES_MACOS) {
        for (i = 0; i < APPLE_AGX_SGX_MACOS_POWER_ON_WRITES; ++i)
            write(context, AppleAgxSgxMacosPowerOn[i].Offset, AppleAgxSgxMacosPowerOn[i].Value);
        return APPLE_AGX_SGX_MACOS_POWER_ON_WRITES;
    }
    if (mode == APPLE_AGX_SGX_TUNABLES_ASAHI && read) {
        /* m1n1 mask32(addr, clear, set): (read & ~clear) | set */
        for (i = 0; i < APPLE_AGX_SGX_ASAHI_POWER_ON_ENTRIES; ++i) {
            const APPLE_AGX_SGX_MASK *e = &AppleAgxSgxAsahiPowerOn[i];
            write(context, e->Offset, (read(context, e->Offset) & ~e->Clear) | e->Set);
        }
        return APPLE_AGX_SGX_ASAHI_POWER_ON_ENTRIES;
    }
    return 0u;
}

bool AppleAgxSgxWakePokeDue(unsigned int threshold_ms, unsigned long long now_ms, unsigned long long last_ms)
{
    if (!threshold_ms || threshold_ms > APPLE_AGX_SGX_WAKE_POKE_MAX_MS) return false;
    return !last_ms || now_ms < last_ms || now_ms - last_ms >= threshold_ms;
}
