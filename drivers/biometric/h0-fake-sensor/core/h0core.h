/*
 * h0core.h - portable logic of the H0 fake fingerprint sensor.
 *
 * H0 answers one question: does Windows Hello accept a sensor package that Microsoft has not signed?
 * There is no fingerprint anywhere in it. A "finger" is a small number given by an administrator.
 * It talks to no hardware. It must run only in a throwaway virtual machine.
 *
 * Nothing here depends on Windows, so the host tests cover it.
 */
#ifndef H0CORE_H
#define H0CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define H0_SAMPLE_MAGIC 0x31533048u   /* "H0S1" */
#define H0_TEMPLATE_MAGIC 0x31543048u /* "H0T1" */
#define H0_FINGERS 2u                 /* 1 is enrolled by the test, 2 is the stranger */
#define H0_SAMPLES_NEEDED 6u

/* All fields little endian, as on every machine this runs on. */
typedef struct H0_SAMPLE {
    uint32_t Magic;
    uint32_t Size;
    uint32_t Finger; /* 1..H0_FINGERS */
    uint32_t Serial; /* counts touches; ignored by matching */
} H0_SAMPLE;

typedef struct H0_TEMPLATE {
    uint32_t Magic;
    uint32_t Size;
    uint32_t Finger;
    uint32_t Samples;
} H0_TEMPLATE;

int h0_finger_ok(uint32_t finger);
void h0_sample_make(H0_SAMPLE *out, uint32_t finger, uint32_t serial);
/* 1 and *finger when the bytes are one well-formed sample, else 0. The bytes may be unaligned. */
int h0_sample_parse(const void *data, size_t size, uint32_t *finger);
/* 1 when the stored bytes are one of our templates and belong to this finger. */
int h0_template_match(const void *data, size_t size, uint32_t finger);

/* 1 when [offset, offset + size) lies inside [0, total). An empty range is refused. */
int h0_range_ok(size_t offset, size_t size, size_t total);

/* What to do with a biometric request's output buffer. */
typedef enum H0_OUT {
    H0_OUT_INVALID = 0, /* too small for anything */
    H0_OUT_SIZE = 1,    /* only room for a DWORD: return the needed size */
    H0_OUT_FULL = 2
} H0_OUT;
H0_OUT h0_out_plan(size_t have, size_t need);

typedef enum H0_ENROLL {
    H0_ENROLL_NONE = 0, /* no enrolment is running */
    H0_ENROLL_MORE = 1,
    H0_ENROLL_DONE = 2,
    H0_ENROLL_REJECT = 3 /* another finger, or a sample after the end; state unchanged */
} H0_ENROLL;

typedef struct H0_ENROLLMENT {
    uint32_t Active;
    uint32_t Finger; /* 0 until the first sample */
    uint32_t Samples;
} H0_ENROLLMENT;

int h0_enroll_begin(H0_ENROLLMENT *e); /* 0 when one is already running */
H0_ENROLL h0_enroll_add(H0_ENROLLMENT *e, uint32_t finger);
H0_ENROLL h0_enroll_state(const H0_ENROLLMENT *e);
uint32_t h0_enroll_percent(const H0_ENROLLMENT *e);
/* 1 and *out when the enrolment is complete; it stays active until h0_enroll_end. */
int h0_enroll_template(const H0_ENROLLMENT *e, H0_TEMPLATE *out);
void h0_enroll_end(H0_ENROLLMENT *e);

/*
 * 1 only when the SMBIOS strings name a virtual machine we know. Everything else is refused,
 * real computers and missing strings included. Strings are UTF-16, NUL-terminated.
 */
int h0_is_known_vm(const uint16_t *manufacturer, const uint16_t *product);

#ifdef __cplusplus
}
#endif
#endif
