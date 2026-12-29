#include <stdio.h>
#include <string.h>

#include "apple_kbd_hotkeys.h"

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* Boot-keyboard-like layout with report id 1 and an Apple Fn bit:
 * [id][modifiers][reserved][6 key slots][fn:1 pad:7] */
static const uint8_t apple_like[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x85, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,             /* modifiers */
    0x75, 0x08, 0x95, 0x01, 0x81, 0x01,             /* reserved */
    0x05, 0x07, 0x19, 0x00, 0x29, 0xFF, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x06, 0x81, 0x00,             /* key array */
    0x05, 0xFF, 0x09, 0x03, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x02,             /* Fn */
    0x75, 0x07, 0x95, 0x01, 0x81, 0x01,             /* pad */
    0xC0
};

/* NKRO bitmap keyboard without report ids, Fn on page 0xFF00. */
static const uint8_t bitmap_like[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x05, 0x07, 0x19, 0x00, 0x29, 0x7F, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x80, 0x81, 0x02,             /* 128-bit bitmap */
    0x06, 0x00, 0xFF, 0x09, 0x03,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x02,             /* Fn = bit 128 */
    0x75, 0x07, 0x95, 0x01, 0x81, 0x01,
    0xC0
};

static void test_parse(void)
{
    struct ai_hotkey_map m;
    uint8_t no_fn[sizeof(apple_like)];
    uint8_t split[sizeof(apple_like) + 2];

    CHECK(ai_hotkey_map_from_descriptor(apple_like, sizeof(apple_like), &m) == AI_HOTKEY_OK);
    CHECK(m.valid && m.uses_report_ids);
    CHECK(m.fn.present && m.fn.report_id == 1 && m.fn.bit_offset == 64);
    CHECK(m.keys.present && m.keys.byte_offset == 2 && m.keys.count == 6);

    CHECK(ai_hotkey_map_from_descriptor(bitmap_like, sizeof(bitmap_like), &m) == AI_HOTKEY_OK);
    CHECK(!m.uses_report_ids && !m.keys.present);
    CHECK(m.f5.bit_offset == 0x3E && m.f6.bit_offset == 0x3F && m.fn.bit_offset == 128);

    memcpy(no_fn, apple_like, sizeof(no_fn));
    no_fn[sizeof(no_fn) - 21] = 0x04;               /* Usage 0x03 -> 0x04 */
    CHECK(ai_hotkey_map_from_descriptor(no_fn, sizeof(no_fn), &m) == AI_HOTKEY_NO_FN);
    CHECK(!m.valid);

    /* Fn moved into report 2: unsupported. */
    memcpy(split, apple_like, sizeof(apple_like) - 13);
    split[sizeof(apple_like) - 13] = 0x85;
    split[sizeof(apple_like) - 12] = 0x02;
    memcpy(split + sizeof(apple_like) - 11, apple_like + sizeof(apple_like) - 13, 13);
    CHECK(ai_hotkey_map_from_descriptor(split, sizeof(split), &m) == AI_HOTKEY_UNSUPPORTED);

    CHECK(ai_hotkey_map_from_descriptor(apple_like, 5, &m) != AI_HOTKEY_OK);
    CHECK(ai_hotkey_map_from_descriptor(NULL, 0, &m) == AI_HOTKEY_UNSUPPORTED);
}

static void report(uint8_t *r, int fn, uint8_t k0, uint8_t k1)
{
    memset(r, 0, 10);
    r[0] = 1;
    r[3] = k0;
    r[4] = k1;
    r[9] = (uint8_t)(fn ? 1 : 0);
}

static void test_array_process(void)
{
    struct ai_hotkey_map m;
    struct ai_hotkey_state st;
    uint8_t in[10], out[10];

    CHECK(ai_hotkey_map_from_descriptor(apple_like, sizeof(apple_like), &m) == AI_HOTKEY_OK);
    memset(&st, 0, sizeof(st));

    report(in, 0, 0x3E, 0);                          /* plain F5 */
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);
    CHECK(memcmp(in, out, 10) == 0);
    report(in, 0, 0, 0);
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);

    report(in, 1, 0, 0);                             /* Fn down */
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);
    report(in, 1, 0x3E, 0x04);                       /* Fn+F5 with 'a' */
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == -1);
    CHECK(out[3] == 0 && out[4] == 0x04 && out[9] == 1);
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);   /* held: no repeat */
    CHECK(out[3] == 0);
    report(in, 0, 0x3E, 0);                          /* Fn up, F5 still held */
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);
    CHECK(out[3] == 0);                              /* still hidden */
    report(in, 0, 0, 0);
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);
    report(in, 1, 0x3F, 0);                          /* Fn+F6 */
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == +1);
    CHECK(out[3] == 0);
    report(in, 1, 0x3F, 0x3E);                       /* F5 added while F6 held */
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == -1);
    CHECK(out[3] == 0 && out[4] == 0);
    report(in, 1, 0, 0);
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);

    in[0] = 2;                                       /* other report id */
    in[3] = 0x3E;
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0 && memcmp(in, out, 10) == 0);
    report(in, 1, 0x3E, 0);                          /* short report: no crash */
    CHECK(ai_hotkey_process(&m, &st, in, 3, out) == 0);
}

static void test_bitmap_process(void)
{
    struct ai_hotkey_map m;
    struct ai_hotkey_state st;
    uint8_t in[17], out[17];

    CHECK(ai_hotkey_map_from_descriptor(bitmap_like, sizeof(bitmap_like), &m) == AI_HOTKEY_OK);
    memset(&st, 0, sizeof(st));
    memset(in, 0, sizeof(in));
    in[16] = 1;                                      /* Fn */
    in[7] = (uint8_t)(1u << 7);                      /* 0x3F = bit 63 -> F6 */
    CHECK(ai_hotkey_process(&m, &st, in, sizeof(in), out) == +1);
    CHECK(out[7] == 0 && out[16] == 1);
}

static void test_invalid_map_passthrough(void)
{
    struct ai_hotkey_map m;
    struct ai_hotkey_state st;
    uint8_t in[10], out[10];

    memset(&m, 0, sizeof(m));
    memset(&st, 0, sizeof(st));
    report(in, 1, 0x3E, 0);
    CHECK(ai_hotkey_process(&m, &st, in, 10, out) == 0);
    CHECK(memcmp(in, out, 10) == 0);
}

/* Real J313 internal keyboard descriptor (EXP2494 dump, 182 bytes, sha256
 * 5ad48fba...; tests/fixtures/j313-keyboard-hid-descriptor.bin).  Report 1:
 * [id][mods][reserved][6 keys][eject:1 fn:7]; Fn is a 7-bit field. */
static const uint8_t j313[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xE0,
    0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08,
    0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x05, 0x07, 0x19,
    0x00, 0x29, 0xFF, 0x81, 0x00, 0x05, 0x0C, 0x75, 0x01, 0x95, 0x01, 0x09,
    0xB8, 0x15, 0x00, 0x25, 0x01, 0x81, 0x02, 0x05, 0xFF, 0x09, 0x03, 0x75,
    0x07, 0x95, 0x01, 0x81, 0x02, 0xC0, 0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
    0x85, 0x52, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x09, 0xCD,
    0x81, 0x02, 0x09, 0xB3, 0x81, 0x02, 0x09, 0xB4, 0x81, 0x02, 0x09, 0xB5,
    0x81, 0x02, 0x09, 0xB6, 0x81, 0x02, 0x81, 0x01, 0x81, 0x01, 0x81, 0x01,
    0x85, 0x09, 0x15, 0x00, 0x25, 0x01, 0x75, 0x08, 0x95, 0x01, 0x06, 0x01,
    0xFF, 0x09, 0x0B, 0xB1, 0x02, 0x75, 0x08, 0x95, 0x02, 0xB1, 0x01, 0xC0,
    0x06, 0x00, 0xFF, 0x09, 0x06, 0xA1, 0x01, 0x06, 0x00, 0xFF, 0x09, 0x06,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x85, 0x3F, 0x81,
    0x22, 0xC0,
};

static void test_j313_descriptor(void)
{
    struct ai_hotkey_map m;
    struct ai_hotkey_state st;
    uint8_t out[10];
    /* [1][mods][res][k0..k5][eject|fn<<1] */
    uint8_t fn_f6[10]  = {0x01, 0, 0, 0x3F, 0, 0, 0, 0, 0, 0x02};
    uint8_t f6[10]     = {0x01, 0, 0, 0x3F, 0, 0, 0, 0, 0, 0x00};
    uint8_t fn_f5[10]  = {0x01, 0, 0, 0x3E, 0, 0, 0, 0, 0, 0x02};
    uint8_t eject[10]  = {0x01, 0, 0, 0x3E, 0, 0, 0, 0, 0, 0x01};
    uint8_t up[10]     = {0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0x00};

    CHECK(sizeof(j313) == 182);
    CHECK(ai_hotkey_map_from_descriptor(j313, sizeof(j313), &m) == AI_HOTKEY_OK);
    CHECK(m.valid && m.uses_report_ids);
    CHECK(m.fn.present && m.fn.report_id == 1 && m.fn.bit_offset == 65 && m.fn.bit_width == 7);
    CHECK(m.keys.present && m.keys.report_id == 1 && m.keys.byte_offset == 2 && m.keys.count == 6);

    memset(&st, 0, sizeof(st));
    CHECK(ai_hotkey_process(&m, &st, f6, sizeof(f6), out) == 0);       /* plain F6 */
    CHECK(memcmp(out, f6, sizeof(f6)) == 0);
    CHECK(ai_hotkey_process(&m, &st, up, sizeof(up), out) == 0);
    CHECK(ai_hotkey_process(&m, &st, fn_f6, sizeof(fn_f6), out) == +1); /* Fn+F6 */
    CHECK(out[3] == 0 && out[9] == 0x02);                               /* F6 hidden */
    CHECK(ai_hotkey_process(&m, &st, up, sizeof(up), out) == 0);
    CHECK(ai_hotkey_process(&m, &st, fn_f5, sizeof(fn_f5), out) == -1); /* Fn+F5 */
    CHECK(ai_hotkey_process(&m, &st, up, sizeof(up), out) == 0);
    /* Eject bit alone is not Fn: F5 passes. */
    CHECK(ai_hotkey_process(&m, &st, eject, sizeof(eject), out) == 0);
    CHECK(memcmp(out, eject, sizeof(eject)) == 0);
}

/* ---- media keys on the function row ---- */

static uint8_t media_descriptor[sizeof(j313) + AI_MEDIA_COLLECTION_SIZE];

static bool step(const struct ai_media_map *m, struct ai_media_state *st, bool first,
                 int fn, uint8_t k0, uint8_t k1, uint8_t *out, uint8_t *consumer)
{
    uint8_t in[10] = {0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    in[3] = k0;
    in[4] = k1;
    in[9] = (uint8_t)(fn ? 0x02 : 0x00);
    memset(consumer, 0xEE, AI_MEDIA_REPORT_SIZE);
    return ai_media_process(m, st, first, in, sizeof(in), out, consumer);
}

static bool sent(const struct ai_media_map *m, const uint8_t *c, unsigned usage)
{
    return c[0] == m->report_id && c[1] == (usage & 0xFFu) && c[2] == (usage >> 8);
}

static void test_media_descriptor(void)
{
    struct ai_media_map m;
    struct ai_hid_input_contract before, after;
    size_t n;
    unsigned id;
    uint8_t no_ids[sizeof(bitmap_like)];
    uint8_t room[256];

    n = ai_media_descriptor_build(j313, sizeof(j313), media_descriptor,
                                  sizeof(media_descriptor), &m);
    CHECK(n == sizeof(media_descriptor) && m.valid);
    CHECK(memcmp(media_descriptor, j313, sizeof(j313)) == 0);
    /* An id the keyboard does not use (1, 0x52, 9 and 0x3F are taken). */
    CHECK(m.report_id != 0 && m.report_id != 1 && m.report_id != 0x52 &&
          m.report_id != 9 && m.report_id != 0x3F);
    /* Consumer page, Consumer Control, balanced collection. */
    CHECK(media_descriptor[sizeof(j313)] == 0x05 && media_descriptor[sizeof(j313) + 1] == 0x0C);
    CHECK(media_descriptor[sizeof(j313) + 2] == 0x09 && media_descriptor[sizeof(j313) + 3] == 0x01);
    CHECK(media_descriptor[sizeof(media_descriptor) - 1] == 0xC0);
    CHECK(ai_hid_input_contract_parse(j313, sizeof(j313), &before) == AI_OK);
    CHECK(ai_hid_input_contract_parse(media_descriptor, n, &after) == AI_OK);
    for (id = 0; id < AI_HID_REPORT_ID_CAPACITY; id++)
        CHECK(after.bytes_by_id[id] ==
              (id == m.report_id ? AI_MEDIA_REPORT_SIZE : before.bytes_by_id[id]));

    CHECK(ai_media_descriptor_build(j313, sizeof(j313), media_descriptor,
                                    sizeof(media_descriptor) - 1, &m) == 0 && !m.valid);
    memcpy(no_ids, bitmap_like, sizeof(no_ids));
    CHECK(ai_media_descriptor_build(no_ids, sizeof(no_ids), room, sizeof(room), &m) == 0);
    CHECK(!m.valid);
    CHECK(ai_media_descriptor_build(NULL, 0, room, sizeof(room), &m) == 0 && !m.valid);
}

static void test_media_keys(void)
{
    static const struct { uint8_t key; unsigned usage; } keys[] = {
        {0x3A, 0x70}, {0x3B, 0x6F}, {0x43, 0xE2}, {0x44, 0xEA}, {0x45, 0xE9}};
    struct ai_media_map m;
    struct ai_media_state st;
    uint8_t out[10], c[AI_MEDIA_REPORT_SIZE];
    size_t i;
    int first;

    ai_media_descriptor_build(j313, sizeof(j313), media_descriptor,
                              sizeof(media_descriptor), &m);
    for (first = 0; first < 2; first++) {
        for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
            memset(&st, 0, sizeof(st));
            /* media key: one press, no repeat while held, one release */
            CHECK(step(&m, &st, first, !first, keys[i].key, 0x04, out, c));
            CHECK(sent(&m, c, keys[i].usage));
            CHECK(out[3] == 0 && out[4] == 0x04);
            CHECK(!step(&m, &st, first, !first, keys[i].key, 0x04, out, c));
            CHECK(!step(&m, &st, first, first, keys[i].key, 0, out, c)); /* Fn changes */
            CHECK(out[3] == 0);
            CHECK(step(&m, &st, first, first, 0, 0, out, c) && sent(&m, c, 0));
            /* the other Fn state: a plain F-key */
            CHECK(!step(&m, &st, first, first, keys[i].key, 0, out, c));
            CHECK(out[3] == keys[i].key);
            CHECK(!step(&m, &st, first, !first, keys[i].key, 0, out, c));
            CHECK(out[3] == keys[i].key);
            CHECK(!step(&m, &st, first, first, 0, 0, out, c));
        }
        /* F5/F6 are never touched here. */
        memset(&st, 0, sizeof(st));
        CHECK(!step(&m, &st, first, !first, 0x3E, 0x3F, out, c));
        CHECK(out[3] == 0x3E && out[4] == 0x3F);
    }
}

static void test_media_overlap_and_bounds(void)
{
    struct ai_media_map m;
    struct ai_media_state st;
    uint8_t in[10] = {0x01, 0, 0, 0x43, 0, 0, 0, 0, 0, 0x02};
    uint8_t out[10], c[AI_MEDIA_REPORT_SIZE];

    ai_media_descriptor_build(j313, sizeof(j313), media_descriptor,
                              sizeof(media_descriptor), &m);
    memset(&st, 0, sizeof(st));
    CHECK(step(&m, &st, false, 1, 0x44, 0, out, c) && sent(&m, c, 0xEA));
    CHECK(step(&m, &st, false, 1, 0x44, 0x45, out, c) && sent(&m, c, 0xE9));
    CHECK(out[3] == 0 && out[4] == 0);
    CHECK(!step(&m, &st, false, 1, 0x45, 0, out, c));      /* older key released */
    CHECK(step(&m, &st, false, 1, 0, 0, out, c) && sent(&m, c, 0));

    /* Too many keys (ErrorRollOver in every slot) says nothing about a held
     * key: mute must not toggle a second time when the keys are back. */
    memset(&st, 0, sizeof(st));
    CHECK(step(&m, &st, false, 1, 0x43, 0, out, c) && sent(&m, c, 0xE2));
    memset(in + 3, 0x01, 6);
    CHECK(!ai_media_process(&m, &st, false, in, sizeof(in), out, c));
    CHECK(memcmp(in, out, sizeof(in)) == 0);
    CHECK(!step(&m, &st, false, 1, 0x43, 0, out, c));
    /* One slot with the error code, the taken key still listed: it stays hidden. */
    CHECK(!step(&m, &st, false, 1, 0x43, 0x01, out, c));
    CHECK(out[3] == 0 && out[4] == 0x01);
    CHECK(step(&m, &st, false, 1, 0, 0, out, c) && sent(&m, c, 0));

    /* Other report id, truncated report, invalid map: pass unchanged. */
    memset(&st, 0, sizeof(st));
    memset(in, 0, sizeof(in));
    in[0] = 0x52;
    in[3] = 0x43;
    in[9] = 0x02;
    CHECK(!ai_media_process(&m, &st, false, in, sizeof(in), out, c));
    CHECK(memcmp(in, out, sizeof(in)) == 0);
    in[0] = 0x01;
    CHECK(!ai_media_process(&m, &st, false, in, 5, out, c));
    CHECK(memcmp(in, out, 5) == 0);
    m.valid = false;
    CHECK(!ai_media_process(&m, &st, true, in, sizeof(in), out, c));
    CHECK(memcmp(in, out, sizeof(in)) == 0);
}

int main(void)
{
    test_media_descriptor();
    test_media_keys();
    test_media_overlap_and_bounds();
    test_j313_descriptor();
    test_parse();
    test_array_process();
    test_bitmap_process();
    test_invalid_map_passthrough();
    if (failures) {
        fprintf(stderr, "apple_kbd_hotkeys_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("apple_kbd_hotkeys_test: ok\n");
    return 0;
}
