/* SPDX-License-Identifier: MIT */
/*
 * Broadcom Apple-Silicon wireless chips: one versioned table (bcm_chips.c) holds every
 * chip-dependent value the drivers use; driver logic never names a chip.  A new machine
 * with a known chip adds only a machine-table row (config/wireless-machines.json); a
 * new chip adds one row here; a chip whose protocol differs adds one backend.
 *
 * Generic constants (all chips in the table):
 *   - BAR0 backplane window register at PCI config 0x80 and its 4 KiB window size:
 *     brcmfmac pcie.c BRCMF_PCIE_BAR0_WINDOW / BRCMF_PCIE_BAR0_REG_SIZE (ISC);
 *   - chip-ID register at offset 0 of the enumeration (ChipCommon) base, field layout
 *     from brcmfmac include/chipcommon.h CID_* masks.
 */
#ifndef BCM_CHIP_H
#define BCM_CHIP_H

#include <stddef.h>
#if defined(_KERNEL_MODE)
/* WDK kernel mode: the VC runtime stdint.h does not build under /kernel. */
typedef unsigned __int8 uint8_t;
typedef unsigned __int16 uint16_t;
typedef unsigned __int32 uint32_t;
typedef unsigned __int64 uint64_t;
#else
#include <stdint.h>
#endif

#define BCM_PCI_VENDOR_BROADCOM   0x14e4u
#define BCM_PCIE_CFG_BAR0_WINDOW  0x80u
#define BCM_PCIE_BAR0_WINDOW_SIZE 0x1000u
#define BCM_CC_REG_CHIPID         0x0u

/* Bump when a field is added, removed or changes meaning. */
#define BCM_CHIP_TABLE_VERSION 1
#define BCM_CHIP_MAX_STEPPINGS 4u

/* Backplane cores named symbolically; numeric BCMA core IDs are resolved by the
 * enumeration ROM walk at runtime, never stored here. */
typedef enum bcm_core {
    BCM_CORE_CHIPCOMMON = 1,
    BCM_CORE_GCI = 2,
} bcm_core;

typedef struct bcm_fw_stepping {
    uint32_t rev_mask;   /* firmware applies when (1 << chiprev) & rev_mask; first match wins */
    char stepping[3];    /* macOS "C-<chip>__s-<stepping>" and Linux "<chip><stepping>" */
} bcm_fw_stepping;

typedef struct bcm_chip_desc {
    uint16_t chip_id;          /* ChipCommon chip-ID low 16 bits */
    uint16_t wlan_pci_device;  /* PCI device ID of the Wi-Fi function */
    uint16_t bt_pci_device;    /* PCI device ID of the Bluetooth function */
    uint32_t enum_base;        /* backplane enumeration base */
    uint32_t tcm_rambase;      /* Wi-Fi firmware load address in TCM */
    struct {
        bcm_core core;         /* core holding the OTP shadow */
        uint32_t base;         /* offset inside that core */
        uint32_t words;        /* 16-bit words to read */
    } wlan_otp;
    struct {
        uint32_t otp_offset;   /* OTP inside BAR0 of the BT function */
        uint32_t bar0_window1;
        uint32_t bar0_window2;
        uint32_t bar0_core2_window2; /* 0 = not used by this chip */
        uint32_t bar2_offset;
    } bt;
    size_t n_steppings;
    bcm_fw_stepping steppings[BCM_CHIP_MAX_STEPPINGS];
} bcm_chip_desc;

const bcm_chip_desc *bcm_chip_table(size_t *count);
const bcm_chip_desc *bcm_chip_by_id(uint16_t chip_id);
const bcm_chip_desc *bcm_chip_by_wlan_device(uint16_t pci_device);
const bcm_chip_desc *bcm_chip_by_bt_device(uint16_t pci_device);

/* Firmware stepping for a chip revision, NULL when no firmware exists for it. */
const char *bcm_chip_stepping(const bcm_chip_desc *chip, unsigned rev);

typedef struct bcm_chipid {
    uint32_t raw;
    uint16_t id;
    uint8_t rev;
    uint8_t package;
    uint8_t core_count;
    uint8_t soc_type;
} bcm_chipid;

static inline bcm_chipid bcm_chipid_decode(uint32_t raw)
{
    bcm_chipid c;
    c.raw = raw;
    c.id = (uint16_t)(raw & 0xffffu);
    c.rev = (uint8_t)((raw >> 16) & 0xfu);
    c.package = (uint8_t)((raw >> 20) & 0xfu);
    c.core_count = (uint8_t)((raw >> 24) & 0xfu);
    c.soc_type = (uint8_t)((raw >> 28) & 0xfu);
    return c;
}

/* 0 when raw is a plausible chip-ID word for the expected chip (rejects bus noise). */
int bcm_chipid_check(const bcm_chip_desc *chip, uint32_t raw);

#endif
