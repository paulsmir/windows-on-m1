/* SPDX-License-Identifier: MIT */
/*
 * BCM4378 identification constants used by the M2 probe (read-only chip-ID check).
 *
 * Sources (values, no code copied):
 *   - PCI IDs 14e4:4425 (Wi-Fi, function 0) and 14e4:5f69 (Bluetooth, function 1):
 *     Asahi arch/arm64/boot/dts/apple/t8103-jxxx.dtsi (&port00 wifi0/bluetooth0) and
 *     "devid=0x4425" in the macOS shikoku NVRAM text.
 *   - BAR0 backplane window register at PCI config 0x80 and the 4 KiB window size:
 *     Linux brcmfmac pcie.c BRCMF_PCIE_BAR0_WINDOW / BRCMF_PCIE_BAR0_REG_SIZE (ISC).
 *   - Enumeration (ChipCommon) base 0x18000000 and the chip-ID register at offset 0:
 *     brcmfmac include/soc.h SI_ENUM_BASE and chip.c (chipid at SI_ENUM_BASE + 0).
 *   - chip-ID field layout: brcmfmac include/chipcommon.h CID_* masks.
 *   - Asahi brcmfmac (linux@6ba0637d) chip.c brcmf_chip_enum_base(): every device uses
 *     SI_ENUM_BASE_DEFAULT 0x18000000; pcie.c firmware table: BCM4378 revisions 0..3
 *     (mask 0x0000000F) -> "4378B1" ("revision ID 3"), revisions >= 5 (mask
 *     0xFFFFFFE0) -> "4378B3"; revision 4 has no firmware.
 * Hardware confirmation is WBT002 (probe receipt); the probe fails closed on any other
 * chip ID.
 */
#ifndef BCM_CHIP_H
#define BCM_CHIP_H

#include <stdint.h>

#define BCM_PCI_VENDOR_BROADCOM  0x14e4u
#define BCM4378_PCI_DEVICE_WLAN  0x4425u
#define BCM4378_PCI_DEVICE_BT    0x5f69u
#define BCM4378_CHIP_ID          0x4378u

#define BCM_PCIE_CFG_BAR0_WINDOW 0x80u
#define BCM_PCIE_BAR0_WINDOW_SIZE 0x1000u
#define BCM_SI_ENUM_BASE         0x18000000u
#define BCM_CC_REG_CHIPID        0x0u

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

/* 0 when the word is a plausible BCM4378 chip ID (not all-ones / all-zero bus noise). */
static inline int bcm_chipid_check_4378(uint32_t raw)
{
    if (raw == 0u || raw == 0xffffffffu)
        return -1;
    return bcm_chipid_decode(raw).id == BCM4378_CHIP_ID ? 0 : -1;
}

/* macOS firmware directory stepping ("C-4378__s-<dir>") for a BCM4378 chip revision,
 * NULL when brcmfmac has no firmware for it. */
static inline const char *bcm4378_wlan_rev_dir(unsigned rev)
{
    if (rev <= 3u)
        return "B1";
    if (rev >= 5u)
        return "B3";
    return (const char *)0;
}

#endif
