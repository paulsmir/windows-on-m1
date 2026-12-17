/* SPDX-License-Identifier: MIT */
/*
 * Broadcom BCM4377/4378/4387/4388 PCIe Bluetooth: wire contract ("Converged IPC",
 * layout version 1).
 *
 * Behaviour and layouts follow the Asahi Linux driver drivers/bluetooth/hci_bcm4377.c
 * (Copyright (C) The Asahi Linux Contributors, "GPL-2.0-only OR MIT", used under
 * the MIT option), tree linux@6ba0637d.  Everything here is OS independent: the
 * layouts are serialised byte by byte (little endian), never through packed structs,
 * so the same file builds for the Windows kernel and for host tests.
 *
 * Future merge point: drivers/wireless/common/bcm_types.h (same integer shim) and
 * bcm_fw.c (macOS firmware-name grammar, bcm_fw_select_bt) of the Wi-Fi line.
 */
#ifndef BCMBT_WIRE_H
#define BCMBT_WIRE_H

#include <stddef.h>
#if defined(_KERNEL_MODE)
typedef unsigned __int8 uint8_t;
typedef unsigned __int16 uint16_t;
typedef unsigned __int32 uint32_t;
typedef unsigned __int64 uint64_t;
typedef __int32 int32_t;
#else
#include <stdint.h>
#endif

/* ---- PCI configuration space (vendor specific) ------------------------------ */
#define BCMBT_PCIECFG_BAR0_WINDOW2        0x70u
#define BCMBT_PCIECFG_BAR0_CORE2_WINDOW1  0x74u
#define BCMBT_PCIECFG_BAR0_CORE2_WINDOW2  0x78u
#define BCMBT_PCIECFG_BAR0_WINDOW1        0x80u
#define BCMBT_PCIECFG_BAR2_WINDOW         0x84u
#define BCMBT_PCIECFG_SUBSYSTEM_CTRL      0x88u
#define BCMBT_PCIECFG_BAR0_CORE2_WINDOW1_DEFAULT 0x18011000u
#define BCMBT_PCIECFG_BAR2_WINDOW_DEFAULT        0x19000000u
#define BCMBT_SUBSYSTEM_CTRL_SET_BIT16    (1u << 16)
#define BCMBT_SUBSYSTEM_CTRL_BIT19        (1u << 19)

/* ---- BAR0 registers ---------------------------------------------------------- */
#define BCMBT_BAR0_FW_DOORBELL       0x140u
#define BCMBT_BAR0_RTI_CONTROL       0x144u
#define BCMBT_BAR0_SLEEP_CONTROL     0x150u
#define BCMBT_SLEEP_UNQUIESCE        0u
#define BCMBT_SLEEP_AWAKE            2u
#define BCMBT_SLEEP_QUIESCE          3u
#define BCMBT_BAR0_DOORBELL          0x174u
#define BCMBT_BAR0_HOST_WINDOW_LO    0x590u
#define BCMBT_BAR0_HOST_WINDOW_HI    0x594u
#define BCMBT_BAR0_HOST_WINDOW_SIZE  0x598u

/* ---- BAR2 registers (add bcmbt_chip.bar2_offset) ----------------------------- */
#define BCMBT_BAR2_CONTEXT_ADDR_HI   0x200450u
#define BCMBT_BAR2_BOOTSTAGE         0x200454u
#define BCMBT_BAR2_RTI_STATUS        0x20045cu
#define BCMBT_BAR2_FW_LO             0x200478u
#define BCMBT_BAR2_FW_HI             0x20047cu
#define BCMBT_BAR2_FW_SIZE           0x200480u
#define BCMBT_BAR2_CONTEXT_ADDR_LO   0x20048cu
#define BCMBT_BAR2_RTI_WINDOW_LO     0x200494u
#define BCMBT_BAR2_RTI_WINDOW_HI     0x200498u
#define BCMBT_BAR2_RTI_WINDOW_SIZE   0x20049cu

/* The device does DMA only inside one 32-bit window whose size is aligned down to
 * 0x200; every address handed to it must satisfy addr + len <= BCMBT_DMA_LIMIT. */
#define BCMBT_DMA_MASK   0xfffffe00u
#define BCMBT_DMA_LIMIT  0xfffffe00ull

#define BCMBT_BOOTSTAGE_ROM      0u
#define BCMBT_BOOTSTAGE_RUNNING  2u
#define BCMBT_RTI_MAX_OK         2u   /* a status above this is a firmware error */

#define BCMBT_TIMEOUT_MS       1000u
#define BCMBT_BOOT_TIMEOUT_MS  5000u
#define BCMBT_FLR_SETTLE_MS    100u   /* BAR access sooner than ~50 ms crashes the chip */

/* ---- OTP --------------------------------------------------------------------- */
#define BCMBT_OTP_SIZE           0xe0u
#define BCMBT_OTP_SYS_VENDOR     0x15u
#define BCMBT_OTP_CIS            0x80u
#define BCMBT_OTP_VENDOR_HDR     0x00000008u
#define BCMBT_OTP_MAX_PARAM_LEN  16u

/* ---- rings ------------------------------------------------------------------- */
#define BCMBT_N_XFER_RINGS        9u   /* the firmware refuses any other count */
#define BCMBT_N_COMPLETION_RINGS  6u
#define BCMBT_MAX_RING_SIZE       256u
#define BCMBT_RING_N_ENTRIES      128u
#define BCMBT_CONTROL_MSG_SIZE    0x34u
#define BCMBT_MAX_INPLACE_PAYLOAD (4u * 0xffu)
#define BCMBT_D2H_INITIAL_CREDIT  0xfu

#define BCMBT_XFER_ENTRY_SIZE        0x10u
#define BCMBT_COMPLETION_ENTRY_SIZE  0x10u
#define BCMBT_CONTEXT_SIZE           0x68u
#define BCMBT_RING_STATE_SIZE        60u
#define BCMBT_PERIPHERAL_INFO_SIZE   0x20u

enum { /* transfer ring ids, fixed in the firmware */
    BCMBT_XFER_CONTROL = 0, BCMBT_XFER_HCI_H2D = 1, BCMBT_XFER_HCI_D2H = 2,
    BCMBT_XFER_SCO_H2D = 3, BCMBT_XFER_SCO_D2H = 4, BCMBT_XFER_ACL_H2D = 5,
    BCMBT_XFER_ACL_D2H = 6,
};
enum { /* completion ring ids, fixed in the firmware */
    BCMBT_COMP_ACK_CONTROL = 0, BCMBT_COMP_ACK_HCI_ACL = 1, BCMBT_COMP_EVENT_HCI_ACL = 2,
    BCMBT_COMP_ACK_SCO = 3, BCMBT_COMP_EVENT_SCO = 4,
};
enum { /* doorbell indexes, fixed in the firmware */
    BCMBT_DB_CONTROL = 0, BCMBT_DB_HCI_H2D = 1, BCMBT_DB_HCI_D2H = 2,
    BCMBT_DB_ACL_H2D = 3, BCMBT_DB_ACL_D2H = 4, BCMBT_DB_SCO = 6,
};

#define BCMBT_ENTRY_FLAG_PAYLOAD_MAPPED     0x01u
#define BCMBT_ENTRY_FLAG_PAYLOAD_IN_FOOTER  0x02u
#define BCMBT_CREATE_FLAG_VIRTUAL  (1u << 7)
#define BCMBT_CREATE_FLAG_SYNC     (1u << 8)

enum {
    BCMBT_CTL_CREATE_XFER_RING = 1, BCMBT_CTL_CREATE_COMPLETION_RING = 2,
    BCMBT_CTL_DESTROY_XFER_RING = 3, BCMBT_CTL_DESTROY_COMPLETION_RING = 4,
};

/* transfer ring entry (0x10) */
#define BCMBT_XE_FLAGS    0u
#define BCMBT_XE_LEN      1u   /* le16 */
#define BCMBT_XE_PAYLOAD  4u   /* le64 */
#define BCMBT_XE_ID       12u  /* le16: generation << 8 | msgid */
/* completion ring entry (0x10) */
#define BCMBT_CE_FLAGS    0u
#define BCMBT_CE_RING_ID  2u   /* le16 */
#define BCMBT_CE_MSG_ID   4u   /* le16 */
#define BCMBT_CE_LEN      6u   /* le32 */
/* ring state block (60 bytes of le16) */
#define BCMBT_RS_COMP_HEAD  0u
#define BCMBT_RS_COMP_TAIL  12u
#define BCMBT_RS_XFER_HEAD  24u
#define BCMBT_RS_XFER_TAIL  42u
/* context (0x68) */
#define BCMBT_CTX_VERSION            0u
#define BCMBT_CTX_SIZE               2u
#define BCMBT_CTX_ENABLED_CAPS       4u
#define BCMBT_CTX_PERIPHERAL_INFO    8u
#define BCMBT_CTX_COMP_HEADS         16u
#define BCMBT_CTX_XFER_TAILS         24u
#define BCMBT_CTX_COMP_TAILS         32u
#define BCMBT_CTX_XFER_HEADS         40u
#define BCMBT_CTX_N_COMP             48u
#define BCMBT_CTX_N_XFER             50u
#define BCMBT_CTX_CTL_COMP_ADDR      52u
#define BCMBT_CTX_CTL_XFER_ADDR      60u
#define BCMBT_CTX_CTL_XFER_N         68u
#define BCMBT_CTX_CTL_COMP_N         70u
#define BCMBT_CTX_CTL_XFER_DB        72u
#define BCMBT_CTX_CTL_COMP_DB        74u
#define BCMBT_CTX_CTL_XFER_MSI       76u
#define BCMBT_CTX_CTL_COMP_MSI       78u
#define BCMBT_CTX_CTL_XFER_HDR       80u
#define BCMBT_CTX_CTL_XFER_FTR       81u
#define BCMBT_CTX_CTL_COMP_HDR       82u
#define BCMBT_CTX_CTL_COMP_FTR       83u
#define BCMBT_CTX_SCRATCH            88u
#define BCMBT_CTX_SCRATCH_SIZE       96u
/* The Asahi driver writes version 1 (its comment says 2); 1 is what runs. */
#define BCMBT_CTX_VERSION_VALUE      1u
#define BCMBT_CTX_CAPS_VALUE         2u

/* ---- HCI --------------------------------------------------------------------- */
#define BCMBT_HCI_MAX_EVENT   262u   /* 260 + 2 header (Linux HCI_MAX_EVENT_SIZE) */
#define BCMBT_HCI_MAX_ACL     1032u  /* 1024 + 4 + 4 header */
#define BCMBT_HCI_MAX_SCO     258u   /* 255 + 3 header */
#define BCMBT_HCI_OP_READ_BD_ADDR        0x1009u
#define BCMBT_HCI_OP_RESET               0x0c03u
#define BCMBT_HCI_OP_VS_SET_BDADDR       0xfc01u
#define BCMBT_HCI_OP_VS_CALIBRATION      0xfd97u
#define BCMBT_HCI_OP_VS_PTB_4377         0xfd98u   /* whole file in one command */
#define BCMBT_HCI_OP_VS_PTB_4378         0xfe0du   /* chunked */
#define BCMBT_CAL_CHUNK   0xe6u
#define BCMBT_PTB_CHUNK   0xcfu
#define BCMBT_CAL_PARAM_LEN  (3u + BCMBT_CAL_CHUNK)
#define BCMBT_PTB_PARAM_LEN  (2u + BCMBT_PTB_CHUNK)

static inline uint16_t bcmbt_get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}
static inline uint32_t bcmbt_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void bcmbt_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static inline void bcmbt_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void bcmbt_put64(uint8_t *p, uint64_t v)
{
    bcmbt_put32(p, (uint32_t)v); bcmbt_put32(p + 4, (uint32_t)(v >> 32));
}
static inline uint64_t bcmbt_get64(const uint8_t *p)
{
    return (uint64_t)bcmbt_get32(p) | ((uint64_t)bcmbt_get32(p + 4) << 32);
}

/* status codes shared by the common code */
enum {
    BCMBT_OK = 0,
    BCMBT_E_INVAL = -1,     /* caller contract violated */
    BCMBT_E_FULL = -2,      /* ring full or no message id */
    BCMBT_E_TOOBIG = -3,
    BCMBT_E_DMA = -4,       /* address outside the device's DMA window */
    BCMBT_E_PROTO = -5,     /* device data violates the wire contract */
    BCMBT_E_TIMEOUT = -6,
    BCMBT_E_NOENT = -7,
};

#endif
