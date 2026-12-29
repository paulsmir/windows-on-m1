/*
 * Keyboard backlight hotkeys for the built-in Apple keyboard.
 *
 * The SPI keyboard descriptor is read from the device at runtime, so the
 * positions of Fn, F5 and F6 are found by parsing that descriptor rather
 * than assumed.  Fn+F5 dims, Fn+F6 brightens the keyboard backlight; while
 * Fn is held those two keys are removed from the report handed to Windows.
 * If the descriptor has no recognisable Fn bit the feature stays disabled
 * and reports pass through unchanged.
 */
#ifndef APPLE_KBD_HOTKEYS_H
#define APPLE_KBD_HOTKEYS_H

#include "apple_spihid.h"

#define AI_HOTKEY_USAGE_PAGE_KEYBOARD 0x07u
#define AI_HOTKEY_USAGE_F5 0x3Eu
#define AI_HOTKEY_USAGE_F6 0x3Fu
#define AI_HOTKEY_MAX_REPORT 64u

/* Where a key can appear: an 8-bit array field or a single bitmap bit. */
struct ai_hotkey_array {
    bool present;
    uint8_t report_id;
    uint16_t byte_offset;     /* from the first byte after the report id */
    uint8_t count;
    uint8_t logical_min;      /* usage = logical value - min + usage_min */
    uint16_t usage_min;
    uint16_t usage_max;
};

struct ai_hotkey_bit {
    bool present;
    uint8_t report_id;
    uint16_t bit_offset;      /* from the first bit after the report id */
    uint8_t bit_width;        /* 1 for bitmap keys; Fn may be up to 8 bits */
};

struct ai_hotkey_map {
    bool valid;               /* Fn and both keys located */
    bool uses_report_ids;
    struct ai_hotkey_bit fn;
    struct ai_hotkey_array keys;  /* used when keys are an array */
    struct ai_hotkey_bit f5;      /* used when keys are a bitmap */
    struct ai_hotkey_bit f6;
};

enum ai_hotkey_parse_status {
    AI_HOTKEY_OK = 0,
    AI_HOTKEY_NO_FN = 1,
    AI_HOTKEY_NO_KEYS = 2,
    AI_HOTKEY_UNSUPPORTED = 3
};

int ai_hotkey_map_from_descriptor(const uint8_t *descriptor, size_t length,
                                  struct ai_hotkey_map *map);

/* Raw value of a located field (1..8 bits) in one report; -1 when the field is
 * absent, the report id differs or the report is too short.  Used by the
 * driver's Fn test and by the host capture decoder. */
int ai_hotkey_field_value(const struct ai_hotkey_map *map, const struct ai_hotkey_bit *bit,
                          const uint8_t *report, size_t length);

struct ai_hotkey_state {
    bool f5_down;             /* as seen in the raw report */
    bool f6_down;
    bool f5_swallowed;        /* pressed with Fn: hidden until released */
    bool f6_swallowed;
};

/* Process one raw input report.  'out' receives the report to forward
 * (same length).  Returns -1 (dimmer), +1 (brighter) on a hotkey press
 * edge, 0 otherwise.  Reports for other report ids pass unchanged. */
int ai_hotkey_process(const struct ai_hotkey_map *map,
                      struct ai_hotkey_state *state,
                      const uint8_t *report, size_t length, uint8_t *out);

/*
 * Media keys on the function row.  The built-in keyboard reports F1..F12 as
 * plain keyboard usages plus the Fn field; its own Consumer collection has
 * only transport keys.  The driver therefore adds one Consumer Control
 * collection to the descriptor it gives Windows and turns these keys into
 * Consumer usages (layout of the Microsoft display-brightness sample: one
 * 16-bit array item, 0 = released, one usage at a time, no key repeat).
 *   F1 / F2        display brightness down / up
 *   F10 / F11 / F12  mute / volume down / volume up
 * Only keyboards with an array key field that covers F1..F12, an Fn field and
 * report ids are supported; otherwise nothing is added and nothing changes.
 */
#define AI_MEDIA_KEY_COUNT 5u
#define AI_MEDIA_COLLECTION_SIZE 25u
#define AI_MEDIA_REPORT_SIZE 3u       /* report id, usage low, usage high */

struct ai_media_map {
    bool valid;
    uint8_t report_id;                /* free id used by the added collection */
    struct ai_hotkey_map keys;
};

struct ai_media_state {
    uint8_t down;                     /* bit per key, as in the raw report */
    uint8_t swallowed;                /* taken as media key until released */
    uint16_t active;                  /* usage last sent, 0 = released */
};

/* Copy 'descriptor' and append the Consumer collection.  Returns the new
 * length, or 0 when the keyboard is not supported or 'capacity' is too small
 * (then map->valid is false and the original descriptor must be used). */
size_t ai_media_descriptor_build(const uint8_t *descriptor, size_t length,
                                 uint8_t *out, size_t capacity,
                                 struct ai_media_map *map);

/* Process one raw keyboard report; 'out' gets the report to forward.  With
 * media_first the keys are media keys without Fn and F-keys with Fn; else the
 * reverse.  Returns true when consumer_report must be sent to Windows. */
bool ai_media_process(const struct ai_media_map *map, struct ai_media_state *state,
                      bool media_first, const uint8_t *report, size_t length,
                      uint8_t *out, uint8_t consumer_report[AI_MEDIA_REPORT_SIZE]);

/* Delivery of the consumer reports.  A refused report is kept and sent again;
 * a newer one replaces it.  Without this a refused release would leave Windows
 * repeating the key. */
#define AI_MEDIA_FAST_TRIES 50u       /* 20 ms apart, then once a second */

typedef bool (*ai_media_submit)(void *context, const uint8_t *report);

struct ai_media_delivery {
    bool pending;                     /* 'report' was refused */
    bool held;                        /* Windows last accepted a pressed key */
    uint8_t report[AI_MEDIA_REPORT_SIZE];
    uint32_t tries;
};

/* Send 'report', or with NULL the pending one.  True = send again later. */
bool ai_media_deliver(struct ai_media_delivery *delivery, const uint8_t *report,
                      ai_media_submit submit, void *context);
uint32_t ai_media_retry_ms(const struct ai_media_delivery *delivery);
/* Before the virtual device goes: release a held key, forget the rest. */
void ai_media_stop(struct ai_media_delivery *delivery, uint8_t report_id,
                   ai_media_submit submit, void *context);

#endif
