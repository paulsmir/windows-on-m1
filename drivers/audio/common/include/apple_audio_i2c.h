/*
 * Apple (PA Semi derived) I2C controller: polled transfer sequence, shared by the Windows driver and the host
 * tests.  Register access goes through callbacks, so the host tests drive a controller model.
 *
 * Error handling follows Linux drivers/i2c/busses/i2c-pasemi-core.c (decision after EXP2691/H1s-2):
 *   - before every transfer, pasemi_smb_clear: wait (<= 100 ms) until SMSTA has neither XIP nor JAM; if any of
 *     MRNE, JMD, MTO, TOM, MTN, MTA is set or MTE is clear, reset the controller (CTL rewrite: the MRR/MTR strobes
 *     flush both FIFOs); then write the status back (W1C);
 *   - TOM (controller timeout, bit 6) is an error after the wait, as in pasemi_smb_waitready.
 * Kept as before (architect decision): the wait condition XEN && !XIP, and writing the whole SMSTA back.
 */
#pragma once

#include "apple_audio_hw.h" /* integer types for kernel and host builds */

#ifdef __cplusplus
extern "C" {
#endif

#define AA_I2C_SMSTA_JMD 0x02000000u
#define AA_I2C_SMSTA_JAM 0x01000000u
#define AA_I2C_SMSTA_MTO 0x00800000u
#define AA_I2C_SMSTA_MTA 0x00400000u
#define AA_I2C_SMSTA_MTN 0x00200000u
#define AA_I2C_SMSTA_MRNE 0x00080000u
#define AA_I2C_SMSTA_MTE 0x00010000u
#define AA_I2C_SMSTA_TOM 0x00000040u
/* Errors after a transfer: JMD JAM MTO MTA MTN (the former AA_I2C_SMSTA_ERRORS) + TOM. */
#define AA_I2C_SMSTA_DONE_ERRORS (AA_I2C_SMSTA_ERRORS | AA_I2C_SMSTA_TOM)
/* pasemi_smb_clear: any of these set (or MTE clear) before a transfer -> reset first. */
#define AA_I2C_SMSTA_CLEAR_RESET \
    (AA_I2C_SMSTA_MRNE | AA_I2C_SMSTA_JMD | AA_I2C_SMSTA_MTO | AA_I2C_SMSTA_TOM | AA_I2C_SMSTA_MTN | AA_I2C_SMSTA_MTA)

#define AA_I2C_WAIT_US 100000u /* transfer and clear bound (Linux PASEMI_TRANSFER_TIMEOUT_MS 100) */
#define AA_I2C_STEP_US 10u

enum aa_i2c_result {
    AA_I2CR_OK = 0,
    AA_I2CR_TIMEOUT = -1,  /* no XEN within the bound */
    AA_I2CR_ERROR = -2,    /* XEN with an error bit (NACK, arbitration, timeouts, jam) */
    AA_I2CR_RX_EMPTY = -3, /* XEN without error but fewer bytes than asked */
    AA_I2CR_STUCK = -4,    /* XIP/JAM did not clear before the transfer */
    AA_I2CR_BADARG = -5,
};

struct aa_i2c_bus {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t off);
    void (*wr)(void *ctx, uint32_t off, uint32_t val);
    void (*stall_us)(void *ctx, uint32_t us);
    uint64_t (*now_us)(void *ctx);
    uint32_t ctl; /* AaI2cCtlValue(...) for this controller (0 = not configured) */
};

/* Per-transfer observation for receipts (no decision reads it). */
struct aa_i2c_info {
    uint32_t smsta_clear;  /* SMSTA read by the clear step (before the TX words) */
    uint32_t smsta_after;  /* SMSTA at the end of the wait */
    uint32_t wait_us;
    uint32_t rx0;          /* first MRXFIFO word (reads) */
    uint32_t reset;        /* 1 when the clear step reset the controller */
    int result;
};

/* IMASK 0, CTL = bus->ctl (with the FIFO strobes), SMSTA cleared.  BADARG when ctl is 0. */
int AaI2cReset(const struct aa_i2c_bus *bus);
/* pasemi_smb_clear.  OK or STUCK; `reset` set when a reset was needed. */
int AaI2cClear(const struct aa_i2c_bus *bus, uint32_t *smsta, uint32_t *reset);
/* One write transaction (START|addr, data..., last|STOP), 1..AA_I2C_MAX_WRITE bytes. */
int AaI2cXferWrite(const struct aa_i2c_bus *bus, uint8_t addr7, const uint8_t *data, uint32_t len,
                   struct aa_i2c_info *info);
/* Register read: START|addr, reg, START|addr|1, READ|STOP|len; `len` bytes into `data`. */
int AaI2cXferRead(const struct aa_i2c_bus *bus, uint8_t addr7, uint8_t reg, uint8_t *data, uint32_t len,
                  struct aa_i2c_info *info);

#ifdef __cplusplus
}
#endif
