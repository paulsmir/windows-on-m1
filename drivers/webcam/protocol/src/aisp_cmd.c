/* Apple ISP firmware command encoders (CISP_CMD_*).
 * Layouts, sizes and the command order follow the Asahi Linux ISP driver
 * (drivers/media/platform/apple/isp/isp-cmd.{c,h}, isp-cam.c, isp-fw.c at
 * 77cb8f24; read for behaviour only, nothing copied) and agree byte-for-byte
 * with the m1n1 proxyclient traces where both exist. */
#include "apple_isp.h"
#include "aisp_internal.h"

#include <string.h>

static const struct {
    uint32_t op;
    const char *name;
} names[] = {
    {CISP_CMD_START, "CISP_CMD_START"},
    {CISP_CMD_STOP, "CISP_CMD_STOP"},
    {CISP_CMD_CONFIG_GET, "CISP_CMD_CONFIG_GET"},
    {CISP_CMD_PRINT_ENABLE, "CISP_CMD_PRINT_ENABLE"},
    {CISP_CMD_POWER_DOWN, "CISP_CMD_POWER_DOWN"},
    {CISP_CMD_SET_ISP_PMU_BASE, "CISP_CMD_SET_ISP_PMU_BASE"},
    {CISP_CMD_PMP_CTRL_SET, "CISP_CMD_PMP_CTRL_SET"},
    {CISP_CMD_TRACE_ENABLE, "CISP_CMD_TRACE_ENABLE"},
    {CISP_CMD_SUSPEND, "CISP_CMD_SUSPEND"},
    {CISP_CMD_FLICKER_SENSOR_SET, "CISP_CMD_FLICKER_SENSOR_SET"},
    {CISP_CMD_CH_START, "CISP_CMD_CH_START"},
    {CISP_CMD_CH_STOP, "CISP_CMD_CH_STOP"},
    {CISP_CMD_CH_BUFFER_RETURN, "CISP_CMD_CH_BUFFER_RETURN"},
    {CISP_CMD_CH_CAMERA_CONFIG_GET, "CISP_CMD_CH_CAMERA_CONFIG_GET"},
    {CISP_CMD_CH_CAMERA_CONFIG_SELECT, "CISP_CMD_CH_CAMERA_CONFIG_SELECT"},
    {CISP_CMD_CH_INFO_GET, "CISP_CMD_CH_INFO_GET"},
    {CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET, "CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET"},
    {CISP_CMD_CH_BUFFER_RECYCLE_START, "CISP_CMD_CH_BUFFER_RECYCLE_START"},
    {CISP_CMD_CH_SET_FILE_LOAD, "CISP_CMD_CH_SET_FILE_LOAD"},
    {CISP_CMD_CH_SIF_PIXEL_FORMAT_SET, "CISP_CMD_CH_SIF_PIXEL_FORMAT_SET"},
    {CISP_CMD_CH_BUFFER_POOL_CONFIG_SET, "CISP_CMD_CH_BUFFER_POOL_CONFIG_SET"},
    {CISP_CMD_CH_SBS_ENABLE, "CISP_CMD_CH_SBS_ENABLE"},
    {CISP_CMD_CH_AE_FRAME_RATE_MAX_SET, "CISP_CMD_CH_AE_FRAME_RATE_MAX_SET"},
    {CISP_CMD_CH_AE_FRAME_RATE_MIN_SET, "CISP_CMD_CH_AE_FRAME_RATE_MIN_SET"},
    {CISP_CMD_CH_AE_STABILITY_SET, "CISP_CMD_CH_AE_STABILITY_SET"},
    {CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET, "CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET"},
    {CISP_CMD_CH_CROP_SET, "CISP_CMD_CH_CROP_SET"},
    {CISP_CMD_CH_CROP_SCL1_SET, "CISP_CMD_CH_CROP_SCL1_SET"},
    {CISP_CMD_CH_LPDP_HS_RECEIVER_TUNING_SET, "CISP_CMD_CH_LPDP_HS_RECEIVER_TUNING_SET"},
    {CISP_CMD_CH_CNR_START, "CISP_CMD_CH_CNR_START"},
    {CISP_CMD_CH_MBNR_ENABLE, "CISP_CMD_CH_MBNR_ENABLE"},
    {CISP_CMD_CH_OUTPUT_CONFIG_SET, "CISP_CMD_CH_OUTPUT_CONFIG_SET"},
    {CISP_CMD_CH_OUTPUT_CONFIG_SCL1_SET, "CISP_CMD_CH_OUTPUT_CONFIG_SCL1_SET"},
    {CISP_CMD_CH_PREVIEW_STREAM_SET, "CISP_CMD_CH_PREVIEW_STREAM_SET"},
    {CISP_CMD_SET_DSID_CLR_REG_BASE2, "CISP_CMD_SET_DSID_CLR_REG_BASE2"},
    {CISP_CMD_SET_DSID_CLR_REG_BASE, "CISP_CMD_SET_DSID_CLR_REG_BASE"},
    {CISP_CMD_APPLE_CH_AE_METERING_MODE_SET, "CISP_CMD_APPLE_CH_AE_METERING_MODE_SET"},
    {CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET,
     "CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET"},
    {CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START, "CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START"},
    {CISP_CMD_APPLE_CH_MOTION_HISTORY_START, "CISP_CMD_APPLE_CH_MOTION_HISTORY_START"},
    {CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE, "CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE"},
};

const char *aisp_opcode_name(uint32_t opcode)
{
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (names[i].op == opcode)
            return names[i].name;
    return "CISP_CMD_UNKNOWN";
}

void aisp_cmd_request(const struct aisp_cmd *cmd, uint64_t cmd_iova, struct aisp_msg *msg)
{
    memset(msg, 0, sizeof(*msg));
    msg->arg[0] = cmd_iova;
    msg->arg[1] = cmd->insize;
    msg->arg[2] = cmd->outsize;
}

enum dir { IN, INOUT, OUT };

/* Builds { u64 opcode << 32, words... } of exactly `size` bytes. */
static void build(struct aisp_cmd *c, uint32_t op, uint32_t size, enum dir d,
                  const uint32_t *words, uint32_t nwords)
{
    memset(c, 0, sizeof(*c));
    c->opcode = op;
    c->len = size;
    c->insize = size;
    c->outsize = d == IN ? 0 : size;
    aisp_put32(c->buf + 4, op);
    for (uint32_t i = 0; i < nwords && 8 + 4 * i + 4 <= size; i++)
        aisp_put32(c->buf + 8 + 4 * i, words[i]);
}

#define LO(x) ((uint32_t)(uint64_t)(x))
#define HI(x) ((uint32_t)((uint64_t)(x) >> 32))
#define W(...) (const uint32_t[]){__VA_ARGS__}, (uint32_t)(sizeof((const uint32_t[]){__VA_ARGS__}) / 4)
#define NONE NULL, 0

uint32_t aisp_fps_q8(uint32_t fps_num, uint32_t fps_den)
{
    if (fps_den == 0)
        return 0;
    return (uint32_t)(((uint64_t)fps_num << 8) / fps_den);
}

uint32_t aisp_nv12_stride(uint32_t w) { return (w + AISP_STRIDE_ALIGN - 1) & ~(AISP_STRIDE_ALIGN - 1); }
uint32_t aisp_nv12_luma_size(uint32_t w, uint32_t h) { return aisp_nv12_stride(w) * h; }
uint32_t aisp_nv12_chroma_size(uint32_t w, uint32_t h) { return aisp_nv12_stride(w) * h / 2; }

int aisp_setfile_check(const struct aisp_sensor *sensor, const uint8_t *data, size_t len,
                       uint32_t *load_size)
{
    if (!sensor || !sensor->setfile_size || !data || !load_size || len < sensor->setfile_size ||
        sensor->setfile_size > AISP_DATA_SURFACE_SIZE)
        return AISP_E_FORMAT;
    uint32_t magic = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) |
                     (uint32_t)data[3];
    if (magic != sensor->setfile_magic)
        return AISP_E_FORMAT;
    *load_size = sensor->setfile_size; /* Asahi loads exactly the table size */
    return AISP_OK;
}

static int check_preset(const struct aisp_preset *p)
{
    if (!p || p->out_w == 0 || p->out_h == 0 || (p->out_w & 1) || (p->out_h & 1) ||
        p->crop_x + p->crop_w > p->in_w || p->crop_y + p->crop_h > p->in_h ||
        p->out_w > p->crop_w || p->out_h > p->crop_h)
        return AISP_E_ARG;
    return AISP_OK;
}

static int emit(struct aisp_cmd *out, uint32_t cap, uint32_t *n, const struct aisp_cmd *c)
{
    if (*n >= cap)
        return AISP_E_NOMEM;
    out[(*n)++] = *c;
    return AISP_OK;
}

int aisp_plan_session_start(const struct aisp_soc_addrs *s, struct aisp_cmd *out, uint32_t cap,
                            uint32_t *count)
{
    struct aisp_cmd c;
    uint32_t n = 0;
    if (!s || !out || !count)
        return AISP_E_ARG;
    build(&c, CISP_CMD_PRINT_ENABLE, 0xc, INOUT, W(1));
    if (emit(out, cap, &n, &c)) return AISP_E_NOMEM;
    build(&c, CISP_CMD_SET_ISP_PMU_BASE, 0x10, IN, W(LO(s->pmu_base), HI(s->pmu_base)));
    if (emit(out, cap, &n, &c)) return AISP_E_NOMEM;
    if (s->dsid_count == 4)
        build(&c, CISP_CMD_SET_DSID_CLR_REG_BASE2, 0x38, IN,
              W(LO(s->dsid_base[0]), HI(s->dsid_base[0]), LO(s->dsid_base[1]), HI(s->dsid_base[1]),
                LO(s->dsid_base[2]), HI(s->dsid_base[2]), LO(s->dsid_base[3]), HI(s->dsid_base[3]),
                s->dsid_range[0], s->dsid_range[1], s->dsid_range[2], s->dsid_range[3]));
    else if (s->dsid_count == 1) /* Asahi cmd_set_dsid_clr_req_base: u64 base, u32 range */
        build(&c, CISP_CMD_SET_DSID_CLR_REG_BASE, 0x14, IN,
              W(LO(s->dsid_base[0]), HI(s->dsid_base[0]), s->dsid_range[0]));
    else
        return AISP_E_ARG;
    if (emit(out, cap, &n, &c)) return AISP_E_NOMEM;
    /* { scratch u64, base u64, u8 bit, u8 size, u16 pad } twice: the second
     * pair starts at the unaligned offset 0x1c. */
    build(&c, CISP_CMD_PMP_CTRL_SET, 0x30, IN,
          W(LO(s->clock_scratch), HI(s->clock_scratch), LO(s->clock_base), HI(s->clock_base),
            (uint32_t)s->clock_bit | ((uint32_t)s->clock_size << 8), LO(s->bandwidth_scratch),
            HI(s->bandwidth_scratch), LO(s->bandwidth_base), HI(s->bandwidth_base),
            (uint32_t)s->bandwidth_bit | ((uint32_t)s->bandwidth_size << 8)));
    if (emit(out, cap, &n, &c)) return AISP_E_NOMEM;
    build(&c, CISP_CMD_START, 0xc, IN, W(0));
    if (emit(out, cap, &n, &c)) return AISP_E_NOMEM;
    *count = n;
    return AISP_OK;
}

int aisp_plan_capture(const struct aisp_stream_cfg *cfg, struct aisp_cmd *out, uint32_t cap,
                      uint32_t *count)
{
    struct aisp_cmd c;
    uint32_t n = 0;
    if (!cfg || !out || !count || check_preset(cfg->preset))
        return AISP_E_ARG;
    if (cfg->fps_max_q8 == 0 || cfg->fps_min_q8 == 0 || cfg->fps_min_q8 > cfg->fps_max_q8 ||
        cfg->fps_max_q8 > (60u << 8) || !cfg->soc || cfg->soc->meta_size == 0)
        return AISP_E_ARG;
    const struct aisp_preset *p = cfg->preset;
    uint32_t ch = cfg->chan, stride = aisp_nv12_stride(p->out_w);

#define E(...)                                        \
    do {                                              \
        build(&c, __VA_ARGS__);                       \
        if (emit(out, cap, &n, &c))                   \
            return AISP_E_NOMEM;                      \
    } while (0)

    E(CISP_CMD_FLICKER_SENSOR_SET, 0xc, INOUT, W(0));
    if (cfg->setfile_iova) {
        if (cfg->setfile_size == 0)
            return AISP_E_ARG;
        if (aisp_fw_setfile_load64(cfg->fw))
            E(CISP_CMD_CH_SET_FILE_LOAD, 0x18, IN,
              W(ch, LO(cfg->setfile_iova), HI(cfg->setfile_iova), cfg->setfile_size));
        else if (cfg->setfile_iova <= 0xffffffffull)
            E(CISP_CMD_CH_SET_FILE_LOAD, 0x14, IN, W(ch, LO(cfg->setfile_iova), cfg->setfile_size));
        else
            return AISP_E_RANGE;
    }
    if (cfg->soc->lpdp)
        E(CISP_CMD_CH_LPDP_HS_RECEIVER_TUNING_SET, 0x14, IN, W(ch, 1, 15)); /* Asahi values */
    E(CISP_CMD_CH_SBS_ENABLE, 0x10, IN, W(ch, 1));
    E(CISP_CMD_CH_CAMERA_CONFIG_SELECT, 0x10, IN, W(ch, p->config_index));
    E(CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET, 0x10, IN, W(ch, 1)); /* EMPTY_ONLY */
    E(CISP_CMD_CH_BUFFER_RECYCLE_START, 0xc, IN, W(ch));
    E(cfg->soc->scl1 ? CISP_CMD_CH_CROP_SCL1_SET : CISP_CMD_CH_CROP_SET, 0x1c, IN,
      W(ch, p->crop_x, p->crop_y, p->crop_w, p->crop_h));
    /* width, height, colorspace REC709, format YUV_2PLANE, strides[3],
     * padding rows, height, compress, width. */
    E(cfg->soc->scl1 ? CISP_CMD_CH_OUTPUT_CONFIG_SCL1_SET : CISP_CMD_CH_OUTPUT_CONFIG_SET, 0x38, IN,
      W(ch, p->out_w, p->out_h, 1, 0, stride, stride, 0, 0, p->out_h, 0, p->out_w));
    E(CISP_CMD_CH_PREVIEW_STREAM_SET, 0x10, IN, W(ch, 1));
    E(CISP_CMD_CH_CNR_START, 0xc, IN, W(ch));
    E(CISP_CMD_CH_MBNR_ENABLE, 0x18, IN, W(ch, 0, 1, 1)); /* use case 0, ENABLE, chroma */
    E(CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET, 0x24, INOUT,
      W(ch, 0xb8, 0x2000200, 0x280800, 0xe10028, 0xa0399, 0x3cc02cc));
    E(CISP_CMD_APPLE_CH_AE_METERING_MODE_SET, 0x10, IN, W(ch, 3));
    E(CISP_CMD_CH_AE_STABILITY_SET, 0x10, IN, W(ch, 32));
    E(CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET, 0x10, IN, W(ch, 20));
    E(CISP_CMD_CH_SIF_PIXEL_FORMAT_SET, 0x14, IN, W(ch, 3u | (1u << 8), 0)); /* format 3, type 1 */
    E(CISP_CMD_CH_AE_FRAME_RATE_MAX_SET, 0x10, IN, W(ch, cfg->fps_max_q8));
    E(CISP_CMD_CH_AE_FRAME_RATE_MIN_SET, 0x10, IN, W(ch, cfg->fps_min_q8));
    E(CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START, 0x14, IN, W(ch, 1, cfg->temporal_filter));
    E(CISP_CMD_APPLE_CH_MOTION_HISTORY_START, 0xc, IN, W(ch));
    E(CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE, 0xc, IN, W(ch));
    {
        /* chan, type | count << 16, meta size x2, 3 x u64 0, 0x19 x u32 0,
         * data_blocks = 1 @0x94, compress = 0 @0x98. */
        uint32_t w[36] = {0};
        w[0] = ch;
        w[2] = cfg->soc->meta_size;
        w[3] = cfg->soc->meta_size;
        w[35] = 1;
        w[1] = AISP_POOL_META | (AISP_MAX_BUFFERS << 16);
        E(CISP_CMD_CH_BUFFER_POOL_CONFIG_SET, 0x9c, INOUT, w, 36);
        w[1] = AISP_POOL_META_CAPTURE | (AISP_MAX_BUFFERS << 16);
        E(CISP_CMD_CH_BUFFER_POOL_CONFIG_SET, 0x9c, INOUT, w, 36);
    }
#undef E
    *count = n;
    return AISP_OK;
}

int aisp_cmd_ch_start(uint32_t chan, struct aisp_cmd *out)
{
    if (!out)
        return AISP_E_ARG;
    build(out, CISP_CMD_CH_START, 0xc, IN, W(chan));
    return AISP_OK;
}

int aisp_plan_capture_stop(uint32_t chan, struct aisp_cmd *out, uint32_t cap, uint32_t *count)
{
    if (!out || !count || cap < 2)
        return AISP_E_ARG;
    build(&out[0], CISP_CMD_CH_STOP, 0xc, IN, W(chan));
    build(&out[1], CISP_CMD_CH_BUFFER_RETURN, 0xc, IN, W(chan));
    *count = 2;
    return AISP_OK;
}

int aisp_cmd_suspend(struct aisp_cmd *out)
{
    if (!out)
        return AISP_E_ARG;
    build(out, CISP_CMD_SUSPEND, 0x8, IN, NONE);
    return AISP_OK;
}

int aisp_cmd_config_get(struct aisp_cmd *out)
{
    if (!out)
        return AISP_E_ARG;
    build(out, CISP_CMD_CONFIG_GET, 0x1c, OUT, NONE);
    return AISP_OK;
}

int aisp_cmd_ch_info_get(uint32_t chan, struct aisp_cmd *out)
{
    if (!out)
        return AISP_E_ARG;
    build(out, CISP_CMD_CH_INFO_GET, 0x118, OUT, W(chan));
    return AISP_OK;
}

int aisp_config_decode(const uint8_t *buf, size_t len, struct aisp_config_info *out)
{
    if (!buf || !out || len < 0x1c || aisp_get32(buf + 4) != CISP_CMD_CONFIG_GET)
        return AISP_E_FORMAT;
    out->timestamp_freq = aisp_get32(buf + 0x8);
    out->num_channels = aisp_get32(buf + 0xc);
    return out->num_channels ? AISP_OK : AISP_E_STATE;
}

int aisp_ch_info_decode(const uint8_t *buf, size_t len, struct aisp_ch_info *out)
{
    if (!buf || !out || len < 0x118 || aisp_get32(buf + 4) != CISP_CMD_CH_INFO_GET)
        return AISP_E_FORMAT;
    memset(out, 0, sizeof(*out));
    out->version = aisp_get32(buf + 0x20);
    out->num_presets = aisp_get32(buf + 0x60);
    out->timestamp_freq = aisp_get32(buf + 0x98);
    for (unsigned i = 0; i < 20; i++) {
        uint8_t ch = buf[0x9e + i];
        out->module_sn[i] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : 0;
        if (!ch)
            break;
    }
    return AISP_OK;
}

/* ------------------------------------------------------------ stream --- */
bool aisp_stream_needs_teardown(enum aisp_stream_state s)
{
    return s == AISP_STREAM_CONFIGURED || s == AISP_STREAM_STREAMING || s == AISP_STREAM_STOPPING ||
           s == AISP_STREAM_FAULT;
}

int aisp_stream_teardown_done(enum aisp_stream_state s, enum aisp_stream_state *next)
{
    int rc = AISP_OK;
    if (!next)
        return AISP_E_ARG;
    if (s == AISP_STREAM_FAULT)
        rc = aisp_stream_next(s, AISP_EV_RESET, &s);
    if (rc == AISP_OK && (s == AISP_STREAM_CONFIGURED || s == AISP_STREAM_STREAMING))
        rc = aisp_stream_next(s, AISP_EV_STOP, &s);
    if (rc == AISP_OK && s == AISP_STREAM_STOPPING)
        rc = aisp_stream_next(s, AISP_EV_CH_STOP_ACK, &s);
    if (rc == AISP_OK)
        *next = s;
    return rc;
}

int aisp_stream_next(enum aisp_stream_state s, enum aisp_stream_event ev,
                     enum aisp_stream_state *next)
{
    enum aisp_stream_state n = AISP_STREAM_FAULT;
    if (ev == AISP_EV_FAULT) {
        n = AISP_STREAM_FAULT;
    } else if (ev == AISP_EV_RESET) {
        if (s != AISP_STREAM_FAULT && s != AISP_STREAM_IDLE)
            return AISP_E_STATE;
        n = AISP_STREAM_IDLE;
    } else {
        switch (s) {
        case AISP_STREAM_IDLE:
            if (ev != AISP_EV_CONFIGURE)
                return AISP_E_STATE;
            n = AISP_STREAM_CONFIGURED;
            break;
        case AISP_STREAM_CONFIGURED:
            if (ev == AISP_EV_CH_START_ACK)
                n = AISP_STREAM_STREAMING;
            else if (ev == AISP_EV_STOP)
                n = AISP_STREAM_STOPPING;
            else
                return AISP_E_STATE;
            break;
        case AISP_STREAM_STREAMING:
            if (ev != AISP_EV_STOP)
                return AISP_E_STATE;
            n = AISP_STREAM_STOPPING;
            break;
        case AISP_STREAM_STOPPING:
            if (ev != AISP_EV_CH_STOP_ACK)
                return AISP_E_STATE;
            n = AISP_STREAM_IDLE;
            break;
        default:
            return AISP_E_STATE;
        }
    }
    *next = n;
    return AISP_OK;
}

bool aisp_stream_may_deliver(enum aisp_stream_state s) { return s == AISP_STREAM_STREAMING; }

bool aisp_cmd_allowed(enum aisp_stream_state s, bool client_acquired, uint32_t opcode)
{
    if (opcode == CISP_CMD_CH_START)
        return s == AISP_STREAM_CONFIGURED && client_acquired;
    return true;
}

enum aisp_frame_action aisp_frame_disposition(enum aisp_stream_state s, bool rendered)
{
    return rendered && aisp_stream_may_deliver(s) ? AISP_FRAME_DELIVER : AISP_FRAME_RECYCLE_UNREAD;
}

uint32_t aisp_formats_select(const struct aisp_sensor *s, bool fixed, const struct aisp_preset **out,
                             uint32_t cap)
{
    if (!s || !out || cap == 0 || s->preset_count == 0 || !s->presets)
        return 0;
    if (!fixed) {
        if (s->preset_count > cap)
            return 0;
        for (uint32_t i = 0; i < s->preset_count; i++)
            out[i] = &s->presets[i];
        return s->preset_count;
    }
    const struct aisp_preset *best = &s->presets[0];
    for (uint32_t i = 1; i < s->preset_count; i++)
        if ((uint64_t)s->presets[i].out_w * s->presets[i].out_h > (uint64_t)best->out_w * best->out_h)
            best = &s->presets[i];
    out[0] = best;
    return 1;
}
