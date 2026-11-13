/* SPDX-License-Identifier: MIT */
/*
 * Chip table, version BCM_CHIP_TABLE_VERSION.  Values only, no code copied; sources are
 * the read-only reference copies of Asahi Linux linux@6ba0637d:
 *   chip/PCI IDs        brcm80211/include/brcm_hw_ids.h; bluetooth/hci_bcm4377.c
 *   enum_base           brcmfmac/chip.c brcmf_chip_enum_base() (SI_ENUM_BASE_DEFAULT)
 *   tcm_rambase         brcmfmac/chip.c brcmf_chip_tcm_rambase()
 *   wlan_otp            brcmfmac/pcie.c brcmf_pcie_read_otp()
 *   steppings           brcmfmac/pcie.c brcmf_pcie_fwnames[] (BRCMF_FW_ENTRY masks)
 *   bt                  bluetooth/hci_bcm4377.c bcm4377_hw_variants[]
 * Hardware-validated rows: none yet (BCM4378 is checked by WBT002 on J313).
 * BCM4377 (T2 Intel Macs) is deliberately absent: not an Apple-Silicon machine.
 */
#include "bcm_chip.h"

static const bcm_chip_desc chips[] = {
    {
        /* M1 machines (t8103) */
        .chip_id = 0x4378u, .wlan_pci_device = 0x4425u, .bt_pci_device = 0x5f69u,
        .enum_base = 0x18000000u, .tcm_rambase = 0x352000u,
        .wlan_otp = {BCM_CORE_GCI, 0x1120u, 0x170u},
        .bt = {0x4120u, 0x18002000u, 0x1810a000u, 0x18107000u, 0u},
        .n_steppings = 2,
        .steppings = {{0x0000000fu, "B1"}, {0xffffffe0u, "B3"}},
    },
    {
        /* M1 Pro/Max and later (t600x, t603x per Asahi DTS) */
        .chip_id = 0x4387u, .wlan_pci_device = 0x4433u, .bt_pci_device = 0x5f71u,
        .enum_base = 0x18000000u, .tcm_rambase = 0x740000u,
        .wlan_otp = {BCM_CORE_GCI, 0x113cu, 0x170u},
        .bt = {0x413cu, 0x18002000u, 0x18109000u, 0x18106000u, 0u},
        .n_steppings = 1,
        .steppings = {{0xffffffffu, "C2"}},
    },
    {
        /* t602x j414/j416, t8122 per Asahi DTS */
        .chip_id = 0x4388u, .wlan_pci_device = 0x4434u, .bt_pci_device = 0x5f72u,
        .enum_base = 0x18000000u, .tcm_rambase = 0x200000u,
        .wlan_otp = {BCM_CORE_GCI, 0x115cu, 0x150u},
        .bt = {0x415cu, 0x18002000u, 0x18109000u, 0x18106000u, 0x200000u},
        .n_steppings = 2,
        .steppings = {{0x0000000fu, "B0"}, {0xfffffff0u, "C0"}},
    },
};

#define NCHIPS (sizeof(chips) / sizeof(chips[0]))

const bcm_chip_desc *bcm_chip_table(size_t *count)
{
    if (count)
        *count = NCHIPS;
    return chips;
}

const bcm_chip_desc *bcm_chip_by_id(uint16_t chip_id)
{
    for (size_t i = 0; i < NCHIPS; i++)
        if (chips[i].chip_id == chip_id)
            return &chips[i];
    return NULL;
}

const bcm_chip_desc *bcm_chip_by_wlan_device(uint16_t pci_device)
{
    for (size_t i = 0; i < NCHIPS; i++)
        if (chips[i].wlan_pci_device == pci_device)
            return &chips[i];
    return NULL;
}

const bcm_chip_desc *bcm_chip_by_bt_device(uint16_t pci_device)
{
    for (size_t i = 0; i < NCHIPS; i++)
        if (chips[i].bt_pci_device == pci_device)
            return &chips[i];
    return NULL;
}

const char *bcm_chip_stepping(const bcm_chip_desc *chip, unsigned rev)
{
    if (!chip || rev >= 32u)
        return NULL;
    for (size_t i = 0; i < chip->n_steppings && i < BCM_CHIP_MAX_STEPPINGS; i++)
        if (chip->steppings[i].rev_mask & (1u << rev))
            return chip->steppings[i].stepping;
    return NULL;
}

int bcm_chipid_check(const bcm_chip_desc *chip, uint32_t raw)
{
    if (!chip || raw == 0u || raw == 0xffffffffu)
        return -1;
    return bcm_chipid_decode(raw).id == chip->chip_id ? 0 : -1;
}
