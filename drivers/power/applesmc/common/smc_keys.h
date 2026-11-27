/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_KEYS_H
#define APPLE_SMC_KEYS_H
/*
 * Read-only SMC key access for a user-mode diagnostic tool (PWR10, GPU thermal step 0).
 *
 * The operations are: the key count, the key name at an index, the key info (type, size,
 * flags), and a read. Nothing here can express a write: the client's command allow-list
 * (smc_client.c command_allowed) only builds READ_KEY, GET_KEY_INFO and GET_KEY_BY_INDEX.
 *
 * Reads are limited to the sensor classes: T (temperature), P (power), V (voltage), I (current),
 * B (battery), plus "#KEY". Names, info and counts are harmless and open to any key.
 *
 * Live mode (no shared buffer) can read 1..4 bytes and the key names, but not the key info:
 * GET_KEY_INFO answers in the shared buffer. A caller then supplies a type hint for decoding.
 */
#include "smc_client.h"

#define SMC_TYPE_SP78 SMC_KEY4('s', 'p', '7', '8')

enum smc_kop {
    SMC_KOP_COUNT = 1,    /* cached #KEY count; reads #KEY only if the cache is empty */
    SMC_KOP_BY_INDEX = 2, /* GET_KEY_BY_INDEX */
    SMC_KOP_INFO = 3,     /* GET_KEY_INFO (needs the shared buffer) */
    SMC_KOP_READ = 4      /* READ_KEY, sensor classes only */
};

/* Why a request was not sent to the SMC (SMC_KR_SMC: it was sent; see status/result). */
enum smc_krefusal {
    SMC_KR_OK = 0,
    SMC_KR_BAD_OP = 1,
    SMC_KR_BAD_SIZE = 2,     /* size 0, > SMC_KEY_MAX_DATA, or > 4 without a shared buffer */
    SMC_KR_NOT_ALLOWED = 3,  /* read of a key outside the sensor classes */
    SMC_KR_NO_SHMEM = 4,     /* key info needs the shared buffer (live mode) */
    SMC_KR_RANGE = 5,        /* index >= key count */
    SMC_KR_NOT_READY = 6,    /* session not READY */
    SMC_KR_SMC = 7,          /* the SMC answered with an error, or did not answer */
    SMC_KR_RATE = 8,         /* rate cap reached: nothing was sent */
    SMC_KR_DISABLED = 9      /* key path disabled for this start after a timeout */
};

#define SMC_KEY_MAX_DATA 32u
/* Rate cap for the whole key path: SMC_KEY_RATE_PER_S commands per second, burst of the same
 * size. The battery poll already sends 24 reads back to back every 5 s (EXP2793: 0 timeouts in
 * 676 commands) and the live start sends 52; 25/s stays at that measured order. */
#define SMC_KEY_RATE_PER_S 25u

struct smc_key_req {
    smc_u32 op;        /* enum smc_kop */
    smc_u32 index;     /* SMC_KOP_BY_INDEX */
    smc_key key;       /* SMC_KOP_INFO / SMC_KOP_READ */
    smc_u32 size;      /* SMC_KOP_READ: bytes to read */
    smc_u32 type_hint; /* SMC_KOP_READ: FourCC used to decode when no key info exists (0: none) */
};

enum smc_type_source { SMC_TS_NONE = 0, SMC_TS_KEY_INFO = 1, SMC_TS_HINT = 2 };

struct smc_key_resp {
    smc_u32 refusal;   /* enum smc_krefusal */
    smc_u32 status;    /* enum smc_status of the SMC command (0 when none was sent) */
    smc_u32 result;    /* SMC result byte of a failed command (0x84: no such key) */
    smc_u32 count;     /* SMC_KOP_COUNT */
    smc_key key;       /* the key read, described or found at the index */
    smc_u32 size;      /* SMC_KOP_INFO: declared size; SMC_KOP_READ: bytes returned */
    smc_u32 type;      /* key-info type, or the hint used for decoding */
    smc_u32 type_source;
    smc_u32 flags;     /* key-info flags (0x80 read, 0x40 write, 0x10 function) */
    smc_u32 decoded;   /* 1: milli is valid */
    smc_s64 milli;     /* value * 1000 in the key's own unit (degC, W, V, A, ...) */
    smc_u8 data[SMC_KEY_MAX_DATA];
};

struct smc_keypath {
    smc_u64 last_us;
    smc_u32 tokens;      /* whole commands available */
    smc_u32 frac_us;     /* microseconds not yet turned into a token */
    int disabled;        /* a request failed by timeout: refuse until resume_us / the next start */
    smc_u32 requests, commands, refused;
    smc_u32 timeouts;    /* absent replies on this path, a recovered READ retry's included */
    smc_u32 retries_ok;  /* READs whose one retry got its reply (0.1.0.21): not failures */
    smc_u32 smc_errors;  /* SMC error answers on this path (absent keys, size probes); kept out of
                          * the client's runtime Errors, which the battery gates read */
    smc_u64 holdoff_us;  /* 0: a timeout disables the path until the next start (PWR10 tool path);
                          * else: refuse for holdoff_us, then retry (PWR11 thermal path) */
    smc_u64 resume_us;
    smc_u32 holdoffs, resumes;
};

/* Sensor classes and "#KEY". */
int smc_key_read_allowed(smc_key key);
/* value * 1000 for flt, ioft, sp78, ui8/16/32/64, si8/16/32/64, flag. The size must be the
 * type's size. ch8*, hex_ and unknown types: SMC_E_INVAL. Saturates instead of overflowing. */
enum smc_status smc_decode_milli(smc_u32 type, const smc_u8 *b, smc_u32 size, smc_s64 *milli);

void smc_keypath_init(struct smc_keypath *kp, smc_u64 now_us);
/* PWR11: after a timeout, refuse for `holdoff_us` and then retry instead of disabling for good. */
void smc_keypath_set_holdoff(struct smc_keypath *kp, smc_u64 holdoff_us);
/* Token bucket; returns 1 and takes `cost` tokens, or 0 and takes nothing. */
int smc_keypath_take(struct smc_keypath *kp, smc_u64 now_us, smc_u32 cost);
/* One request. The caller holds the lock that serializes the client (battery poll included). */
void smc_keypath_do(struct smc_keypath *kp, struct smc_client *c, smc_u64 now_us,
                    const struct smc_key_req *req, struct smc_key_resp *resp);

#endif
