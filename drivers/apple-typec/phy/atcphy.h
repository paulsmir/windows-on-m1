/* SPDX-License-Identifier: MIT */
/*
 * Apple Type-C PHY (ATC PHY) driver interface for m1n1.  The hardware
 * sequences in atcphy.c come from Asahi Linux (BSD-2-Clause option, see
 * that file); this header is the m1n1-side API.
 *
 * Nothing machine-specific is compiled into the logic: register bases,
 * tunables and eFuse trims are inputs (atcphy_adt.c reads them from the
 * Apple device tree); the hardware generation is chosen by the ADT
 * compatible from a table in atcphy_api.inc.
 *
 * Contract with the USB controller (Asahi dwc3-apple.c): the PHY must not
 * change mode while DWC3 drives the USB3 PIPE interface.  atcphy_set_mode()
 * refuses (-EBUSY) while the PIPE is switched to USB3; callers stop DWC3 and
 * call atcphy_usb3_power_off() first.  Callers serialise all entry points.
 */
#ifndef ATCPHY_H
#define ATCPHY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

typedef enum atcphy_public_mode {
    ATCPHY_MODE_OFF = 0,
    ATCPHY_MODE_USB2,
    ATCPHY_MODE_USB3,
    ATCPHY_MODE_USB3_DP, /* DP pin assignment D: 2 DP lanes + USB3 */
    ATCPHY_MODE_TBT,
    ATCPHY_MODE_USB4,
    ATCPHY_MODE_DP, /* DP pin assignments C/E: 4 DP lanes */
} atcphy_mode_t;

struct atcphy_tunable_entry {
    u32 offset; /* from the region base */
    u32 mask;
    u32 value;
};

struct atcphy_tunable_set {
    const struct atcphy_tunable_entry *entries;
    u32 count;
};

struct atcphy_tunables {
    struct atcphy_tunable_set axi2af;
    struct atcphy_tunable_set common_a; /* applied before axi2af */
    struct atcphy_tunable_set common_b; /* applied after axi2af */
    struct atcphy_tunable_set lane_usb3[2];
    struct atcphy_tunable_set lane_dp[2];
    struct atcphy_tunable_set lane_usb4[2];
};

struct atcphy_regs {
    u64 core;
    u64 axi2af;
    u64 usb2phy;
    u64 pipehandler;
    u64 lpdptx;
};

typedef struct apple_atcphy atcphy_dev_t;

/* True when the ADT compatible ("atc-phy,<soc>") has a generation entry. */
bool atcphy_supported(const char *compatible);

/* Creates the device; regs and tunables are referenced and must outlive
 * it.  NULL for an unsupported compatible or a missing region. */
atcphy_dev_t *atcphy_create(const char *name, const char *compatible,
                            const struct atcphy_regs *regs,
                            const struct atcphy_tunables *tunables);
void atcphy_destroy(atcphy_dev_t *dev);

/* Bootloader state cleanup (Linux probe_finalize): DWC3 held in reset,
 * USB2 and the PHY off, PIPE on the dummy backend. */
void atcphy_reset_to_off(atcphy_dev_t *dev);

/* Mode and orientation; -EBUSY while the USB3 PIPE is up. */
int atcphy_set_mode(atcphy_dev_t *dev, atcphy_mode_t mode, bool flipped);
atcphy_mode_t atcphy_get_mode(const atcphy_dev_t *dev);

/* USB side.  The order is the caller's (m1n1 hv_usb_typec: PHY_ON ->
 * USB2_PHY_HOST_MODE -> DWC3_RESET_DEASSERT -> CORE_INIT -> PIPE USB3 ->
 * XHCI_MAP); none of these runs another step implicitly except where the
 * Linux callback did (usb3_power_off also powers the PHY off). */
int atcphy_usb2_set_mode(atcphy_dev_t *dev, bool host);   /* while DWC3 is in reset */
int atcphy_usb3_set_mode(atcphy_dev_t *dev, bool host);   /* PIPE -> USB3 after core init */
int atcphy_usb3_power_off(atcphy_dev_t *dev);             /* PIPE -> dummy, PHY off */
void atcphy_dwc3_reset_assert(atcphy_dev_t *dev);         /* + PIPE dummy, USB2 PHY off */
void atcphy_dwc3_reset_deassert(atcphy_dev_t *dev);

/* DisplayPort side (DCP DPTX AP calls). */
u32 atcphy_dp_lanes(const atcphy_dev_t *dev);             /* 0, 2 or 4 */
int atcphy_dp_set_link_rate(atcphy_dev_t *dev, u32 mbps); /* 0/1620/2700/5400/8100 */

#endif
