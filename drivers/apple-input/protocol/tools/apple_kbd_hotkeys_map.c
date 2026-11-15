/*
 * Host tool for the KB3 descriptor dump: parse a keyboard HID report
 * descriptor (raw bytes from AppleInputCapture.exe keyboard-descriptor)
 * with the same parser AppleInput runs, and print what the driver would do.
 *
 *   apple_kbd_hotkeys_map <descriptor.bin>
 *
 * Exit 0 when the map is valid (hotkeys would be active), 3 when the parser
 * declines (reports would pass unchanged), 1 on I/O errors.
 */
#include <stdio.h>

#include "apple_kbd_hotkeys.h"

int main(int argc, char **argv)
{
    static uint8_t bytes[4096];
    struct ai_hotkey_map map;
    size_t length;
    FILE *file;
    int status;

    if (argc != 2) {
        fprintf(stderr, "usage: apple_kbd_hotkeys_map <descriptor.bin>\n");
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
    return map.valid ? 0 : 3;
}
