/* SPDX-License-Identifier: MIT */
/*
 * Apple Broadcom Wi-Fi/Bluetooth firmware naming, selection and NVRAM normalisation.
 * Chip- and machine-independent: chip numbers, steppings and boards are inputs (from
 * bcm_chips.c, the machine table or the device), never constants here.  Portable C11, no allocation, no OS dependencies: the same file is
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

#include "bcm_types.h"

#define BCM_FW_NAME_MAX 64u

typedef enum bcm_fw_kind {
    BCM_FW_KIND_NONE = 0,
    BCM_FW_KIND_WLAN_FIRMWARE, /* <board>[-<ant>].trx   */
    BCM_FW_KIND_WLAN_CLM,      /* <board>[-<ant>].clmb  */
    BCM_FW_KIND_WLAN_TXCAP,    /* <board>[-<ant>].txcb  */
    BCM_FW_KIND_WLAN_NVRAM,    /* P-<board>[-<ant>]_M-<module>_V-<vendor>__m-<version>.txt */
    BCM_FW_KIND_BT_FIRMWARE,   /* BCM<chip><rev>_<tag..>_PCIE[_macOS]_<Board>_.._<VENDOR>[_..][_<date>].bin */
    BCM_FW_KIND_BT_PATCH,      /* same grammar, .ptb ("PTB" regulatory/patch data) */
} bcm_fw_kind;

/* One parsed macOS firmware file name.  Absent optional fields are empty strings. */
typedef struct bcm_fw_name {
    bcm_fw_kind kind;
    char board[BCM_FW_NAME_MAX];   /* lower-case platform (board) name */
    char antenna[BCM_FW_NAME_MAX]; /* antenna SKU suffix, e.g. "X3"; "" = generic */
    char module[BCM_FW_NAME_MAX];  /* NVRAM: module name, e.g. "RASP" */
    char vendor[BCM_FW_NAME_MAX];  /* NVRAM: "m"/"u"; BT: "MUR"/"USI" */
    char version[BCM_FW_NAME_MAX]; /* NVRAM: "6.1"; BT: tag before PCIE, "24.1.548.4087" or "FinalV0" */
    char chip[BCM_FW_NAME_MAX];    /* BT only: 4-digit chip number */
    char chiprev[BCM_FW_NAME_MAX]; /* BT only: "B1" */
    char date[BCM_FW_NAME_MAX];    /* BT only: trailing 8-digit date, "" if absent */
} bcm_fw_name;

/* Returns 0 and fills *out when name follows one of the grammars above, -1 otherwise.
 * The board of a Bluetooth name is folded to lower case so it compares with the
 * Wi-Fi board spelling. */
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
 * Bluetooth selection (kind = BT_FIRMWARE or BT_PATCH): chip/rev/board exact, vendor is
 * the macOS spelling from bcm_bt_vendor_from_otp(); when no file has that vendor, the
 * generic "GEN" file is used (hci_bcm4377 tries <board>-<vendor> then <board>).  Among
 * several matches the highest dotted version wins (ties: later date); matches whose
 * versions are not all dotted decimal are ambiguous and fail closed.
 */
int bcm_fw_select_bt(const char *const *names, size_t count, bcm_fw_kind kind,
                     const char *chip, const char *chiprev, const char *board,
                     const char *vendor);

/* Maps an OTP vendor letter to the macOS Bluetooth spelling (asahi-installer
 * VENDORMAP): "a" -> "AMKOR", "m" -> "MUR", "u" -> "USI".  NULL otherwise. */
const char *bcm_bt_vendor_from_otp(const char *otp_vendor);

/* Compare dotted decimal versions ("24.1.548.4087").  <0, 0, >0 like strcmp. */
int bcm_fw_version_cmp(const char *a, const char *b);

/*
 * Wi-Fi OTP "system vendor" record (brcmfmac pcie.c brcmf_pcie_parse_otp*):
 * the OTP is a sequence of {u8 type, u8 length, data[length]} ending at type 0; type
 * 0x15 carries le32 0x00000008, then two NUL-terminated strings (chip params, board
 * params).  Board params are space-separated "X=value" tags: M = module, V = vendor,
 * m = version, each at most 15 characters.  All three must be present.
 */
#define BCM_OTP_PARAM_MAX 16u

typedef struct bcm_otp_ids {
    char module[BCM_OTP_PARAM_MAX];
    char vendor[BCM_OTP_PARAM_MAX];
    char version[BCM_OTP_PARAM_MAX];
} bcm_otp_ids;

/* 0 on success; -1 when no valid record exists. */
int bcm_otp_parse(const uint8_t *otp, size_t size, bcm_otp_ids *out);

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

/* "macaddr=xx:xx:xx:xx:xx:xx" without the NUL (brcmfmac BRCMF_FW_MACADDR_LEN). */
#define BCM_NVRAM_MACADDR_LEN 25u

/* As bcm_nvram_build_image, with the platform MAC (brcmf_fw_nvram_strip with a platform
 * address): when mac (6 bytes) is non-NULL every key starting with "macaddr" is dropped
 * from the file and "macaddr=%pM" (lower-case hex) is appended after the default
 * boardrev.  The 4378 firmware 18.90.5.0.7.8.177 stops at ~83 ms without it (EXP2513). */
bcm_nvram_status bcm_nvram_build_image_mac(const char *text, size_t text_len,
                                           const uint8_t *mac, uint8_t *out, size_t out_cap,
                                           size_t *out_len);

/* Overwrites every occurrence of the 6-byte address in buf: the raw bytes with zeros and
 * its "hh:hh:hh:hh:hh:hh" text form (either case) with "xx:xx:xx:xx:xx:xx".  Used on every
 * dongle-memory receipt (RAM dumps, console text) so the address never leaves the guest
 * in a receipt.  Returns the number of occurrences replaced. */
size_t bcm_redact_mac(uint8_t *buf, size_t len, const uint8_t *mac);

/* D17 (package after 0.1.70.0): the Wi-Fi MAC from the platform.
 * bcm_mac_valid: the one rule everywhere (Mu's patcher, ACPI, the Parameters override):
 * 6 bytes, unicast (bit 0 of byte 0 clear), not all zero.
 * bcm_acpi_dsd_mac: parses the output of IOCTL_ACPI_EVAL_METHOD(_DSD) (acpiioct.h V1:
 * {u32 'BoeA', u32 Length, u32 Count, arguments}, argument {u16 Type, u16 DataLength, data
 * padded to >= 4}, a package's data = its nested arguments) for the Device Properties UUID
 * daffd814-6eba-4d8c-8a91-bc9bbf4aa301 and "local-mac-address" (a package of six integers
 * <= 0xFF, or a 6-byte buffer).  Every length is checked against its container; anything
 * else is absent, never an address (mac is zeroed unless OK).
 * bcm_mac_source: 1 ACPI, 2 the Parameters override (bench), 0 none (the download refuses). */
enum { BCM_ACPI_MAC_OK = 0, BCM_ACPI_MAC_MALFORMED = -1, BCM_ACPI_MAC_NO_UUID = -2,
       BCM_ACPI_MAC_NO_PROPERTY = -3, BCM_ACPI_MAC_INVALID = -4, BCM_ACPI_MAC_EVAL_FAILED = -5 };
int bcm_mac_valid(const uint8_t mac[6]);
int bcm_acpi_dsd_mac(const uint8_t *out, size_t len, uint8_t mac[6]);
uint32_t bcm_mac_source(int acpi_rc, int param_valid);
/* The reply of a method that returns one Buffer (the platform calibration, WLAN.WCAL): 0 and
 * data / data_len inside out, or non-zero (data NULL, 0).  An empty or longer than max buffer,
 * another type or count and any overrunning length are refused. */
int bcm_acpi_buffer(const uint8_t *out, size_t len, size_t max, const uint8_t **data, size_t *data_len);

#endif
