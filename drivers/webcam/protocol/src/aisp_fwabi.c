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

/* iBoot strings from m1n1 src/firmware.c fw_versions[].  13.6.2 shares the
 * 13.5 ISP firmware ABI (m1n1 dt_set_isp_fwdata maps its compat to 13.5);
 * 12.3.1 counts as 12.3 (Asahi isp_read_fw_version accepts 12.3.0..1).
 * 14.7 is known to Asahi, but its iBoot string is not in m1n1: not mapped. */
static const struct {
    const char *iboot;
    enum aisp_os_fw fw;
} iboot_map[] = {
    {"iBoot-7459.101.2", AISP_OS_FW_12_3},
    {"iBoot-7459.101.3", AISP_OS_FW_12_3},
    {"iBoot-7459.121.3", AISP_OS_FW_12_4},
    {"iBoot-8422.141.2", AISP_OS_FW_13_5},
    {"iBoot-8422.141.2.700.1", AISP_OS_FW_13_5},
};

int aisp_fw_from_iboot(const char *iboot, enum aisp_os_fw *fw)
{
    if (!iboot || !fw)
        return AISP_E_ARG;
    for (size_t i = 0; i < sizeof(iboot_map) / sizeof(iboot_map[0]); i++) {
        const char *a = iboot_map[i].iboot, *b = iboot;
        while (*a && *a == *b)
            a++, b++;
        if (*a == 0 && *b == 0) {
            *fw = iboot_map[i].fw;
            return AISP_OK;
        }
    }
    return AISP_E_REVISION;
}
