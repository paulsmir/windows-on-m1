/* Apple ISP firmware command encoders (CISP_CMD_*).
 * Field offsets, insize/outsize and traced values follow m1n1
 * proxyclient/m1n1/fw/isp/isp_cmd.py and isp_vid.py ch_start(). */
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
    {CISP_CMD_BUILDINFO, "CISP_CMD_BUILDINFO"},
    {CISP_CMD_SET_ISP_PMU_BASE, "CISP_CMD_SET_ISP_PMU_BASE"},
    {CISP_CMD_PMP_CTRL_SET, "CISP_CMD_PMP_CTRL_SET"},
    {CISP_CMD_TRACE_ENABLE, "CISP_CMD_TRACE_ENABLE"},
    {CISP_CMD_CH_START, "CISP_CMD_CH_START"},
    {CISP_CMD_CH_STOP, "CISP_CMD_CH_STOP"},
    {CISP_CMD_CH_CAMERA_CONFIG_CURRENT_GET, "CISP_CMD_CH_CAMERA_CONFIG_CURRENT_GET"},
    {CISP_CMD_CH_CAMERA_CONFIG_GET, "CISP_CMD_CH_CAMERA_CONFIG_GET"},
    {CISP_CMD_CH_CAMERA_CONFIG_SELECT, "CISP_CMD_CH_CAMERA_CONFIG_SELECT"},
    {CISP_CMD_CH_INFO_GET, "CISP_CMD_CH_INFO_GET"},
    {CISP_CMD_CH_BUFFER_RECYCLE_STOP, "CISP_CMD_CH_BUFFER_RECYCLE_STOP"},
    {CISP_CMD_CH_SIF_PIXEL_FORMAT_SET, "CISP_CMD_CH_SIF_PIXEL_FORMAT_SET"},
    {CISP_CMD_CH_BUFFER_POOL_CONFIG_SET, "CISP_CMD_CH_BUFFER_POOL_CONFIG_SET"},
    {CISP_CMD_CH_SBS_ENABLE, "CISP_CMD_CH_SBS_ENABLE"},
    {CISP_CMD_CH_AE_FRAME_RATE_MAX_SET, "CISP_CMD_CH_AE_FRAME_RATE_MAX_SET"},
    {CISP_CMD_CH_AE_FRAME_RATE_MIN_SET, "CISP_CMD_CH_AE_FRAME_RATE_MIN_SET"},
    {CISP_CMD_CH_AE_STABILITY_SET, "CISP_CMD_CH_AE_STABILITY_SET"},
    {CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET, "CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET"},
    {CISP_CMD_CH_CROP_SET, "CISP_CMD_CH_CROP_SET"},
    {CISP_CMD_CH_CNR_START, "CISP_CMD_CH_CNR_START"},
    {CISP_CMD_CH_MBNR_ENABLE, "CISP_CMD_CH_MBNR_ENABLE"},
    {CISP_CMD_CH_OUTPUT_CONFIG_SET, "CISP_CMD_CH_OUTPUT_CONFIG_SET"},
    {CISP_CMD_CH_PREVIEW_STREAM_SET, "CISP_CMD_CH_PREVIEW_STREAM_SET"},
    {CISP_CMD_SET_DSID_CLR_REG_BASE2, "CISP_CMD_SET_DSID_CLR_REG_BASE2"},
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

/* Command = { u32 0, u32 opcode, fields... }.  `words` lists the 32-bit
 * fields after the opcode; 64-bit fields are passed as two words lo, hi. */
static void build(struct aisp_cmd *c, uint32_t op, uint32_t insize, uint32_t outsize,
                  const uint32_t *words, uint32_t nwords)
{
    memset(c, 0, sizeof(*c));
    c->opcode = op;
    c->insize = insize;
    c->outsize = outsize;
    aisp_put32(c->buf + 4, op);
    for (uint32_t i = 0; i < nwords; i++)
        aisp_put32(c->buf + 8 + 4 * i, words[i]);
    c->len = 8 + 4 * nwords;
}

#define LO(x) ((uint32_t)(uint64_t)(x))
#define HI(x) ((uint32_t)((uint64_t)(x) >> 32))
#define W(...) (const uint32_t[]){__VA_ARGS__}, (uint32_t)(sizeof((const uint32_t[]){__VA_ARGS__}) / 4)

void aisp_soc_addrs_t8103(struct aisp_soc_addrs *a)
{
    a->pmu_base = 0x23b704000ull;
    a->pmp_clock_scratch = 0x23b738010ull;
    a->pmp_bw_scratch = 0x23b73800cull;
    a->pmp_doorbell = 0x23bc3c000ull;
    for (unsigned i = 0; i < 4; i++)
        a->dsid_base[i] = 0x200014000ull + 0x40000ull * i;
}

static const struct aisp_preset imx248[AISP_PRESET_COUNT] = {
    {0, 1296, 736, 1280, 720, 8, 8, 1280, 720},
    {0, 1296, 736, 960, 720, 168, 8, 960, 720},
    {0, 1296, 736, 960, 540, 8, 8, 1280, 720},
    {0, 1296, 736, 640, 480, 168, 8, 960, 720},
    {0, 1296, 736, 640, 360, 8, 8, 1280, 720},
    {0, 1296, 736, 320, 180, 8, 8, 1280, 720},
};

const struct aisp_preset *aisp_preset_imx248(uint32_t index)
{
    return index < AISP_PRESET_COUNT ? &imx248[index] : NULL;
}

uint32_t aisp_fps_q8(uint32_t fps_num, uint32_t fps_den)
{
    if (fps_den == 0)
        return 0;
    return (uint32_t)(((uint64_t)fps_num << 8) / fps_den);
}

uint32_t aisp_nv12_luma_size(uint32_t w, uint32_t h) { return w * h; }
uint32_t aisp_nv12_chroma_size(uint32_t w, uint32_t h) { return w * h / 2; }

static int check_preset(const struct aisp_preset *p)
{
    if (!p || p->out_w == 0 || p->out_h == 0 || (p->out_w & 1) || (p->out_h & 1) ||
        p->crop_x + p->crop_w > p->in_w || p->crop_y + p->crop_h > p->in_h ||
        p->out_w > p->crop_w || p->out_h > p->crop_h)
        return AISP_E_ARG;
    return AISP_OK;
}

int aisp_plan_stream_start(const struct aisp_stream_cfg *cfg, struct aisp_cmd *out,
                           uint32_t cap, uint32_t *count)
{
    if (!cfg || !out || !count || check_preset(cfg->preset))
        return AISP_E_ARG;
    uint32_t fps = aisp_fps_q8(cfg->fps_num, cfg->fps_den);
    if (fps == 0 || fps > (60u << 8))
        return AISP_E_ARG;
    const struct aisp_preset *p = cfg->preset;
    const struct aisp_soc_addrs *s = &cfg->soc;
    uint32_t ch = cfg->chan, n = 0;
    struct aisp_cmd tmp[AISP_PLAN_MAX];

    /* Session (firmware-global) part. */
    build(&tmp[n++], CISP_CMD_PRINT_ENABLE, 0xc, 0xc, W(1));
    build(&tmp[n++], CISP_CMD_TRACE_ENABLE, 0xc, 0xc, W(0, 0));
    build(&tmp[n++], CISP_CMD_SET_ISP_PMU_BASE, 0x10, 0x10, W(LO(s->pmu_base), HI(s->pmu_base)));
    build(&tmp[n++], CISP_CMD_SET_DSID_CLR_REG_BASE2, 0x38, 0x0,
          W(LO(s->dsid_base[0]), HI(s->dsid_base[0]), LO(s->dsid_base[1]), HI(s->dsid_base[1]),
            LO(s->dsid_base[2]), HI(s->dsid_base[2]), LO(s->dsid_base[3]), HI(s->dsid_base[3]),
            0x1000, 0x1000, 0x1000, 0x1000));
    /* PMP_CTRL_SET packs two u64s at the unaligned offsets 0x1c and 0x24. */
    build(&tmp[n++], CISP_CMD_PMP_CTRL_SET, 0x38, 0x0,
          W(LO(s->pmp_clock_scratch), HI(s->pmp_clock_scratch), LO(s->pmp_doorbell),
            HI(s->pmp_doorbell), 0x401, LO(s->pmp_bw_scratch), HI(s->pmp_bw_scratch),
            LO(s->pmp_doorbell), HI(s->pmp_doorbell), 0x400, 0x1000, 0x1000));
    build(&tmp[n++], CISP_CMD_START, 0xc, 0xc, W(0, 0));

    /* Channel configuration. */
    build(&tmp[n++], CISP_CMD_CH_CAMERA_CONFIG_SELECT, 0x10, 0x10,
          W(ch, p->config_index, 0, 0, 0));
    build(&tmp[n++], CISP_CMD_CH_SBS_ENABLE, 0x10, 0x10, W(ch, 1));
    build(&tmp[n++], CISP_CMD_CH_CROP_SET, 0x1c, 0x1c,
          W(ch, p->crop_x, p->crop_y, p->crop_w, p->crop_h, 1));
    build(&tmp[n++], CISP_CMD_CH_OUTPUT_CONFIG_SET, 0x38, 0x38,
          W(ch, p->out_w, p->out_h, 1, 0, p->out_w, p->out_w, 0, 0, p->out_h, 0, p->out_w, 0));
    build(&tmp[n++], CISP_CMD_CH_PREVIEW_STREAM_SET, 0x10, 0x10, W(ch, 1));
    build(&tmp[n++], CISP_CMD_CH_CNR_START, 0xc, 0xc, W(ch, 1));
    build(&tmp[n++], CISP_CMD_CH_MBNR_ENABLE, 0x18, 0x18, W(ch, 0, 1, 1));
    if (cfg->temporal_filter) {
        build(&tmp[n++], CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START, 0x14, 0x14, W(ch, 1, 0, 1));
        build(&tmp[n++], CISP_CMD_APPLE_CH_MOTION_HISTORY_START, 0xc, 0xc, W(ch, 1));
        build(&tmp[n++], CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE, 0xc, 0xc, W(ch, 1));
    }
    build(&tmp[n++], CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET, 0x24, 0x24,
          W(ch, 0xb8, 0x2000200, 0x280800, 0xe10028, 0xa0399, 0x3cc02cc, 0, 0));
    build(&tmp[n++], CISP_CMD_APPLE_CH_AE_METERING_MODE_SET, 0x10, 0x10, W(ch, 3));
    build(&tmp[n++], CISP_CMD_CH_AE_STABILITY_SET, 0x10, 0x10, W(ch, 0x20));
    build(&tmp[n++], CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET, 0x10, 0x10, W(ch, 0x14));
    build(&tmp[n++], CISP_CMD_CH_SIF_PIXEL_FORMAT_SET, 0x14, 0x14, W(ch, 0x103, 0));
    build(&tmp[n++], CISP_CMD_CH_AE_FRAME_RATE_MAX_SET, 0x10, 0x10, W(ch, fps));
    build(&tmp[n++], CISP_CMD_CH_AE_FRAME_RATE_MIN_SET, 0x10, 0x10, W(ch, fps));
    {
        /* chan, 0x100008, meta size, meta size, 0x7c zero bytes, dataBlocks. */
        uint32_t w[1 + 3 + 31 + 1] = {0};
        w[0] = ch;
        w[1] = 0x100008;
        w[2] = AISP_META_BUF_SIZE;
        w[3] = AISP_META_BUF_SIZE;
        w[35] = 1;
        build(&tmp[n++], CISP_CMD_CH_BUFFER_POOL_CONFIG_SET, 0x9c, 0x9c, w, 36);
    }
    if (n > cap)
        return AISP_E_NOMEM;
    memcpy(out, tmp, n * sizeof(tmp[0]));
    *count = n;
    return AISP_OK;
}

int aisp_cmd_ch_start(uint32_t chan, struct aisp_cmd *out)
{
    if (!out)
        return AISP_E_ARG;
    build(out, CISP_CMD_CH_START, 0xc, 0xc, W(chan));
    return AISP_OK;
}

int aisp_plan_stream_stop(uint32_t chan, struct aisp_cmd *out, uint32_t cap, uint32_t *count)
{
    if (!out || !count || cap < 3)
        return AISP_E_ARG;
    build(&out[0], CISP_CMD_CH_BUFFER_RECYCLE_STOP, 0xc, 0xc, W(chan));
    build(&out[1], CISP_CMD_CH_STOP, 0xc, 0xc, W(chan));
    build(&out[2], CISP_CMD_STOP, 0xc, 0xc, W(0));
    *count = 3;
    return AISP_OK;
}

/* ------------------------------------------------------------ stream --- */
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
