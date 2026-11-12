/* SPDX-License-Identifier: MIT */
/*
 * Broadcom BCM4378 (J313 Wi-Fi/Bluetooth) firmware naming, selection and NVRAM
 * normalisation.  Portable C11, no allocation, no OS dependencies: the same file is
 * compiled into the Windows drivers and into the host tests.
 *
 * Sources (behaviour only, no code copied):
 *   - file names observed in macOS /usr/share/firmware/{wifi,bluetooth} (see
 *     docs/drivers/wifi-bt/DESIGN.md, section "Firmware on the user's macOS volume");
 *   - NVRAM text -> download image contract of Linux brcmfmac firmware.c
 *     (brcmf_fw_nvram_strip, ISC licence): printable key=value entries, '#' comments,
 *     RAW1 ignored, boardrev=0xff added when absent, NUL padding to a 4-byte multiple,
 *     trailing little-endian length token (~words << 16 | words).
 */
#ifndef BCM_FW_H
#define BCM_FW_H

#include <stddef.h>
#include <stdint.h>

#define BCM_FW_NAME_MAX 64u

typedef enum bcm_fw_kind {
    BCM_FW_KIND_NONE = 0,
    BCM_FW_KIND_WLAN_FIRMWARE, /* <board>[-<ant>].trx   */
    BCM_FW_KIND_WLAN_CLM,      /* <board>[-<ant>].clmb  */
    BCM_FW_KIND_WLAN_TXCAP,    /* <board>[-<ant>].txcb  */
    BCM_FW_KIND_WLAN_NVRAM,    /* P-<board>[-<ant>]_M-<module>_V-<vendor>__m-<version>.txt */
    BCM_FW_KIND_BT_FIRMWARE,   /* BCM<chip><rev>_<ver>_PCIE_macOS_<Board>_OS_<VENDOR>_<date>.bin */
} bcm_fw_kind;

/* One parsed macOS firmware file name.  Absent optional fields are empty strings. */
typedef struct bcm_fw_name {
    bcm_fw_kind kind;
    char board[BCM_FW_NAME_MAX];   /* lower-case platform name, e.g. "shikoku" */
    char antenna[BCM_FW_NAME_MAX]; /* antenna SKU suffix, e.g. "X3"; "" = generic */
    char module[BCM_FW_NAME_MAX];  /* NVRAM: module name, e.g. "RASP" */
    char vendor[BCM_FW_NAME_MAX];  /* NVRAM: "m"/"u"; BT: "MUR"/"USI" */
    char version[BCM_FW_NAME_MAX]; /* NVRAM: module version "6.1"; BT: "24.1.548.4087" */
    char chip[BCM_FW_NAME_MAX];    /* BT only: "4378" */
    char chiprev[BCM_FW_NAME_MAX]; /* BT only: "B1" */
    char date[BCM_FW_NAME_MAX];    /* BT only: "20251217" */
} bcm_fw_name;

/* Returns 0 and fills *out when name follows one of the grammars above, -1 otherwise.
 * The board of a Bluetooth name is folded to lower case so it compares with the
 * Wi-Fi board ("Shikoku" -> "shikoku"). */
int bcm_fw_parse_name(const char *name, bcm_fw_name *out);

/* Identity the driver learns at runtime: board from the platform (ADT
 * "module-instance"/DT board type), antenna SKU from the ADT, module/vendor/version
 * from the chip OTP.  Strings; empty antenna = none known. */
typedef struct bcm_wlan_identity {
    const char *board;
    const char *antenna;
    const char *module;
    const char *vendor;
    const char *version;
} bcm_wlan_identity;

/*
 * Wi-Fi selection over a candidate list (names of files actually staged).
 * Policy (fail closed, see DESIGN.md "Selection policy"):
 *   firmware/CLM/txcap: <board>-<antenna> first, then <board>;
 *   NVRAM: exact board+module+vendor+version, antenna-specific first, then generic.
 *   No fallback across module, vendor or version: a wrong NVRAM is an RF
 *   calibration error, not a degraded mode.
 * Returns the index into names[] or -1 when nothing admissible exists.
 */
int bcm_fw_select_wlan(const char *const *names, size_t count, bcm_fw_kind kind,
                       const bcm_wlan_identity *id);

/*
 * Bluetooth selection: chip/rev/board must match exactly, vendor is the OTP vendor
 * mapped to the macOS spelling (bcm_bt_vendor_from_otp).  When several firmware
 * versions match, the numerically highest dotted version wins (ties: later date).
 */
int bcm_fw_select_bt(const char *const *names, size_t count, const char *chip,
                     const char *chiprev, const char *board, const char *vendor);

/* Maps an OTP/NVRAM vendor letter to the macOS Bluetooth spelling:
 * "m" -> "MUR", "u" -> "USI".  NULL for anything else (fail closed). */
const char *bcm_bt_vendor_from_otp(const char *otp_vendor);

/* Compare dotted decimal versions ("24.1.548.4087").  <0, 0, >0 like strcmp. */
int bcm_fw_version_cmp(const char *a, const char *b);

typedef enum bcm_nvram_status {
    BCM_NVRAM_OK = 0,
    BCM_NVRAM_EMPTY = -1,        /* no entry survived parsing */
    BCM_NVRAM_TOO_LARGE = -2,    /* output would exceed out_cap or BCM_NVRAM_MAX */
    BCM_NVRAM_MULTI_DEVICE = -3, /* devpathN=/pcie/ prefixed file: not supported, fail closed */
    BCM_NVRAM_BAD_ARG = -4,
} bcm_nvram_status;

#define BCM_NVRAM_MAX 64000u

/* Worst-case output size for an input of in_len bytes. */
size_t bcm_nvram_image_bound(size_t in_len);

/* Text NVRAM -> firmware download image.  *out_len receives the image length
 * including the trailing 4-byte token. */
bcm_nvram_status bcm_nvram_build_image(const char *text, size_t text_len, uint8_t *out,
                                       size_t out_cap, size_t *out_len);

#endif
