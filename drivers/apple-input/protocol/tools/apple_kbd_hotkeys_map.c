/*
 * Host tool for the KB3 descriptor dump: parse a keyboard HID report
 * descriptor (raw bytes from AppleInputCapture.exe keyboard-descriptor)
 * with the same parser AppleInput runs, and print what the driver would do.
 *
 *   apple_kbd_hotkeys_map <descriptor.bin> [--capture <capture.bin>]
 *
 * With --capture, also decode a raw keyboard capture
 * (AppleInputCapture.exe capture-keyboard: AI_TRACKPAD_CAPTURE_BLOB, version 2)
 * report by report: Fn field value, F5/F6 and the step the driver would take.
 *
 * Exit 0 when the map is valid (hotkeys would be active), 3 when the parser
 * declines (reports would pass unchanged), 4 for a malformed capture, 1 on
 * I/O errors.
 */
#include <stdio.h>
#include <string.h>

#include "apple_kbd_hotkeys.h"

/* AI_TRACKPAD_CAPTURE_BLOB layout (apple_input_capture.h, version 2):
 * nine little-endian ULONGs, a 32-byte digest, then 16 records of
 * ULONG length + 512 bytes. */
#define CAP_HEADER 68u
#define CAP_RECORDS 16u
#define CAP_RECORD_BYTES 512u
#define CAP_RECORD (4u + CAP_RECORD_BYTES)
#define CAP_SIZE (CAP_HEADER + CAP_RECORDS * CAP_RECORD)

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static int key_down(const struct ai_hotkey_map *map, const uint8_t *report,
                    size_t length, uint8_t usage, const struct ai_hotkey_bit *bit)
{
    uint8_t slot;
    size_t index;

    if (!map->keys.present)
        return ai_hotkey_field_value(map, bit, report, length) > 0;
    if (map->uses_report_ids && (length == 0 || report[0] != map->keys.report_id))
        return 0;
    for (slot = 0; slot < map->keys.count; slot++) {
        index = (size_t)map->keys.byte_offset + slot + (map->uses_report_ids ? 1u : 0u);
        if (index < length && report[index] >= map->keys.logical_min &&
            (uint32_t)(report[index] - map->keys.logical_min) + map->keys.usage_min == usage)
            return 1;
    }
    return 0;
}

static int decode_capture(const struct ai_hotkey_map *map, const char *path)
{
    static uint8_t blob[CAP_SIZE + 1];
    static uint8_t out[CAP_RECORD_BYTES];
    struct ai_hotkey_state state;
    uint32_t count, index, length;
    int fn_seen = 0, value, step;
    const uint8_t *report;
    size_t size;
    FILE *file;

    file = fopen(path, "rb");
    if (!file) {
        perror(path);
        return 1;
    }
    size = fread(blob, 1, sizeof(blob), file);
    fclose(file);
    if (size != CAP_SIZE || le32(blob) != 2u || le32(blob + 4) != CAP_SIZE) {
        printf("capture=malformed size=%zu\n", size);
        return 4;
    }
    count = le32(blob + 24);
    if (count > CAP_RECORDS) {
        printf("capture=malformed count=%u\n", (unsigned)count);
        return 4;
    }
    memset(&state, 0, sizeof(state));
    printf("capture reports=%u dropped=%u trigger=%u\n", (unsigned)count,
           (unsigned)le32(blob + 28), (unsigned)le32(blob + 32));
    for (index = 0; index < count; index++) {
        report = blob + CAP_HEADER + index * CAP_RECORD + 4u;
        length = le32(report - 4);
        if (length == 0 || length > CAP_RECORD_BYTES) {
            printf("capture=malformed record=%u length=%u\n", (unsigned)index,
                   (unsigned)length);
            return 4;
        }
        value = ai_hotkey_field_value(map, &map->fn, report, length);
        if (value > 0)
            fn_seen = 1;
        step = ai_hotkey_process(map, &state, report, length, out);
        printf("report %u len=%u id=0x%02x fn_field=0x%02x fn=%d f5=%d f6=%d step=%s\n",
               (unsigned)index, (unsigned)length, (unsigned)report[0],
               (unsigned)(value < 0 ? 0 : value), value > 0 ? 1 : 0,
               key_down(map, report, length, AI_HOTKEY_USAGE_F5, &map->f5),
               key_down(map, report, length, AI_HOTKEY_USAGE_F6, &map->f6),
               step > 0 ? "+1" : step < 0 ? "-1" : "0");
    }
    printf("fn_seen=%d\n", fn_seen);
    return 0;
}

int main(int argc, char **argv)
{
    static uint8_t bytes[4096];
    struct ai_hotkey_map map;
    size_t length;
    FILE *file;
    int status;

    if (argc != 2 && !(argc == 4 && strcmp(argv[2], "--capture") == 0)) {
        fprintf(stderr, "usage: apple_kbd_hotkeys_map <descriptor.bin> [--capture <capture.bin>]\n");
        return 1;
    }
    file = fopen(argv[1], "rb");
    if (!file) {
        perror(argv[1]);
        return 1;
    }
    length = fread(bytes, 1, sizeof(bytes), file);
    fclose(file);
    status = ai_hotkey_map_from_descriptor(bytes, length, &map);
    printf("length=%zu\nstatus=%d\nvalid=%d\nuses_report_ids=%d\n", length, status,
           map.valid ? 1 : 0, map.uses_report_ids ? 1 : 0);
    printf("fn=%d report_id=%u bit_offset=%u bit_width=%u\n", map.fn.present ? 1 : 0,
           (unsigned)map.fn.report_id, (unsigned)map.fn.bit_offset,
           (unsigned)map.fn.bit_width);
    if (map.keys.present)
        printf("keys=array report_id=%u byte_offset=%u count=%u usage=0x%x..0x%x\n",
               (unsigned)map.keys.report_id, (unsigned)map.keys.byte_offset,
               (unsigned)map.keys.count, (unsigned)map.keys.usage_min,
               (unsigned)map.keys.usage_max);
    else
        printf("keys=bitmap f5=%d/%u f6=%d/%u\n", map.f5.present ? 1 : 0,
               (unsigned)map.f5.bit_offset, map.f6.present ? 1 : 0,
               (unsigned)map.f6.bit_offset);
    if (argc == 4) {
        int decoded = decode_capture(&map, argv[3]);
        if (decoded != 0)
            return decoded;
    }
    return map.valid ? 0 : 3;
}
