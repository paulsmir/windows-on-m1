/* h0core.c - see h0core.h. */
#include "h0core.h"

#include <string.h>

int h0_finger_ok(uint32_t finger)
{
    return finger >= 1u && finger <= H0_FINGERS;
}

void h0_sample_make(H0_SAMPLE *out, uint32_t finger, uint32_t serial)
{
    out->Magic = H0_SAMPLE_MAGIC;
    out->Size = (uint32_t)sizeof(*out);
    out->Finger = finger;
    out->Serial = serial;
}

int h0_sample_parse(const void *data, size_t size, uint32_t *finger)
{
    H0_SAMPLE s;

    *finger = 0;
    if (data == NULL || size != sizeof(s)) {
        return 0;
    }
    memcpy(&s, data, sizeof(s));
    if (s.Magic != H0_SAMPLE_MAGIC || s.Size != sizeof(s) || !h0_finger_ok(s.Finger)) {
        return 0;
    }
    *finger = s.Finger;
    return 1;
}

int h0_template_match(const void *data, size_t size, uint32_t finger)
{
    H0_TEMPLATE t;

    if (data == NULL || size != sizeof(t) || !h0_finger_ok(finger)) {
        return 0;
    }
    memcpy(&t, data, sizeof(t));
    return t.Magic == H0_TEMPLATE_MAGIC && t.Size == sizeof(t) &&
           t.Samples == H0_SAMPLES_NEEDED && t.Finger == finger;
}

int h0_range_ok(size_t offset, size_t size, size_t total)
{
    return size != 0 && offset <= total && size <= total - offset;
}

H0_OUT h0_out_plan(size_t have, size_t need)
{
    if (have >= need) {
        return H0_OUT_FULL;
    }
    return have >= sizeof(uint32_t) ? H0_OUT_SIZE : H0_OUT_INVALID;
}

int h0_enroll_begin(H0_ENROLLMENT *e)
{
    if (e->Active) {
        return 0;
    }
    e->Active = 1;
    e->Finger = 0;
    e->Samples = 0;
    return 1;
}

H0_ENROLL h0_enroll_state(const H0_ENROLLMENT *e)
{
    if (!e->Active) {
        return H0_ENROLL_NONE;
    }
    return e->Samples >= H0_SAMPLES_NEEDED ? H0_ENROLL_DONE : H0_ENROLL_MORE;
}

H0_ENROLL h0_enroll_add(H0_ENROLLMENT *e, uint32_t finger)
{
    H0_ENROLL state = h0_enroll_state(e);

    if (state == H0_ENROLL_NONE) {
        return state;
    }
    if (state == H0_ENROLL_DONE || !h0_finger_ok(finger) ||
        (e->Finger != 0 && e->Finger != finger)) {
        return H0_ENROLL_REJECT;
    }
    e->Finger = finger;
    e->Samples++;
    return h0_enroll_state(e);
}

uint32_t h0_enroll_percent(const H0_ENROLLMENT *e)
{
    return e->Active ? (e->Samples * 100u) / H0_SAMPLES_NEEDED : 0u;
}

int h0_enroll_template(const H0_ENROLLMENT *e, H0_TEMPLATE *out)
{
    if (h0_enroll_state(e) != H0_ENROLL_DONE) {
        return 0;
    }
    out->Magic = H0_TEMPLATE_MAGIC;
    out->Size = (uint32_t)sizeof(*out);
    out->Finger = e->Finger;
    out->Samples = e->Samples;
    return 1;
}

void h0_enroll_end(H0_ENROLLMENT *e)
{
    memset(e, 0, sizeof(*e));
}

static int starts_with(const uint16_t *s, const char *want)
{
    if (s == NULL) {
        return 0;
    }
    while (*want != '\0') {
        if (*s != (uint16_t)(unsigned char)*want) {
            return 0;
        }
        s++;
        want++;
    }
    return 1;
}

int h0_is_known_vm(const uint16_t *manufacturer, const uint16_t *product)
{
    if (starts_with(manufacturer, "Microsoft Corporation")) {
        return starts_with(product, "Virtual Machine"); /* Hyper-V; a Surface says otherwise */
    }
    return starts_with(manufacturer, "QEMU") || starts_with(manufacturer, "VMware, Inc.") ||
           starts_with(manufacturer, "Parallels") || starts_with(manufacturer, "innotek GmbH");
}
