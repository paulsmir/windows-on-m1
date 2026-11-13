/* Per-SoC tables.  The only place that names a SoC.  A port adds one table
 * here (and its machine contract in config/), nothing in the driver logic.
 *
 * t8103 (M1) sources: register offsets m1n1 proxyclient/m1n1/hw/isp.py and
 * Asahi isp-regs.h / t8103.dtsi (mbox 0x22c104000, gpio 0x22c104170, mbox2
 * 0x22c1043f0 relative to coproc 0x22a000000); power states Asahi
 * t8103-pmgr.dtsi ps_isp_set0..12; firmware addresses Asahi
 * apple_isp_hw_t8103 (= m1n1 traces); heap tops m1n1 src/isp.c; DART VM size
 * Asahi apple,dart-vm-size; meta size Asahi ISP_META_SIZE_T8103. */
#include "apple_isp.h"

#include <stddef.h>

static const struct aisp_mask_write t8103_m1n1_tunables[] = {
    {0x00, 0x10, 0x10},          {0x40, 0xffff, 0x50030},      {0x44, 0xffff, 0xa0040},
    {0x400, 0x4, 0x40000001},    {0x600, 0x0, 0x1ffffff},      {0x738, 0x1ff01ff, 0x2},
    {0x798, 0x1ff01ff, 0x300008}, {0x7f8, 0x1ff01ff, 0x880020}, {0x858, 0x1ff01ff, 0x200080},
    {0x900, 0x1, 0x101},         {0x410, 0x100, 0x1100},       {0x420, 0x100, 0x1100},
    {0x430, 0x100, 0x1100},      {0x8000, 0x0, 0x9},           {0x920, 0x0, 0x80},
};

/* m1n1 power_off: set0..2 pass through intermediate states, then off; DPE. */
static const struct aisp_reg_write t8103_ps_off[] = {
    {2, 0xf0017ff}, {1, 0xf0017ff}, {0, 0x7ff}, {2, 0x0}, {1, 0x0}, {0, 0x0},
};
static const struct aisp_reg_write t8103_off_writes[] = {
    {0x2508000, 0x103}, {0x2504000, 0xc03},
};

static const struct aisp_soc soc_t8103 = {
    .name = "t8103",
    .soc_id = 0x8103,
    .revision = 0xb0090,
    .reg = {
        .fabric = {0x738, 0x798, 0x7f8, 0x858},
        .busy = {0x818, 0x81c},
        .edprcr = 0x1010310,
        .control = 0x1400044,
        .status = 0x1400048,
        .irq_mask0 = 0x1400a00,
        .revision = 0x1800000,
        .mbox_irq_status = 0x2104000,
        .mbox_irq_enable = 0x2104004,
        .gpio0 = 0x2104170,
        .sensor_clock_en = 0x2104190,
        .doorbell = 0x21043f0,
        .ack = 0x21043fc,
        .power_unk = {0x20e0080, 0x20f0020, 0x20f8020},
    },
    .ps_count = 13,
    .ps_stride = 8,
    .dart_count = 3,
    .dart_gen = AISP_DART_GEN1, /* Asahi "apple,t8103-dart" = m1n1 dart_t8020 */
    .dart_sid = 0,
    .dart_vm_size = 0xa0000000ull,
    .meta_size = 0x4640,
    .scl1 = false,
    .lpdp = false,
    .fw = {
        .pmu_base = 0x23b704000ull,
        .dsid_count = 4,
        .dsid_base = {0x200014000ull, 0x200054000ull, 0x200094000ull, 0x2000d4000ull},
        .dsid_range = {0x1000, 0x1000, 0x1000, 0x1000},
        .clock_scratch = 0x23b738010ull,
        .clock_base = 0x23bc3c000ull,
        .clock_bit = 0x1,
        .clock_size = 0x4,
        .bandwidth_scratch = 0x23b73800cull,
        .bandwidth_base = 0x23bc3c000ull,
        .bandwidth_bit = 0x0,
        .bandwidth_size = 0x4,
    },
    .heap_top = {
        [AISP_OS_FW_12_3] = 0x1800000,
        [AISP_OS_FW_12_4] = 0x1800000,
        [AISP_OS_FW_13_5] = 0x1000000,
        /* 14.7: no source yet (m1n1 isp.c stops at 13.5) */
    },
    .ps_off = t8103_ps_off,
    .ps_off_count = sizeof(t8103_ps_off) / sizeof(t8103_ps_off[0]),
    .off_writes = t8103_off_writes,
    .off_write_count = sizeof(t8103_off_writes) / sizeof(t8103_off_writes[0]),
    .m1n1_tunables = t8103_m1n1_tunables,
    .m1n1_tunable_count = sizeof(t8103_m1n1_tunables) / sizeof(t8103_m1n1_tunables[0]),
    .m1n1_power_unk_values = {0x1, 0x80000000u, 0x80000000u},
};

static const struct aisp_soc *const socs[] = {&soc_t8103};

const struct aisp_soc *aisp_soc_lookup(uint32_t soc_id)
{
    for (size_t i = 0; i < sizeof(socs) / sizeof(socs[0]); i++)
        if (socs[i]->soc_id == soc_id)
            return socs[i];
    return NULL;
}

uint32_t aisp_soc_frame_pool(const struct aisp_soc *soc)
{
    return soc->scl1 ? AISP_POOL_RENDERED_SCL1 : AISP_POOL_RENDERED;
}

uint32_t aisp_reg_gpio(const struct aisp_soc *soc, uint32_t n) { return soc->reg.gpio0 + 4u * n; }
uint32_t aisp_ps_offset(const struct aisp_soc *soc, uint32_t n) { return soc->ps_stride * n; }
