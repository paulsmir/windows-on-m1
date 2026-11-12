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

int main(void)
{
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
