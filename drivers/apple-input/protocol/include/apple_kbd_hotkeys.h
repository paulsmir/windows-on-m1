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

#endif
