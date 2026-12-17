/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_PROTO_H
#define APPLE_SMC_PROTO_H
/*
 * Apple SMC endpoint protocol (RTKit endpoint 0x20), written from the observable
 * behaviour documented by:
 *   - Asahi Linux drivers/mfd/macsmc.c, include/linux/mfd/macsmc.h
 *     (GPL-2.0-only OR MIT; used here under the MIT option, Copyright The Asahi Linux Contributors)
 *   - m1n1 src/smc.c and proxyclient m1n1/fw/smc.py (MIT, this tree)
 * Design: docs/drivers/power/PWR1_DESIGN.md section 1.1. No WDK dependency; host-tested.
 */
#if defined(_KERNEL_MODE)
#include <ntddk.h>
typedef UCHAR smc_u8; typedef USHORT smc_u16; typedef ULONG smc_u32; typedef ULONGLONG smc_u64;
typedef CHAR smc_s8; typedef SHORT smc_s16; typedef LONG smc_s32; typedef LONGLONG smc_s64;
#else
#include <stdint.h>
#include <stddef.h>
typedef uint8_t smc_u8; typedef uint16_t smc_u16; typedef uint32_t smc_u32; typedef uint64_t smc_u64;
typedef int8_t smc_s8; typedef int16_t smc_s16; typedef int32_t smc_s32; typedef int64_t smc_s64;
#endif

#if defined(_MSC_VER)
#define SMC_INLINE static __inline
#else
#define SMC_INLINE static inline
#endif

typedef smc_u32 smc_key; /* FourCC "ABCD" == 0x41424344 (natural order, as the SMC sorts keys) */

#define SMC_KEY4(a, b, c, d) \
    ((smc_key)(((smc_u32)(smc_u8)(a) << 24) | ((smc_u32)(smc_u8)(b) << 16) | \
               ((smc_u32)(smc_u8)(c) << 8) | (smc_u32)(smc_u8)(d)))

#define SMC_ENDPOINT 0x20u
#define SMC_MAX_DATA 255u

#define SMC_MSG_READ_KEY 0x10u
#define SMC_MSG_WRITE_KEY 0x11u
#define SMC_MSG_GET_KEY_BY_INDEX 0x12u
#define SMC_MSG_GET_KEY_INFO 0x13u
#define SMC_MSG_INITIALIZE 0x17u
#define SMC_MSG_NOTIFICATION 0x18u
#define SMC_MSG_RW_KEY 0x20u

/* Key-info flags (Asahi APPLE_SMC_READABLE/WRITABLE/FUNCTION). */
#define SMC_KEYFLAG_READ 0x80u
#define SMC_KEYFLAG_WRITE 0x40u
#define SMC_KEYFLAG_FUNCTION 0x10u

enum smc_status {
    SMC_OK = 0,
    SMC_E_INVAL = 1,       /* bad argument / size */
    SMC_E_POLICY = 2,      /* write refused by the write policy */
    SMC_E_ID = 3,          /* reply id does not match the outstanding command */
    SMC_E_RESULT = 4,      /* SMC returned a non-zero result */
    SMC_E_SIZE = 5,        /* SMC returned a different size than requested */
    SMC_E_NOT_REPLY = 6    /* message is a notification, not a reply */
};

/* Encode a 4-character string ("B0AV") into a key; returns 0 for invalid input
 * (a NUL inside the first four characters or a non-printable byte). */
smc_key smc_key_from_str(const char *s);
/* Writes 4 characters and a NUL into out[5]. Non-printable bytes become '?'. */
void smc_key_to_str(smc_key key, char out[5]);
/* GET_KEY_BY_INDEX returns the key byte-swapped in the reply value (Asahi swab32). */
smc_key smc_key_from_index_reply(smc_u32 reply_value);

/* Message builders. `id` is the 4-bit rolling id. Return 0 on invalid arguments. */
smc_u64 smc_msg_initialize(smc_u8 id);
smc_u64 smc_msg_read(smc_u8 id, smc_key key, smc_u32 size);
smc_u64 smc_msg_key_info(smc_u8 id, smc_key key);
smc_u64 smc_msg_key_by_index(smc_u8 id, smc_u32 index);

/*
 * Write policy. WRITE_KEY and RW_KEY can only be built through these functions, and
 * only for keys in the policy's allow-list. The v1 policy (PWR1 section 3.3) has an
 * EMPTY allow-list: the driver is read-only.
 */
struct smc_write_policy {
    const smc_key *allowed;
    smc_u32 count;
};
extern const struct smc_write_policy smc_policy_read_only;
int smc_policy_allows(const struct smc_write_policy *p, smc_key key);
/* Returns 0 (no message) when the policy refuses the key; *status gets SMC_E_POLICY. */
smc_u64 smc_msg_write(const struct smc_write_policy *p, smc_u8 id, smc_key key, smc_u32 size,
                      enum smc_status *status);
smc_u64 smc_msg_rw(const struct smc_write_policy *p, smc_u8 id, smc_key key, smc_u32 wsize,
                   smc_u32 rsize, enum smc_status *status);

/* Field access. */
SMC_INLINE smc_u8 smc_msg_cmd(smc_u64 m) { return (smc_u8)(m & 0xffu); }
SMC_INLINE smc_u8 smc_msg_id(smc_u64 m) { return (smc_u8)((m >> 12) & 0xfu); }
SMC_INLINE smc_u32 smc_msg_size(smc_u64 m) { return (smc_u32)((m >> 16) & 0xffu); }
SMC_INLINE smc_u32 smc_msg_wsize(smc_u64 m) { return (smc_u32)((m >> 24) & 0xffu); }
SMC_INLINE smc_u32 smc_msg_arg(smc_u64 m) { return (smc_u32)(m >> 32); }
/* Is this message one that changes SMC state (key write)? */
SMC_INLINE int smc_msg_is_write(smc_u64 m)
{
    return smc_msg_cmd(m) == SMC_MSG_WRITE_KEY || smc_msg_cmd(m) == SMC_MSG_RW_KEY;
}

struct smc_reply {
    smc_u8 result;
    smc_u8 id;
    smc_u16 size;
    smc_u32 value;
};
void smc_reply_decode(smc_u64 m, struct smc_reply *r);
SMC_INLINE int smc_reply_is_notification(smc_u64 m) { return (m & 0xffu) == SMC_MSG_NOTIFICATION; }
/*
 * Check a reply against the outstanding command: id, result and (for reads) size.
 * For reads of <= 4 bytes the payload is copied from the reply value into data[];
 * larger reads must be copied from the shared buffer by the caller.
 */
enum smc_status smc_reply_check(smc_u64 reply, smc_u8 expected_id, smc_u32 expected_size,
                                smc_u8 *data, smc_u32 data_size);

/* Key info: 6 bytes in the shared buffer: size, type FourCC (big-endian), flags. */
struct smc_key_info {
    smc_u8 size;
    smc_u32 type; /* FourCC, e.g. SMC_KEY4('u','i','1','6') */
    smc_u8 flags;
};
void smc_key_info_decode(const smc_u8 buf[6], struct smc_key_info *info);

#define SMC_TYPE_UI8 SMC_KEY4('u', 'i', '8', ' ')
#define SMC_TYPE_UI16 SMC_KEY4('u', 'i', '1', '6')
#define SMC_TYPE_UI32 SMC_KEY4('u', 'i', '3', '2')
#define SMC_TYPE_UI64 SMC_KEY4('u', 'i', '6', '4')
#define SMC_TYPE_SI8 SMC_KEY4('s', 'i', '8', ' ')
#define SMC_TYPE_SI16 SMC_KEY4('s', 'i', '1', '6')
#define SMC_TYPE_SI32 SMC_KEY4('s', 'i', '3', '2')
#define SMC_TYPE_SI64 SMC_KEY4('s', 'i', '6', '4')
#define SMC_TYPE_FLAG SMC_KEY4('f', 'l', 'a', 'g')
#define SMC_TYPE_FLT SMC_KEY4('f', 'l', 't', ' ')
#define SMC_TYPE_CH8 SMC_KEY4('c', 'h', '8', '*')
#define SMC_TYPE_HEX SMC_KEY4('h', 'e', 'x', '_')
#define SMC_TYPE_IOFT SMC_KEY4('i', 'o', 'f', 't')

/* Rolling id allocator: 4 bits, never returns an id still outstanding. */
struct smc_ids {
    smc_u8 next;
    smc_u16 outstanding; /* bitmap */
    smc_u16 timed_out;   /* outstanding ids whose command timed out */
};
int smc_id_alloc(struct smc_ids *ids, smc_u8 *id); /* 0 when all 16 are outstanding */
void smc_id_release(struct smc_ids *ids, smc_u8 id);

#endif
