#include "apple_kbd_hotkeys.h"

/*
 * Fn is reported by Apple keyboards as vendor usage 0x0003 on page 0x00FF
 * (Apple "top case") or 0xFF00; Linux hid-apple matches the same two pages.
 * The field need not be one bit: an internal keyboard may declare it as a
 * single 7-bit variable field after the Consumer Eject bit (see the real
 * descriptor fixture in tests/fixtures).  Fn is "down" when the field is
 * non-zero.  Fields wider than 8 bits are not accepted.
 */
static bool is_fn_usage(uint32_t page, uint32_t usage)
{
    return usage == 0x0003u && (page == 0x00FFu || page == 0xFF00u);
}

#define AI_HOTKEY_MAX_LOCAL_USAGES 16u

struct parse_state {
    uint32_t usage_page;
    uint32_t report_size;
    uint32_t report_count;
    uint32_t report_id;
    int32_t logical_min;
    uint32_t usages[AI_HOTKEY_MAX_LOCAL_USAGES]; /* page << 16 | id */
    uint32_t usage_count;
    bool have_range;
    uint32_t usage_min, usage_max;              /* full (page << 16 | id) */
    uint32_t bit_offset[256];                   /* per report id, Input */
};

static uint32_t full_usage(const struct parse_state *s, uint32_t value, uint32_t size)
{
    return size == 4 ? value : ((s->usage_page << 16) | (value & 0xFFFFu));
}

static void clear_locals(struct parse_state *s)
{
    s->usage_count = 0;
    s->have_range = false;
    s->usage_min = s->usage_max = 0;
}

static void record_bit(struct ai_hotkey_bit *bit, uint32_t report_id, uint32_t offset,
                       uint32_t width)
{
    if (bit->present)
        return;
    bit->present = true;
    bit->report_id = (uint8_t)report_id;
    bit->bit_offset = (uint16_t)offset;
    bit->bit_width = (uint8_t)width;
}

static void handle_input(struct parse_state *s, uint32_t flags, struct ai_hotkey_map *map)
{
    uint32_t i, total = s->report_size * s->report_count;
    uint32_t base = s->bit_offset[s->report_id];
    bool constant = (flags & 1u) != 0, variable = (flags & 2u) != 0;

    if (!constant && variable) {
        for (i = 0; i < s->report_count; i++) {
            uint32_t usage;
            if (s->have_range)
                usage = s->usage_min + i;
            else if (s->usage_count)
                usage = s->usages[i < s->usage_count ? i : s->usage_count - 1];
            else
                break;
            if (s->have_range && usage > s->usage_max)
                break;
            if (s->report_size >= 1 && s->report_size <= 8 &&
                is_fn_usage(usage >> 16, usage & 0xFFFFu))
                record_bit(&map->fn, s->report_id, base + i * s->report_size,
                           s->report_size);
            if (s->report_size == 1 && (usage >> 16) == AI_HOTKEY_USAGE_PAGE_KEYBOARD) {
                if ((usage & 0xFFFFu) == AI_HOTKEY_USAGE_F5)
                    record_bit(&map->f5, s->report_id, base + i, 1);
                if ((usage & 0xFFFFu) == AI_HOTKEY_USAGE_F6)
                    record_bit(&map->f6, s->report_id, base + i, 1);
            }
        }
    } else if (!constant && !variable && s->have_range && s->report_size == 8 &&
               (base % 8u) == 0 && !map->keys.present &&
               (s->usage_min >> 16) == AI_HOTKEY_USAGE_PAGE_KEYBOARD &&
               (s->usage_max >> 16) == AI_HOTKEY_USAGE_PAGE_KEYBOARD &&
               (s->usage_min & 0xFFFFu) <= AI_HOTKEY_USAGE_F5 &&
               (s->usage_max & 0xFFFFu) >= AI_HOTKEY_USAGE_F6 &&
               s->logical_min >= 0 && s->logical_min <= 0xFF) {
        map->keys.present = true;
        map->keys.report_id = (uint8_t)s->report_id;
        map->keys.byte_offset = (uint16_t)(base / 8u);
        map->keys.count = (uint8_t)(s->report_count > 255 ? 255 : s->report_count);
        map->keys.logical_min = (uint8_t)s->logical_min;
        map->keys.usage_min = (uint16_t)(s->usage_min & 0xFFFFu);
        map->keys.usage_max = (uint16_t)(s->usage_max & 0xFFFFu);
    }
    s->bit_offset[s->report_id] = base + total;
}

int ai_hotkey_map_from_descriptor(const uint8_t *d, size_t length, struct ai_hotkey_map *map)
{
    struct parse_state s;
    size_t pos = 0;

    if (!map)
        return AI_HOTKEY_UNSUPPORTED;
    AI_MEMSET(map, sizeof(*map));
    if (!d || length == 0)
        return AI_HOTKEY_UNSUPPORTED;
    AI_MEMSET(&s, sizeof(s));
    while (pos < length) {
        uint8_t prefix = d[pos];
        uint32_t size = prefix & 3u, value = 0, k;
        if (prefix == 0xFE)              /* long item: not used by HID 1.11 */
            return AI_HOTKEY_UNSUPPORTED;
        if (size == 3)
            size = 4;
        if (pos + 1 + size > length)
            return AI_HOTKEY_UNSUPPORTED;
        for (k = 0; k < size; k++)
            value |= (uint32_t)d[pos + 1 + k] << (8 * k);
        switch (prefix & 0xFCu) {
        case 0x04: s.usage_page = value; break;                 /* Usage Page */
        case 0x14:                                              /* Logical Min */
            /* sign-extend without int16_t (not defined in kernel mode) */
            s.logical_min = size == 1 ? (int32_t)((value ^ 0x80u) - 0x80u) :
                            size == 2 ? (int32_t)((value ^ 0x8000u) - 0x8000u) :
                                        (int32_t)value;
            break;
        case 0x74: s.report_size = value; break;                /* Report Size */
        case 0x94: s.report_count = value; break;               /* Report Count */
        case 0x84:                                              /* Report ID */
            if (value == 0 || value > 255)
                return AI_HOTKEY_UNSUPPORTED;
            s.report_id = value;
            map->uses_report_ids = true;
            break;
        case 0xA4: case 0xB4:                                   /* Push/Pop */
            return AI_HOTKEY_UNSUPPORTED;
        case 0x08:                                              /* Usage */
            if (s.usage_count < AI_HOTKEY_MAX_LOCAL_USAGES)
                s.usages[s.usage_count++] = full_usage(&s, value, size);
            break;
        case 0x18: s.usage_min = full_usage(&s, value, size); s.have_range = true; break;
        case 0x28: s.usage_max = full_usage(&s, value, size); s.have_range = true; break;
        case 0x80:                                              /* Input */
            if (s.report_size == 0 || s.report_size > 32 || s.report_count > 1024)
                return AI_HOTKEY_UNSUPPORTED;
            handle_input(&s, value, map);
            clear_locals(&s);
            break;
        case 0x90: case 0xB0:                                   /* Output, Feature */
        case 0xA0: case 0xC0:                                   /* Collections */
            clear_locals(&s);
            break;
        default:
            break;
        }
        pos += 1 + size;
    }
    if (!map->fn.present)
        return AI_HOTKEY_NO_FN;
    if (!map->keys.present && !(map->f5.present && map->f6.present))
        return AI_HOTKEY_NO_KEYS;
    /* One report must carry Fn and the keys, otherwise the press edge is
     * ambiguous; such layouts are not supported. */
    if (map->keys.present ? map->keys.report_id != map->fn.report_id :
        (map->f5.report_id != map->fn.report_id ||
         map->f6.report_id != map->fn.report_id))
        return AI_HOTKEY_UNSUPPORTED;
    map->valid = true;
    return AI_HOTKEY_OK;
}

/* Byte index into the report for an offset counted after the report id. */
static size_t data_index(const struct ai_hotkey_map *map, size_t offset)
{
    return offset + (map->uses_report_ids ? 1u : 0u);
}

static bool report_matches(const struct ai_hotkey_map *map, uint8_t id,
                           const uint8_t *report, size_t length)
{
    if (!map->uses_report_ids)
        return true;
    return length > 0 && report[0] == id;
}

int ai_hotkey_field_value(const struct ai_hotkey_map *map, const struct ai_hotkey_bit *bit,
                          const uint8_t *report, size_t length)
{
    uint32_t width, shift, word;
    size_t index;

    if (!map || !bit || !report || !bit->present ||
        !report_matches(map, bit->report_id, report, length))
        return -1;
    width = bit->bit_width ? bit->bit_width : 1u;
    index = data_index(map, bit->bit_offset / 8u);
    shift = bit->bit_offset % 8u;
    if (index >= length)
        return -1;
    word = report[index];
    if (shift + width > 8u && index + 1 < length)
        word |= (uint32_t)report[index + 1] << 8;
    return (int)((word >> shift) & ((1u << width) - 1u));
}

/* Field value (width 1..8 bits, may straddle a byte) != 0. */
static bool read_bit(const struct ai_hotkey_map *map, const struct ai_hotkey_bit *bit,
                     const uint8_t *report, size_t length)
{
    return ai_hotkey_field_value(map, bit, report, length) > 0;
}

static void clear_bit(const struct ai_hotkey_map *map, const struct ai_hotkey_bit *bit,
                      uint8_t *report, size_t length)
{
    size_t index = data_index(map, bit->bit_offset / 8u);

    if (index < length)
        report[index] = (uint8_t)(report[index] & ~(1u << (bit->bit_offset % 8u)));
}

static int array_slot_usage(const struct ai_hotkey_array *a, uint8_t value)
{
    int usage;

    if (value < a->logical_min)
        return -1;
    usage = (int)value - a->logical_min + a->usage_min;
    return usage <= a->usage_max ? usage : -1;
}

/* Scan the key array for one usage; optionally zero every slot holding it. */
static bool array_has(const struct ai_hotkey_map *map, const uint8_t *report,
                      size_t length, uint32_t usage, uint8_t *scrub)
{
    const struct ai_hotkey_array *a = &map->keys;
    bool found = false;
    uint32_t i;

    if (!a->present || !report_matches(map, a->report_id, report, length))
        return false;
    for (i = 0; i < a->count; i++) {
        size_t index = data_index(map, (size_t)a->byte_offset + i);
        if (index >= length)
            break;
        if (array_slot_usage(a, report[index]) == (int)usage) {
            found = true;
            if (scrub)
                scrub[index] = a->logical_min;  /* "no key" (usually 0) */
        }
    }
    return found;
}

static bool key_down(const struct ai_hotkey_map *map, const uint8_t *report,
                     size_t length, uint32_t usage, const struct ai_hotkey_bit *bit)
{
    if (map->keys.present)
        return array_has(map, report, length, usage, NULL);
    return read_bit(map, bit, report, length);
}

static void key_scrub(const struct ai_hotkey_map *map, const uint8_t *report,
                      size_t length, uint32_t usage, const struct ai_hotkey_bit *bit,
                      uint8_t *out)
{
    if (map->keys.present)
        (void)array_has(map, report, length, usage, out);
    else
        clear_bit(map, bit, out, length);
}

int ai_hotkey_process(const struct ai_hotkey_map *map, struct ai_hotkey_state *state,
                      const uint8_t *report, size_t length, uint8_t *out)
{
    bool fn, f5, f6;
    int step = 0;

    if (!report || !out || length == 0)
        return 0;
    AI_MEMCPY(out, report, length);
    if (!map || !state || !map->valid)
        return 0;
    /* Only the report that carries the key field describes key state. */
    if (map->keys.present ? !report_matches(map, map->keys.report_id, report, length)
                          : !report_matches(map, map->f5.report_id, report, length))
        return 0;
    fn = read_bit(map, &map->fn, report, length);
    f5 = key_down(map, report, length, AI_HOTKEY_USAGE_F5, &map->f5);
    f6 = key_down(map, report, length, AI_HOTKEY_USAGE_F6, &map->f6);

    if (f5 && !state->f5_down && fn) {
        state->f5_swallowed = true;
        step = -1;
    }
    if (f6 && !state->f6_down && fn) {
        state->f6_swallowed = true;
        step = step ? step : +1;
    }
    if (!f5)
        state->f5_swallowed = false;
    if (!f6)
        state->f6_swallowed = false;
    state->f5_down = f5;
    state->f6_down = f6;
    if (state->f5_swallowed)
        key_scrub(map, report, length, AI_HOTKEY_USAGE_F5, &map->f5, out);
    if (state->f6_swallowed)
        key_scrub(map, report, length, AI_HOTKEY_USAGE_F6, &map->f6, out);
    return step;
}

/* ---- media keys on the function row ---- */

static const struct {
    uint8_t key;                    /* keyboard page usage of the F-key */
    uint16_t usage;                 /* Consumer page usage sent to Windows */
} ai_media_keys[AI_MEDIA_KEY_COUNT] = {
    { 0x3Au, 0x0070u },             /* F1:  Display Brightness Decrement */
    { 0x3Bu, 0x006Fu },             /* F2:  Display Brightness Increment */
    { 0x43u, 0x00E2u },             /* F10: Mute */
    { 0x44u, 0x00EAu },             /* F11: Volume Decrement */
    { 0x45u, 0x00E9u },             /* F12: Volume Increment */
};

#define AI_MEDIA_FIRST_KEY 0x3Au    /* F1 */
#define AI_MEDIA_LAST_KEY 0x45u     /* F12 */
#define AI_MEDIA_ID_OFFSET 7u       /* of the report id in the collection */
#define AI_KEY_ERROR_ROLLOVER 0x01

static const uint8_t ai_media_collection[AI_MEDIA_COLLECTION_SIZE] = {
    0x05, 0x0C,                     /* Usage Page (Consumer) */
    0x09, 0x01,                     /* Usage (Consumer Control) */
    0xA1, 0x01,                     /* Collection (Application) */
    0x85, 0x00,                     /*   Report ID (filled in) */
    0x15, 0x00,                     /*   Logical Minimum (0) */
    0x26, 0xFF, 0x03,               /*   Logical Maximum (0x3FF) */
    0x19, 0x00,                     /*   Usage Minimum (0) */
    0x2A, 0xFF, 0x03,               /*   Usage Maximum (0x3FF) */
    0x75, 0x10,                     /*   Report Size (16) */
    0x95, 0x01,                     /*   Report Count (1) */
    0x81, 0x00,                     /*   Input (Data, Array, Absolute) */
    0xC0                            /* End Collection */
};

/* True when any item of a well-formed descriptor declares this report id. */
static bool report_id_used(const uint8_t *d, size_t length, uint8_t id)
{
    size_t pos = 0;

    while (pos < length) {
        size_t size = d[pos] & 3u;

        if (size == 3)
            size = 4;
        if ((d[pos] & 0xFCu) == 0x84u && size != 0 && pos + 1 < length &&
            d[pos + 1] == id)
            return true;
        pos += 1 + size;
    }
    return false;
}

size_t ai_media_descriptor_build(const uint8_t *descriptor, size_t length, uint8_t *out,
                                 size_t capacity, struct ai_media_map *map)
{
    uint32_t id;

    if (!map)
        return 0;
    AI_MEMSET(map, sizeof(*map));
    if (!out || capacity < AI_MEDIA_COLLECTION_SIZE ||
        length > capacity - AI_MEDIA_COLLECTION_SIZE ||
        ai_hotkey_map_from_descriptor(descriptor, length, &map->keys) != AI_HOTKEY_OK)
        return 0;
    if (!map->keys.uses_report_ids || !map->keys.keys.present ||
        map->keys.keys.usage_min > AI_MEDIA_FIRST_KEY ||
        map->keys.keys.usage_max < AI_MEDIA_LAST_KEY)
        return 0;
    for (id = 1; id < AI_HID_REPORT_ID_CAPACITY; id++)
        if (!report_id_used(descriptor, length, (uint8_t)id))
            break;
    if (id == AI_HID_REPORT_ID_CAPACITY)
        return 0;
    AI_MEMCPY(out, descriptor, length);
    AI_MEMCPY(out + length, ai_media_collection, AI_MEDIA_COLLECTION_SIZE);
    out[length + AI_MEDIA_ID_OFFSET] = (uint8_t)id;
    map->report_id = (uint8_t)id;
    map->valid = true;
    return length + AI_MEDIA_COLLECTION_SIZE;
}

bool ai_media_process(const struct ai_media_map *map, struct ai_media_state *state,
                      bool media_first, const uint8_t *report, size_t length,
                      uint8_t *out, uint8_t consumer_report[AI_MEDIA_REPORT_SIZE])
{
    uint16_t active;
    uint32_t i;
    bool fn;

    if (!report || !out || length == 0)
        return false;
    AI_MEMCPY(out, report, length);
    if (!map || !state || !consumer_report || !map->valid ||
        !report_matches(&map->keys, map->keys.keys.report_id, report, length) ||
        ai_hotkey_field_value(&map->keys, &map->keys.fn, report, length) < 0)
        return false;
    /* Too many keys down: the slots do not tell which, keep the state.  A
     * taken key that is still listed stays hidden. */
    if (array_has(&map->keys, report, length, AI_KEY_ERROR_ROLLOVER, NULL)) {
        for (i = 0; i < AI_MEDIA_KEY_COUNT; i++)
            if ((state->swallowed & (1u << i)) != 0)
                (void)array_has(&map->keys, report, length, ai_media_keys[i].key, out);
        return false;
    }
    fn = read_bit(&map->keys, &map->keys.fn, report, length);
    active = state->active;
    for (i = 0; i < AI_MEDIA_KEY_COUNT; i++) {
        uint8_t bit = (uint8_t)(1u << i);

        if (!array_has(&map->keys, report, length, ai_media_keys[i].key, NULL)) {
            if ((state->swallowed & bit) != 0 && state->active == ai_media_keys[i].usage &&
                active == state->active)
                active = 0;
            state->down = (uint8_t)(state->down & ~bit);
            state->swallowed = (uint8_t)(state->swallowed & ~bit);
            continue;
        }
        /* Fn decides at the press; the key keeps that meaning until released. */
        if ((state->down & bit) == 0 && fn != media_first) {
            state->swallowed = (uint8_t)(state->swallowed | bit);
            active = ai_media_keys[i].usage;
        }
        state->down = (uint8_t)(state->down | bit);
        if ((state->swallowed & bit) != 0)
            (void)array_has(&map->keys, report, length, ai_media_keys[i].key, out);
    }
    if (active == state->active)
        return false;
    state->active = active;
    consumer_report[0] = map->report_id;
    consumer_report[1] = (uint8_t)(active & 0xFFu);
    consumer_report[2] = (uint8_t)(active >> 8);
    return true;
}

bool ai_media_deliver(struct ai_media_delivery *delivery, const uint8_t *report,
                      ai_media_submit submit, void *context)
{
    if (report) {
        AI_MEMCPY(delivery->report, report, AI_MEDIA_REPORT_SIZE);
        delivery->pending = true;
        delivery->tries = 0;
    }
    if (!delivery->pending)
        return false;
    if (submit(context, delivery->report)) {
        delivery->held = delivery->report[1] != 0 || delivery->report[2] != 0;
        delivery->pending = false;
    } else if (delivery->tries < AI_MEDIA_FAST_TRIES) {
        delivery->tries++;
    }
    return delivery->pending;
}

uint32_t ai_media_retry_ms(const struct ai_media_delivery *delivery)
{
    return delivery->tries < AI_MEDIA_FAST_TRIES ? 20u : 1000u;
}

void ai_media_stop(struct ai_media_delivery *delivery, uint8_t report_id,
                   ai_media_submit submit, void *context)
{
    uint8_t released[AI_MEDIA_REPORT_SIZE];

    if (delivery->held) {
        released[0] = report_id;
        released[1] = 0;
        released[2] = 0;
        (void)submit(context, released);
    }
    AI_MEMSET(delivery, sizeof(*delivery));
}
