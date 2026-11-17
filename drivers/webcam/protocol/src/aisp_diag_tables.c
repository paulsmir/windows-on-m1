/* Diagnostic read addresses per SoC (apple_isp_diag.h).  t8103 sources:
 * DAPF base = ADT /arm-io/dart-isp reg[5] of the recorded J313 ADT (EXP2417,
 * EXP2426; m1n1 src/dapf.c dapf_entries index 5); parent power states =
 * config/j313-isp.json pmgr_base + pmgr_parent_domains; DART error registers
 * = m1n1 src/dart.c DART_T8020_ERROR / ERROR_ADDR_LO / ERROR_ADDR_HI. */
#include "apple_isp_diag.h"

#include <stddef.h>

static const struct aisp_diag_addrs diag_addrs[] = {
    {.soc_id = 0x8103,
     .dapf_pa = 0x22c0ec000ull,
     .pmgr_pa = 0x23b700000ull,
     .ps_isp_sys = 0x400,
     .ps_rmx = 0x350,
     .dart_error = 0x40,
     .dart_addr_lo = 0x50,
     .dart_addr_hi = 0x54},
};

const struct aisp_diag_addrs *aisp_diag_addrs_lookup(uint32_t soc_id)
{
    for (size_t i = 0; i < sizeof(diag_addrs) / sizeof(diag_addrs[0]); i++)
        if (diag_addrs[i].soc_id == soc_id)
            return &diag_addrs[i];
    return NULL;
}
