/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * What atcphy.c needs from its surroundings: register access, delays, one
 * allocation, messages.  Plain C11 so that the Windows compiler takes it (the
 * m1n1 version of this file uses GNU statement expressions).
 */
#ifndef ATCPHY_COMPAT_H
#define ATCPHY_COMPAT_H

#include "atcphy.h"

/* Supplied by the platform.  Addresses are what atcphy_create() was given. */
u32 atcphy_read32(const volatile u8 *address);
void atcphy_write32(volatile u8 *address, u32 value);
void atcphy_delay(u32 us); /* at least that long */
void *atcphy_allocate(size_t size); /* zeroed, or NULL */
void atcphy_free(void *memory);
void atcphy_log(const char *format, ...);

typedef volatile u8 atcphy_reg_t;

#define BIT(x) (1u << (x))
#define GENMASK(msb, lsb) ((0xffffffffu >> (31 - (msb))) & (0xffffffffu << (lsb)))
#define ATCPHY_LSB(field) ((field) & (0u - (field)))
#define FIELD_PREP(field, value) (((u32)(value) * ATCPHY_LSB(field)) & (field))
#define FIELD_GET(field, value) (((u32)(value) & (field)) / ATCPHY_LSB(field))
#define ARRAY_SIZE(s) (sizeof(s) / sizeof((s)[0]))

#define readl(a) atcphy_read32(a)
#define writel(v, a) atcphy_write32((a), (u32)(v))
#define udelay(us) atcphy_delay(us)
#define fallthrough ((void)0)

#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef EBUSY
#define EBUSY 16
#endif
#ifndef ENODEV
#define ENODEV 19
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

#define dev_err(dev, ...) atcphy_log(__VA_ARGS__)
#define dev_warn(dev, ...) atcphy_log(__VA_ARGS__)
#define dev_info(dev, ...) atcphy_log(__VA_ARGS__)
#define dev_dbg(dev, ...) ((void)0)
#define lockdep_assert_held(l) ((void)(l))
#define guard(type) (void) /* the caller serialises all entry points */

static inline bool atcphy_warn(bool condition, const char *text)
{
    if (condition)
        atcphy_log("WARN %s\n", text);
    return condition;
}
#define WARN_ON_ONCE(condition) atcphy_warn(!!(condition), #condition)

/* (reg & ~clear) | set */
static inline void atcphy_rmw32(atcphy_reg_t *reg, u32 clear, u32 set)
{
    atcphy_write32(reg, (atcphy_read32(reg) & ~clear) | set);
}

/* Until (reg & mask) != 0 (set) or == 0 (!set): 0 or -ETIMEDOUT. */
static inline int atcphy_poll_bits(const atcphy_reg_t *reg, u32 mask, bool set,
                                   u32 step_us, u32 timeout_us)
{
    u32 spent = 0;

    for (;;) {
        if (((atcphy_read32(reg) & mask) != 0) == set)
            return 0;
        if (spent >= timeout_us)
            return -ETIMEDOUT;
        atcphy_delay(step_us);
        spent += step_us;
    }
}

struct apple_tunable {
    struct atcphy_tunable_set set;
};

static inline void apple_tunable_apply(atcphy_reg_t *base, const struct apple_tunable *t)
{
    u32 i;

    if (!t)
        return;
    for (i = 0; i < t->set.count; i++)
        atcphy_rmw32(base + t->set.entries[i].offset, t->set.entries[i].mask,
                     t->set.entries[i].value);
}

#endif
