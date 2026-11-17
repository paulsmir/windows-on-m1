/* Boot-failure diagnostics (CAM-E2 follow-up, receipts only).
 *
 * aisp_boot_firmware_diag() is aisp_boot_firmware() plus one read-only
 * snapshot taken at the failing step, before the core halts the ASC
 * (mailbox IRQ enable = 0, CONTROL = 0).  The snapshot only reads; the
 * write sequence of a boot is identical with and without it
 * (test_boot_diag_snapshot).  Kept out of apple_isp.h so the Mu copy of that
 * header does not change. */
#pragma once

#include "apple_isp.h"

#define AISP_DIAG_PS_MAX 16u

struct aisp_diag {
    /* in: called once with ops->ctx at the snapshot point, after the core
     * registers below were read (OS-side reads: DART error status, filter,
     * parent power states).  May be NULL. */
    void (*extra)(void *ctx);
    /* out */
    uint32_t taken;          /* 1 = a step failed and the snapshot below is from that moment */
    uint32_t fail_phase;     /* enum aisp_boot_phase at the failing step (the receipt phase is
                              * overwritten with OFF by the shutdown that follows) */
    int32_t fail_error;
    uint32_t control, status;
    uint32_t gpio[8];
    uint32_t busy[2];
    uint32_t mbox_irq_status, mbox_irq_enable, sensor_clock_en;
    uint32_t ps_count;
    uint32_t ps[AISP_DIAG_PS_MAX];
};

/* Out-of-_CRS pages the diagnostic build reads (never writes), per SoC
 * (aisp_diag_tables.c).  0 = not known for this SoC: skipped. */
struct aisp_diag_addrs {
    uint32_t soc_id;
    uint64_t dapf_pa;              /* ADT dart-isp reg[5]: DAPF slots of 0x40 bytes */
    uint64_t pmgr_pa;              /* PMGR page holding the parent power states */
    uint32_t ps_isp_sys, ps_rmx;   /* offsets in that page */
    /* DART error registers of the SoC's DART format.  The diagnostics only
     * read them; DartInit reads them into AispDartErrorAtInit and clears
     * ERROR (write-1-to-clear) before the stream is enabled. */
    uint32_t dart_error, dart_addr_lo, dart_addr_hi;
};
const struct aisp_diag_addrs *aisp_diag_addrs_lookup(uint32_t soc_id);

int aisp_boot_firmware_diag(const struct aisp_ops *ops, const struct aisp_segment seg[2], uint64_t heap_top,
                            uint32_t platform_id, struct aisp_boot *st, struct aisp_diag *diag);
/* The read-only snapshot itself (exposed for the host test). */
void aisp_diag_snapshot(const struct aisp_ops *ops, enum aisp_boot_phase phase, int error, struct aisp_diag *d);
