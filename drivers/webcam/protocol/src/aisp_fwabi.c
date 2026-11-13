/* Firmware-ABI module: the one place that branches on the OS firmware
 * version.  Sources: m1n1 src/isp.c (heap tops, held in the SoC table),
 * Asahi isp-cmd.c (64-bit SET_FILE_LOAD from 13.5 on). */
#include "apple_isp.h"

int aisp_fw_heap_top(const struct aisp_soc *soc, enum aisp_os_fw fw, uint64_t *heap_top)
{
    if (!soc || !heap_top || fw <= AISP_OS_FW_UNKNOWN || fw >= AISP_OS_FW_COUNT ||
        soc->heap_top[fw] == 0)
        return AISP_E_REVISION;
    *heap_top = soc->heap_top[fw];
    return AISP_OK;
}

bool aisp_fw_setfile_load64(enum aisp_os_fw fw) { return fw >= AISP_OS_FW_13_5; }
