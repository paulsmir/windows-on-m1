/* Per-sensor tables, selected at run time from CH_INFO_GET (like the Asahi
 * driver).  IMX248: presets Asahi isp-imx248.dtsi, setfile identity Asahi
 * isp-cam.c (first module revision; sub-revisions unresolved upstream). */
#include "apple_isp.h"

#include <stddef.h>

static const struct aisp_preset imx248_presets[] = {
    {0, 1296, 736, 1280, 720, 8, 8, 1280, 720},
    {0, 1296, 736, 960, 720, 168, 8, 960, 720},
    {0, 1296, 736, 960, 540, 8, 8, 1280, 720},
    {0, 1296, 736, 640, 480, 168, 8, 960, 720},
    {0, 1296, 736, 640, 360, 8, 8, 1280, 720},
    {0, 1296, 736, 320, 180, 8, 8, 1280, 720},
};

static const struct aisp_sensor sensors[] = {
    {
        .version = 0x248,
        .name = "IMX248",
        .presets = imx248_presets,
        .preset_count = sizeof(imx248_presets) / sizeof(imx248_presets[0]),
        .setfile_name = "isp_1820_01XX.dat",
        .setfile_magic = 0x18200103,
        .setfile_size = 0x442c,
    },
};

const struct aisp_sensor *aisp_sensor_lookup(uint32_t version)
{
    for (size_t i = 0; i < sizeof(sensors) / sizeof(sensors[0]); i++)
        if (sensors[i].version == version)
            return &sensors[i];
    return NULL;
}

const struct aisp_preset *aisp_sensor_preset(const struct aisp_sensor *s, uint32_t index)
{
    return s && index < s->preset_count ? &s->presets[index] : NULL;
}
