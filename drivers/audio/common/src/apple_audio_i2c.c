/* Apple I2C polled transfer sequence (see apple_audio_i2c.h). */
#include "apple_audio_i2c.h"

static void Zero(struct aa_i2c_info *info)
{
    if (info) {
        info->smsta_clear = 0;
        info->smsta_after = 0;
        info->wait_us = 0;
        info->rx0 = 0;
        info->reset = 0;
        info->result = AA_I2CR_OK;
    }
}

static int Done(struct aa_i2c_info *info, int result)
{
    if (info)
        info->result = result;
    return result;
}

int AaI2cReset(const struct aa_i2c_bus *bus)
{
    if (!bus || !bus->ctl)
        return AA_I2CR_BADARG;
    bus->wr(bus->ctx, AA_I2C_REG_IMASK, 0);
    bus->wr(bus->ctx, AA_I2C_REG_CTL, bus->ctl);
    bus->wr(bus->ctx, AA_I2C_REG_SMSTA, 0xffffffffu);
    return AA_I2CR_OK;
}

int AaI2cClear(const struct aa_i2c_bus *bus, uint32_t *smsta, uint32_t *reset)
{
    uint64_t t0 = bus->now_us(bus->ctx);
    uint32_t st;

    if (reset)
        *reset = 0;
    for (;;) {
        st = bus->rd(bus->ctx, AA_I2C_REG_SMSTA);
        if (!(st & (AA_I2C_SMSTA_XIP | AA_I2C_SMSTA_JAM)))
            break;
        if (bus->now_us(bus->ctx) - t0 >= AA_I2C_WAIT_US) {
            if (smsta)
                *smsta = st;
            return AA_I2CR_STUCK; /* Linux: "Bus is still stuck" -> -EIO */
        }
        bus->stall_us(bus->ctx, AA_I2C_STEP_US);
    }
    if (smsta)
        *smsta = st;
    if ((st & AA_I2C_SMSTA_CLEAR_RESET) || !(st & AA_I2C_SMSTA_MTE)) {
        (void)AaI2cReset(bus); /* flushes both FIFOs: a stale RX byte is never read as data */
        if (reset)
            *reset = 1;
    }
    bus->wr(bus->ctx, AA_I2C_REG_SMSTA, st);
    return AA_I2CR_OK;
}

/* Wait for the end of the transfer (XEN && !XIP, kept as before); errors include TOM. */
static int WaitDone(const struct aa_i2c_bus *bus, struct aa_i2c_info *info)
{
    uint64_t t0 = bus->now_us(bus->ctx);
    uint32_t st = 0;
    int timed_out = 0;

    for (;;) {
        st = bus->rd(bus->ctx, AA_I2C_REG_SMSTA);
        if ((st & AA_I2C_SMSTA_XEN) && !(st & AA_I2C_SMSTA_XIP))
            break;
        if (bus->now_us(bus->ctx) - t0 >= AA_I2C_WAIT_US) {
            timed_out = 1;
            break;
        }
        bus->stall_us(bus->ctx, AA_I2C_STEP_US);
    }
    if (info) {
        info->smsta_after = st;
        info->wait_us = (uint32_t)(bus->now_us(bus->ctx) - t0);
    }
    bus->wr(bus->ctx, AA_I2C_REG_SMSTA, st);
    if (timed_out || (st & AA_I2C_SMSTA_DONE_ERRORS)) {
        (void)AaI2cReset(bus); /* as before: reset FIFOs and controller state, the caller fails closed */
        return timed_out ? AA_I2CR_TIMEOUT : AA_I2CR_ERROR;
    }
    return AA_I2CR_OK;
}

static int Begin(const struct aa_i2c_bus *bus, struct aa_i2c_info *info)
{
    uint32_t st = 0, reset = 0;
    int r = AaI2cClear(bus, &st, &reset);

    if (info) {
        info->smsta_clear = st;
        info->reset = reset;
    }
    return r;
}

int AaI2cXferWrite(const struct aa_i2c_bus *bus, uint8_t addr7, const uint8_t *data, uint32_t len,
                   struct aa_i2c_info *info)
{
    uint32_t words[AA_I2C_MAX_WRITE + 1];
    uint32_t n, i;
    int r;

    Zero(info);
    if (!bus || !bus->ctl)
        return Done(info, AA_I2CR_BADARG);
    n = AaI2cEncodeWrite(addr7, data, len, words, AA_I2C_MAX_WRITE + 1);
    if (!n)
        return Done(info, AA_I2CR_BADARG);
    r = Begin(bus, info);
    if (r)
        return Done(info, r);
    for (i = 0; i < n; i++)
        bus->wr(bus->ctx, AA_I2C_REG_MTXFIFO, words[i]);
    return Done(info, WaitDone(bus, info));
}

int AaI2cXferRead(const struct aa_i2c_bus *bus, uint8_t addr7, uint8_t reg, uint8_t *data, uint32_t len,
                  struct aa_i2c_info *info)
{
    uint32_t words[4];
    uint32_t n, i;
    int r;

    Zero(info);
    if (!bus || !bus->ctl || !data)
        return Done(info, AA_I2CR_BADARG);
    n = AaI2cEncodeRegRead(addr7, reg, len, words, 4);
    if (!n)
        return Done(info, AA_I2CR_BADARG);
    r = Begin(bus, info);
    if (r)
        return Done(info, r);
    for (i = 0; i < n; i++)
        bus->wr(bus->ctx, AA_I2C_REG_MTXFIFO, words[i]);
    r = WaitDone(bus, info);
    if (r)
        return Done(info, r);
    for (i = 0; i < len; i++) {
        uint32_t v = bus->rd(bus->ctx, AA_I2C_REG_MRXFIFO);
        if (info && i == 0)
            info->rx0 = v;
        if (v & AA_I2C_RX_EMPTY)
            return Done(info, AA_I2CR_RX_EMPTY);
        data[i] = (uint8_t)(v & 0xffu);
    }
    return Done(info, AA_I2CR_OK);
}
