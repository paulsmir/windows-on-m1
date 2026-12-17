/* SPDX-License-Identifier: MIT */
/*
 * BCM4377-family Bluetooth: chip table, OTP parsing, firmware-name check, HCI command
 * framing, vendor setup (Taurus calibration, PTB), BD address, BthX packet framing.
 * Behaviour follows Asahi hci_bcm4377.c (MIT option) and asahi-installer
 * asahi_firmware/bluetooth.py (MIT).  OS independent; no allocation.
 */
#ifndef BCMBT_HCI_H
#define BCMBT_HCI_H

#include "bcmbt_wire.h"

/* ---- per-chip data (PORTABILITY: one row per chip, nothing chip specific in code) */
typedef struct bcmbt_chip {
    uint16_t pci_device;          /* PCI device id of the BT function */
    uint16_t id;                  /* 0x4378 */
    uint32_t otp_offset;          /* in BAR0 */
    uint32_t bar0_window1;
    uint32_t bar0_window2;
    uint32_t bar0_core2_window2;  /* 0 = not programmed */
    uint32_t bar2_offset;
    uint8_t clear_subsys_bit19;
    uint8_t disable_aspm;
    uint16_t ptb_opcode;          /* BCMBT_HCI_OP_VS_PTB_4377 (whole) or _4378 (chunked) */
    /* calibration: 0 none; 1 bf blob for listed steppings else plain; 2 always bf */
    uint8_t cal_mode;
    const char *bf_steppings;     /* space separated, lower case, e.g. "b1 b3" */
    uint32_t quirks;              /* BCMBT_Q_* */
} bcmbt_chip;

#define BCMBT_Q_BROKEN_MWS_TRANSPORT   0x1u
#define BCMBT_Q_BROKEN_LE_CODED        0x2u
#define BCMBT_Q_FIXUP_LE_EXT_ADV_PHY   0x4u
#define BCMBT_Q_BROKEN_EXT_SCAN        0x8u

const bcmbt_chip *bcmbt_chip_by_pci(uint16_t pci_device);

/* PCI config writes the driver must issue after FLR (+ settle) and before BAR access. */
typedef struct bcmbt_cfg_write { uint16_t offset; uint32_t value; } bcmbt_cfg_write;
/* Fills up to 5 writes (window programming) and returns the count; the subsystem
 * control register is read-modify-write: see bcmbt_subsys_ctrl. */
unsigned bcmbt_cfg_windows(const bcmbt_chip *c, bcmbt_cfg_write out[5]);
uint32_t bcmbt_subsys_ctrl(const bcmbt_chip *c, uint32_t current);

/* ---- OTP ------------------------------------------------------------------------ */
typedef struct bcmbt_otp {
    char stepping[BCMBT_OTP_MAX_PARAM_LEN];  /* lower case, "b1" */
    char vendor[BCMBT_OTP_MAX_PARAM_LEN];    /* "u", "m", "a" */
} bcmbt_otp;

/* Parses the BCMBT_OTP_SIZE bytes read from BAR0 + otp_offset.  BCMBT_E_NOENT when no
 * SYS_VENDOR record exists, BCMBT_E_PROTO when one is malformed. */
int bcmbt_otp_parse(const uint8_t *otp, size_t size, bcmbt_otp *out);

/* Maps an OTP vendor letter to the token used in macOS BT firmware names (MUR, USI,
 * AMKOR); NULL when unknown. */
const char *bcmbt_vendor_token(const char *otp_vendor);

/* Checks that a macOS BT firmware file name (base name, e.g.
 * "BCM4378B1_..._PCIE_macOS_Shikoku_OS_USI_20241009.bin") belongs to this chip,
 * stepping, board ("shikoku", from the ADT /arm-io/wlan module-instance) and vendor.
 * Returns BCMBT_OK or BCMBT_E_NOENT.  The extension is ".bin" or ".ptb". */
int bcmbt_fw_name_matches(const char *name, uint16_t chip_id, const char *stepping,
                          const char *board, const char *otp_vendor, const char *ext);

/* ---- HCI commands --------------------------------------------------------------- */
/* Raw HCI command (no H4 byte): opcode le16, plen, params. Returns total or E_TOOBIG. */
int bcmbt_hci_cmd(uint8_t *out, size_t cap, uint16_t opcode, const uint8_t *params, uint8_t plen);

typedef struct bcmbt_cmd_status {
    int is_complete;      /* 1: Command Complete (0x0e); 0: Command Status (0x0f) */
    uint8_t ncmd;         /* Num_HCI_Command_Packets */
    uint16_t opcode;
    uint8_t status;       /* first return parameter, or the status of 0x0f */
    const uint8_t *ret;   /* return parameters after status (complete only) */
    uint8_t ret_len;
} bcmbt_cmd_status;

/* Parses a raw HCI event (no H4 byte).  Returns 1 when it is Command Complete/Status,
 * 0 for any other event, BCMBT_E_PROTO when malformed. */
int bcmbt_hci_parse_cmd_event(const uint8_t *ev, size_t len, bcmbt_cmd_status *out);

/* ---- vendor setup ---------------------------------------------------------------- */
/* Chooses the Taurus blob for this chip/stepping: 0 = plain, 1 = beamforming,
 * -1 = chip sends no calibration. */
int bcmbt_cal_select(const bcmbt_chip *c, const char *stepping);

/* Number of commands needed to send `size` bytes in chunks of `chunk`. */
size_t bcmbt_chunks(size_t size, size_t chunk);

/* Calibration command i of n (opcode 0xfd97): params = 0x03, blocks_left le16, data
 * zero padded to BCMBT_CAL_CHUNK; always BCMBT_CAL_PARAM_LEN bytes of parameters. */
int bcmbt_cal_cmd(uint8_t *out, size_t cap, const uint8_t *blob, size_t size, size_t i);

/* PTB command i of n (opcode 0xfe0d): params = blocks_left le16, data zero padded to
 * BCMBT_PTB_CHUNK.  For a whole-file chip (0xfd98) i must be 0 and size <= 255. */
int bcmbt_ptb_cmd(const bcmbt_chip *c, uint8_t *out, size_t cap, const uint8_t *ptb, size_t size,
                  size_t i);

/* PTB failure policy (Asahi): the 4377 whole-file command may fail and is ignored; a
 * chunked PTB failure aborts setup. */
int bcmbt_ptb_failure_fatal(const bcmbt_chip *c);

/* ---- BD address -------------------------------------------------------------------- */
/* True when the controller reports the Broadcom default address 93:76:00:xx:<id lo>:<id hi>
 * (little-endian wire order b[0..5]) - then the platform address must be set. */
int bcmbt_bdaddr_is_default(const bcmbt_chip *c, const uint8_t wire[6]);
/* ADT /chosen mac-address-bluetooth0 is in display order; HCI uses reversed order. */
void bcmbt_bdaddr_from_adt(const uint8_t adt[6], uint8_t wire[6]);
/* Validates a platform address: not all zero, not broadcast, not multicast (bit 0 of
 * the first display byte), not the chip default. */
int bcmbt_bdaddr_usable(const bcmbt_chip *c, const uint8_t adt[6]);

/* ---- BthX framing (bthxddi.h, BTHX_HCI_READ_WRITE_CONTEXT, pack 1) ------------------ */
#define BTHX_TYPE_COMMAND 0x01u
#define BTHX_TYPE_ACL     0x02u
#define BTHX_TYPE_EVENT   0x04u
#define BTHX_CTX_HDR      5u      /* ULONG DataLen; UCHAR Type; */

/* Validates a WRITE_HCI context (in, in_len) and returns the HCI packet: command or
 * ACL only, DataLen consistent with in_len and with the packet's own length field,
 * and within the ring limits.  BCMBT_OK, BCMBT_E_INVAL or BCMBT_E_TOOBIG. */
int bthx_write_parse(const uint8_t *in, size_t in_len, uint8_t *type, const uint8_t **pkt,
                     uint32_t *pkt_len);

/* Fills a READ_HCI output buffer; returns bytes written (Information) or E_TOOBIG. */
int bthx_read_fill(uint8_t *out, size_t cap, uint8_t type, const uint8_t *pkt, uint32_t len);

/* Validates a device-to-host packet before it reaches BthPort: an event's length byte
 * must match, an ACL header's length must match.  BCMBT_OK or BCMBT_E_PROTO. */
int bcmbt_d2h_validate(uint8_t type, const uint8_t *pkt, uint32_t len);

/* BthX MaxAclTransferInSize.  Measured (EXP2587): BthMini reads ACL with 5 + 1024 bytes,
 * i.e. the value bounds the whole HCI ACL packet (header + payload) it can take; what
 * BthPort derives from it for HCI_Host_Buffer_Size is receipted since 0.0.12.0
 * (HostAclLen).  The device-side receive buffer is 1032 bytes (Linux HCI_MAX_FRAME_SIZE +
 * header). */
#define BCMBT_MAX_ACL_IN  1024u

#endif
