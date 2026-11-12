/*
 * Apple ISP (t8103 / J313 FaceTime HD camera) host protocol, portable C11.
 *
 * Pure encoders/decoders and state machines.  No OS calls: MMIO, DMA memory
 * and delays go through struct aisp_ops so the same code runs in the Windows
 * kernel driver and in the host test (tests/test_apple_isp_protocol.py).
 *
 * Sources (read 2026-11-12, behaviour reference only, no code copied):
 *   m1n1  proxyclient/m1n1/hw/isp.py            register offsets   [M1N1-HW]
 *   m1n1  proxyclient/m1n1/fw/isp (Python)       boot/IPC/commands  [M1N1-FW]
 *   m1n1  src/isp.c                             revision, heap top [M1N1-C]
 *   m1n1  src/dart.c, src/dapf.c                t8020 DART format  [M1N1-DART]
 *   Asahi drivers/media/platform/apple/isp @77cb8f24 (GPL-2.0, read only,
 *         nothing copied)                       production contract [ASAHI-DRV]
 *   Asahi arch/arm64/boot/dts/apple/t8103.dtsi, t8103-pmgr.dtsi,
 *         isp-imx248.dtsi                       addresses, presets [ASAHI-DT]
 * Every value whose meaning is not established by a source is named unk_* and
 * is reproduced exactly as traced; see docs/drivers/webcam/DESIGN.md.
 */
#ifndef APPLE_ISP_H
#define APPLE_ISP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------------------------------------------------------- MMIO -- */
/* Offsets are relative to the ISP base, ADT /arm-io/isp reg[0]
 * (ASAHI-DT: 0x22a000000).  Offsets >= 0x2000000 lie outside the DT
 * "coproc" window; the Windows glue resolves each offset through the ACPI
 * memory resources (aisp_mmio_resolve). */
#define AISP_ISP_BASE_T8103          0x22a000000ULL
#define AISP_PMGR_BASE_T8103         0x23b700000ULL /* ASAHI-DT pmgr */
#define AISP_REG_FABRIC_0            0x0u
#define AISP_REG_PMGR_0              0x738u /* M1N1-HW ISP_PMGR_0..3 */
#define AISP_REG_PMGR_1              0x798u
#define AISP_REG_PMGR_2              0x7f8u
#define AISP_REG_PMGR_3              0x858u
#define AISP_REG_COPROC_818          0x818u /* ASAHI-DRV isp_reset_coproc: poll to 0 */
#define AISP_REG_COPROC_81C          0x81cu
#define AISP_REG_ASC_EDPRCR          0x1010310u
#define AISP_REG_ASC_RVBAR           0x1050000u
#define AISP_REG_ASC_CONTROL         0x1400044u
#define AISP_REG_ASC_STATUS          0x1400048u
#define AISP_REG_ASC_POWER_CYCLE(n)  (0x1400a00u + 4u * (n)) /* n = 0..5 */
#define AISP_REG_REVISION            0x1800000u /* m1n1 isp.c ISP_ASC_VERSION */
#define AISP_REG_POWER_UNK_0         0x20e0080u
#define AISP_REG_POWER_UNK_1         0x20f0020u
#define AISP_REG_POWER_UNK_2         0x20f8020u
#define AISP_REG_IRQ_INTERRUPT       0x2104000u
#define AISP_REG_IRQ_ENABLE          0x2104004u
#define AISP_REG_GPIO(n)             (0x2104170u + 4u * (n)) /* n = 0..7 */
#define AISP_REG_SENSOR_CLOCK_EN(n)  (0x2104190u + 4u * (n)) /* n = 0..2 */
#define AISP_REG_IRQ_DOORBELL        0x21043f0u
#define AISP_REG_IRQ_ACK             0x21043fcu
#define AISP_REG_DPE_UNK_0           0x2504000u
#define AISP_REG_DPE_UNK_1           0x2508000u

/* ISP-local power states, relative to the PMGR base (ASAHI-DT ps_isp_set0
 * @0x4000 .. ps_isp_set12 @0x4060, stride 8; M1N1-HW ISPPSRegs). */
#define AISP_PS_COUNT                13u
#define AISP_PS_OFFSET(n)            (0x4000u + 8u * (n))
#define AISP_PS_ON                   0xfu
#define AISP_PMGR_POLL_US            10000u /* m1n1 pmgr.c PMGR_POLL_TIMEOUT */
/* PMGR parent domains owned by firmware (Mu _PS0/_PS3), ASAHI-DT. */
#define AISP_PMGR_PS_RMX             0x350u
#define AISP_PMGR_PS_ISP_SYS         0x400u

/* PMGR power-state word: TARGET[3:0], ACTUAL[7:4] (m1n1 src/pmgr.c). */
bool aisp_pmgr_ps_active(uint32_t ps_word);

#define AISP_REVISION_T8103          0xb0090u /* M1N1-C ISP_VER_T8103 */
#define AISP_REVISION_MASK           0xffffffffu

#define AISP_ASC_CONTROL_RUN         0x10u
#define AISP_RESET_BUSY_POLLS        128u   /* ASAHI-DRV: 0x818/0x81c */
#define AISP_IRQ_ENABLE_ALL          0xfu
#define AISP_ASC_STATUS_WFI_MASK     0x3u

/* Boot handshake words (M1N1-FW initialize_firmware, ASAHI-DRV isp-fw.c). */
#define AISP_FW_ACK_MAGIC            0x8042006u
#define AISP_STAGE2_KICK             0xf7fbdff9u
#define AISP_SUSPEND_KICK            0xf7fbdff9u /* GPIO0 before CISP_CMD_SUSPEND */
#define AISP_IRQ_OFF_MARK            0xfeedbabeu /* GPIO1 after IRQs are disabled */
#define AISP_IPC_CHANNEL_COUNT       7u

/* ------------------------------------------------------------ messages -- */
#define AISP_MSG_SIZE                64u
#define AISP_MSG_ACK                 0x1ull /* low bit of arg0 */
#define AISP_MSG_TERMINAL_ACK        0x3ull /* ASAHI-DRV ISP_IPC_FLAG_TERMINAL_ACK */

struct aisp_msg {
    uint64_t arg[8];
};

void aisp_msg_pack(const struct aisp_msg *msg, uint8_t out[AISP_MSG_SIZE]);
void aisp_msg_unpack(const uint8_t in[AISP_MSG_SIZE], struct aisp_msg *msg);

/* ------------------------------------------------------- channel table -- */
#define AISP_CHAN_DESC_SIZE          0x100u
#define AISP_CHAN_NAME_MAX           0x40u

enum aisp_chan_id {
    AISP_CHAN_TERMINAL = 0,
    AISP_CHAN_IO,
    AISP_CHAN_DEBUG,
    AISP_CHAN_BUF_H2T,
    AISP_CHAN_BUF_T2H,
    AISP_CHAN_SHAREDMALLOC,
    AISP_CHAN_IO_T2H,
    AISP_CHAN_MAX
};

/* Ring type (ASAHI-DRV ISP_IPC_CHAN_TYPE_*). */
#define AISP_CHAN_TYPE_H2T           0u /* COMMAND: host requests; primed with arg0 = 1 */
#define AISP_CHAN_TYPE_T2H           1u /* REPLY: firmware requests, host replies */
#define AISP_CHAN_TYPE_TERMINAL      2u /* REPORT */

struct aisp_ring {
    uint32_t type, src, num, iova;
    uint32_t cursor;
    bool present;
};

struct aisp_chan_table {
    struct aisp_ring ring[AISP_CHAN_MAX];
};

enum aisp_status {
    AISP_OK = 0,
    AISP_E_ARG = -1,
    AISP_E_FORMAT = -2,
    AISP_E_TIMEOUT = -3,
    AISP_E_REVISION = -4,
    AISP_E_NOMEM = -5,
    AISP_E_STATE = -6,
    AISP_E_RANGE = -7,
    AISP_E_PRIVACY = -8,
};

/* Parses `count` 0x100-byte descriptors. Requires exactly the seven known
 * channels, each once, num > 0, and a ring that fits below 4 GiB. */
int aisp_chan_table_parse(const uint8_t *buf, size_t len, uint32_t count,
                          struct aisp_chan_table *out);
uint32_t aisp_ring_doorbell(const struct aisp_ring *ring); /* 1 << src */
uint32_t aisp_ring_slot_iova(const struct aisp_ring *ring, uint32_t index);
void aisp_ring_advance(struct aisp_ring *ring);
/* H2T: the slot the host wrote now holds the firmware's acknowledgement. */
bool aisp_h2t_acked(uint64_t request_arg0, const struct aisp_msg *slot);
/* T2H/REPORT: the slot holds a new firmware request (low nibble is neither
 * ACK nor TERMINAL_ACK, ASAHI-DRV chan_rx_done). */
bool aisp_t2h_pending(const struct aisp_msg *slot);
/* TERMINAL (log) messages are acknowledged with {1, 0, 0}. */
void aisp_tm_reply(struct aisp_msg *rsp);

/* ------------------------------------------------------------ boot args -- */
#define AISP_BOOTARGS_SIZE           0x180u
#define AISP_IPC_SIZE                0x1c000u
#define AISP_GUARD                   0x4000u
#define AISP_PAGE                    0x4000u

/* ASAHI-DRV struct isp_firmware_bootargs (0x180).  shared_base is the
 * firmware heap top, shared_size runs to 256 MiB; the m1n1 12.3 trace
 * (0x1800000 / 0xe800000) is the same rule. */
struct aisp_bootargs {
    uint64_t ipc_iova, shared_base, shared_size, extra_iova, extra_size;
    uint32_t platform_id, ipc_size, unk5, unk7, unk_iova1, unk9;
};
#define AISP_SHARED_LIMIT            0x10000000ull
#define AISP_PLATFORM_ID_J313        1u /* Asahi t8103-j313.dts apple,platform-id */

void aisp_bootargs_pack(const struct aisp_bootargs *ba, uint8_t out[AISP_BOOTARGS_SIZE]);

/* ------------------------------------------------------------ IOVA plan -- */
/* ADT /arm-io/isp "segment-ranges": iBoot-loaded firmware text and data. */
struct aisp_segment {
    uint64_t phys, iova, remap;
    uint32_t size;
};

/* Values the firmware publishes in GPIO0..4 after stage 1. */
struct aisp_stage1_report {
    uint32_t chan_count, args_offset, unk_2, extra_size, unk_4;
};

struct aisp_iova_plan {
    uint64_t text_iova, text_size, data_iova, data_size;
    uint64_t heap_iova, heap_size, heap_top;
    uint64_t ipc_iova, ipc_size;
    uint64_t extra_iova, extra_size;
    uint64_t bootargs_iova, cmd_iova;
    uint64_t dyn_base, dyn_limit; /* SHAREDMALLOC and frame buffers */
};

/* System firmware (iBoot) version selects the firmware heap top
 * (M1N1-C isp_init: T8103 12.3..12.4 -> 0x1800000, 13.5 -> 0x1000000). */
enum aisp_os_fw {
    AISP_OS_FW_UNKNOWN = 0,
    AISP_OS_FW_12_3,
    AISP_OS_FW_12_4,
    AISP_OS_FW_13_5,
};
int aisp_heap_top_for(uint32_t revision, enum aisp_os_fw fw, uint64_t *heap_top);

/* Boot values Mu patches into ACPI (FTXP FTXI FTXS FDTP FDTI FDTS OSFW, in
 * this order).  Rejects any surviving "IPAT" sentinel, unaligned or
 * overlapping segments, segments inside guest RAM, and unknown versions. */
#define AISP_BOOT_VALUE_COUNT 7u
int aisp_boot_values_parse(const uint64_t v[AISP_BOOT_VALUE_COUNT], struct aisp_segment seg[2],
                           enum aisp_os_fw *fw);

#define AISP_DART_VM_SIZE            0xa0000000ull /* ASAHI-DT apple,dart-vm-size */

int aisp_plan_static(const struct aisp_segment seg[2], uint64_t heap_top,
                     struct aisp_iova_plan *plan);
int aisp_plan_after_stage1(const struct aisp_stage1_report *rep,
                           struct aisp_iova_plan *plan);
void aisp_bootargs_from_plan(const struct aisp_iova_plan *plan, uint32_t platform_id,
                             struct aisp_bootargs *ba);

/* ---------------------------------------------------- IOVA allocator --- */
#define AISP_IOVA_SLOTS              96u
struct aisp_iova_alloc {
    uint64_t base, limit;
    uint32_t count;
    struct { uint64_t iova, size; uint32_t tag; } slot[AISP_IOVA_SLOTS]; /* sorted */
};
void aisp_iova_init(struct aisp_iova_alloc *a, uint64_t base, uint64_t limit);
int aisp_iova_alloc(struct aisp_iova_alloc *a, uint64_t size, uint32_t tag, uint64_t *iova);
int aisp_iova_free(struct aisp_iova_alloc *a, uint64_t iova, uint64_t *size, uint32_t *tag);

/* ---------------------------------------------------- SHAREDMALLOC ----- */
struct aisp_sm_request {
    bool is_free;
    uint64_t size;   /* malloc */
    uint64_t iova;   /* free */
    char name[9];    /* malloc: arg2 as big-endian ASCII, '?' for non-printable */
};
int aisp_sm_decode(const struct aisp_msg *req, struct aisp_sm_request *out);
void aisp_sm_malloc_reply(uint64_t iova, uint32_t index, struct aisp_msg *rsp);
void aisp_sm_free_reply(uint64_t iova, struct aisp_msg *rsp);

/* ------------------------------------------------- buffer exchange ----- */
/* ASAHI-DRV isp-v4l2.c: a buffer list {u64 type, u64 count, entries[]} is
 * written at cmd_iova and announced on BUF_H2T; the firmware returns
 * buffers with the same list format on BUF_T2H. */
#define AISP_BUFX_HEADER_SIZE        0x10u
#define AISP_BUFX_ENTRY_SIZE         0x40u
#define AISP_BUFX_MAX_ENTRIES        32u    /* 16 meta + 16 frames */
#define AISP_BUFX_MIN_MSG            0x280u /* ISP_IPC_BUFEXC_STAT_SIZE */
#define AISP_BUFX_FLAG_COMMAND       0x30000000ull
#define AISP_BUFX_FLAG_RENDER        0x10000000ull /* T2H: frames rendered */
#define AISP_BUFX_FLAG_ACK           0x80000000ull /* host reply to T2H */
#define AISP_BUF_PLANE_FLAG          0x40000000u
#define AISP_BUF_MAX_PLANES          4u
#define AISP_MAX_BUFFERS             16u    /* ISP_MAX_BUFFERS, pool count */

enum aisp_pool {
    AISP_POOL_META = 0x0,         /* CISP_POOL_TYPE_META */
    AISP_POOL_RENDERED = 0x1,     /* NV12 output */
    AISP_POOL_META_CAPTURE = 0x8, /* configured, not posted */
};
#define AISP_META_BUF_SIZE           0x4640u /* ISP_META_SIZE_T8103 */
#define AISP_STRIDE_ALIGN            64u

struct aisp_buf_entry {
    uint64_t iova[AISP_BUF_MAX_PLANES];
    uint32_t planes, pool, tag;
};
int aisp_bufx_pack(const struct aisp_buf_entry *e, uint32_t n, uint8_t *out, size_t cap,
                   size_t *written);
void aisp_bufx_request(uint64_t cmd_iova, size_t written, struct aisp_msg *msg);
/* Decodes a returned list.  *rendered tells whether the frames carry image
 * data (arg2 == RENDER) or are returned unfilled. */
int aisp_bufx_decode(const struct aisp_msg *req, const uint8_t *list, size_t len,
                     struct aisp_buf_entry *out, uint32_t cap, uint32_t *count, bool *rendered);
void aisp_bufx_reply(const struct aisp_msg *req, struct aisp_msg *rsp);

/* ------------------------------------------------------------ commands -- */
/* Command = { u64 opcode << 32, fields } at cmd_iova; IO message
 * {cmd_iova, insize, outsize}.  insize is the structure size, outsize 0 for
 * "send in" and the structure size for "in/out" and "out" commands
 * (ASAHI-DRV isp-cmd.c CISP_SEND_IN / _INOUT / _OUT). */
#define AISP_CMD_MAX                 0x118u /* CH_INFO_GET, largest used */
#define AISP_CMD_SCRATCH             0x1000u /* also holds a 32-entry buffer list */
#define AISP_CMD_TIMEOUT_US          3000000u /* CISP_TIMEOUT */
#define AISP_BUF_TIMEOUT_US          1500000u /* ISP_BUFFER_TIMEOUT */

enum aisp_opcode {
    CISP_CMD_START = 0x0000,
    CISP_CMD_STOP = 0x0001,
    CISP_CMD_CONFIG_GET = 0x0003,
    CISP_CMD_PRINT_ENABLE = 0x0004,
    CISP_CMD_POWER_DOWN = 0x0010,
    CISP_CMD_SET_ISP_PMU_BASE = 0x0011,
    CISP_CMD_PMP_CTRL_SET = 0x001c,
    CISP_CMD_TRACE_ENABLE = 0x001d,
    CISP_CMD_SUSPEND = 0x0021,
    CISP_CMD_FLICKER_SENSOR_SET = 0x0024,
    CISP_CMD_CH_START = 0x0100,
    CISP_CMD_CH_STOP = 0x0101,
    CISP_CMD_CH_BUFFER_RETURN = 0x0104,
    CISP_CMD_CH_CAMERA_CONFIG_GET = 0x0106,
    CISP_CMD_CH_CAMERA_CONFIG_SELECT = 0x0107,
    CISP_CMD_CH_INFO_GET = 0x010d,
    CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET = 0x010e,
    CISP_CMD_CH_BUFFER_RECYCLE_START = 0x010f,
    CISP_CMD_CH_SET_FILE_LOAD = 0x0111,
    CISP_CMD_CH_SIF_PIXEL_FORMAT_SET = 0x0115,
    CISP_CMD_CH_BUFFER_POOL_CONFIG_SET = 0x0117,
    CISP_CMD_CH_SBS_ENABLE = 0x013b,
    CISP_CMD_CH_AE_FRAME_RATE_MAX_SET = 0x0208,
    CISP_CMD_CH_AE_FRAME_RATE_MIN_SET = 0x020a,
    CISP_CMD_CH_AE_STABILITY_SET = 0x021a,
    CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET = 0x0229,
    CISP_CMD_CH_CROP_SET = 0x0801,
    CISP_CMD_CH_CNR_START = 0x0a2f,
    CISP_CMD_CH_MBNR_ENABLE = 0x0a3a,
    CISP_CMD_CH_OUTPUT_CONFIG_SET = 0x0b01,
    CISP_CMD_CH_PREVIEW_STREAM_SET = 0x0b0d,
    CISP_CMD_SET_DSID_CLR_REG_BASE2 = 0x3204,
    CISP_CMD_APPLE_CH_AE_METERING_MODE_SET = 0x8206,
    CISP_CMD_APPLE_CH_AE_FD_SCENE_METERING_CONFIG_SET = 0x820e,
    CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START = 0xc100,
    CISP_CMD_APPLE_CH_MOTION_HISTORY_START = 0xc102,
    CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE = 0xc113,
};

struct aisp_cmd {
    uint32_t opcode;
    uint32_t insize, outsize; /* IO message arg1/arg2 */
    uint32_t len;             /* bytes written at cmd_iova (== insize) */
    uint8_t buf[AISP_CMD_MAX];
};

const char *aisp_opcode_name(uint32_t opcode);
void aisp_cmd_request(const struct aisp_cmd *cmd, uint64_t cmd_iova, struct aisp_msg *msg);

/* SoC addresses handed to firmware (ASAHI-DRV apple_isp_hw_t8103; equal to
 * the m1n1 traces).  Mu publishes nothing here: they are per-SoC constants. */
struct aisp_soc_addrs {
    uint64_t pmu_base;              /* 0x23b704000 */
    uint64_t dsid_base[4];          /* 0x200014000 + n * 0x40000, range 0x1000 */
    uint64_t clock_scratch, clock_base;         /* 0x23b738010, 0x23bc3c000 */
    uint8_t clock_bit, clock_size;              /* 1, 4 */
    uint64_t bandwidth_scratch, bandwidth_base; /* 0x23b73800c, 0x23bc3c000 */
    uint8_t bandwidth_bit, bandwidth_size;      /* 0, 4 */
};
void aisp_soc_addrs_t8103(struct aisp_soc_addrs *a);

/* Stream geometry (ASAHI-DT isp-imx248.dtsi presets). */
struct aisp_preset {
    uint32_t config_index;
    uint32_t in_w, in_h, out_w, out_h;
    uint32_t crop_x, crop_y, crop_w, crop_h;
};
#define AISP_PRESET_COUNT 6u
const struct aisp_preset *aisp_preset_imx248(uint32_t index);

/* Frame rate field: fps in 8.8 fixed point (ASAHI-DRV ISP_FRAME_RATE_NUM 256,
 * DEN 7680 = 30 fps max, DEN2 3840 = 15 fps min). */
uint32_t aisp_fps_q8(uint32_t fps_num, uint32_t fps_den);
#define AISP_FPS_MAX_Q8              7680u
#define AISP_FPS_MIN_Q8              3840u

/* NV12 with 64-byte aligned strides (ASAHI-DRV isp-v4l2.c). */
uint32_t aisp_nv12_stride(uint32_t w);
uint32_t aisp_nv12_luma_size(uint32_t w, uint32_t h);
uint32_t aisp_nv12_chroma_size(uint32_t w, uint32_t h);

/* Calibration "setfile" (ASAHI-DRV isp-cam.c): IMX248 first module
 * revision.  The file is the user's own, extracted from their macOS; it is
 * optional (streaming works uncalibrated). */
#define AISP_SETFILE_IMX248_NAME     "isp_1820_01XX.dat"
#define AISP_SETFILE_IMX248_MAGIC    0x18200103u /* big-endian first word */
#define AISP_SETFILE_IMX248_SIZE     0x442cu
#define AISP_DATA_SURFACE_SIZE       0x28000u    /* ISP_FIRMWARE_DATA_SIZE */
int aisp_setfile_check(const uint8_t *data, size_t len, uint32_t *load_size);

struct aisp_stream_cfg {
    uint32_t chan;
    uint32_t temporal_filter; /* ASAHI-DT isp-imx248: apple,temporal-filter = <0> */
    const struct aisp_preset *preset;
    uint32_t fps_max_q8, fps_min_q8;
    enum aisp_os_fw fw;       /* selects the 64-bit setfile command (>= 13.5) */
    uint64_t setfile_iova;    /* 0: no calibration */
    uint32_t setfile_size;
};

#define AISP_PLAN_MAX 32u
/* Command processor start (session), ASAHI-DRV isp_start_command_processor. */
int aisp_plan_session_start(const struct aisp_soc_addrs *soc, struct aisp_cmd *out, uint32_t cap,
                            uint32_t *count);
/* Channel configuration, ASAHI-DRV isp_ch_configure_capture, in its order. */
int aisp_plan_capture(const struct aisp_stream_cfg *cfg, struct aisp_cmd *out, uint32_t cap,
                      uint32_t *count);
int aisp_cmd_ch_start(uint32_t chan, struct aisp_cmd *out);
/* CH_STOP + CH_BUFFER_RETURN (apple_isp_stop_capture). */
int aisp_plan_capture_stop(uint32_t chan, struct aisp_cmd *out, uint32_t cap, uint32_t *count);
/* Firmware suspend (shutdown path): GPIO0 = SUSPEND_KICK, this command,
 * then GPIO0 must read FW_ACK_MAGIC. */
int aisp_cmd_suspend(struct aisp_cmd *out);

/* Detection (stage 1 checkpoint): CONFIG_GET then CH_INFO_GET. */
int aisp_cmd_config_get(struct aisp_cmd *out);
int aisp_cmd_ch_info_get(uint32_t chan, struct aisp_cmd *out);
struct aisp_config_info {
    uint32_t timestamp_freq, num_channels;
};
struct aisp_ch_info {
    uint32_t version;     /* sensor, 0x248 = IMX248 */
    uint32_t num_presets;
    uint32_t timestamp_freq;
    char module_sn[21];
};
int aisp_config_decode(const uint8_t *buf, size_t len, struct aisp_config_info *out);
int aisp_ch_info_decode(const uint8_t *buf, size_t len, struct aisp_ch_info *out);

/* --------------------------------------------------------- DART t8020 -- */
#define AISP_DART_PTE_VALID          0x1ull
#define AISP_DART_PTE_DISABLE_SP     0x2ull
#define AISP_DART_PTE_SP_END_ALL     (0xfffull << 40)
#define AISP_DART_PTE_OFFSET_MASK    0x000000ffffffc000ull /* bits 39:14 */
#define AISP_DART_TTBR_VALID         0x80000000u
#define AISP_DART_TCR_TRANSLATE      0x80u
#define AISP_DART_TCR_OFF            0x100u
#define AISP_DART_TTBR_OFF           0x200u
#define AISP_DART_STREAM_SELECT      0x34u
#define AISP_DART_STREAM_COMMAND     0x20u
#define AISP_DART_STREAM_CMD_INVAL   0x100000u
#define AISP_DART_STREAM_CMD_BUSY    0x4u
#define AISP_DART_ERROR              0x40u
#define AISP_DART_CONFIG             0x60u
#define AISP_DART_CONFIG_LOCK        0x8000u /* locked: TTBR/TCR not writable */
#define AISP_DART_ENABLED_STREAMS    0xfcu
#define AISP_DART_INSTANCES          3u

uint64_t aisp_dart_l1_entry(uint64_t l2_table_pa);
uint64_t aisp_dart_pte(uint64_t page_pa);
uint32_t aisp_dart_ttbr(uint64_t l1_table_pa);
uint32_t aisp_dart_l1_index(uint64_t iova);
uint32_t aisp_dart_l2_index(uint64_t iova);
bool aisp_dart_iova_ok(uint64_t iova, uint64_t size);

/* ---------------------------------------------------- DMA admission ---- */
/* Windows guest physical view (config/j313-guest-layout.json, mirrored by
 * drivers/storage/appleans/common/ans_direct.h): RAM is identity mapped
 * except the low window, whose IPAs are backed at LOW_PA.  The backing range
 * itself is never handed out under its own address.  A DART entry may only
 * point at a translated guest page or at an iBoot firmware segment. */
#define AISP_GUEST_LOW_IPA           0x100000ull
#define AISP_GUEST_LOW_PA            0x8a0100000ull
#define AISP_GUEST_LOW_SIZE          0x3ff00000ull
#define AISP_GUEST_RAM_BASE          0x818000000ull
#define AISP_GUEST_RAM_END           0xa00000000ull
/* Translate a Windows physical address (IPA) range to the bus address the
 * DART must use.  Returns false for anything outside guest RAM. */
bool aisp_dma_translate(uint64_t ipa, uint64_t size, uint64_t *pa);
/* Firmware segments are not Windows memory; they are admitted by identity. */
bool aisp_dma_segment_page(uint64_t pa, uint64_t size, const struct aisp_segment seg[2]);

/* ------------------------------------------------------ MMIO windows ---- */
struct aisp_mmio_window {
    uint64_t base, size; /* physical */
};
/* Returns the window index holding [isp_base+offset, +4) or -1. */
int aisp_mmio_resolve(const struct aisp_mmio_window *w, uint32_t n, uint64_t isp_base,
                      uint64_t offset, uint64_t *window_offset);

/* ------------------------------------------------------- boot machine --- */
struct aisp_ops {
    uint32_t (*read32)(void *ctx, uint64_t isp_offset);
    void (*write32)(void *ctx, uint64_t isp_offset, uint32_t value);
    uint32_t (*pmgr_read32)(void *ctx, uint32_t pmgr_offset);
    void (*pmgr_write32)(void *ctx, uint32_t pmgr_offset, uint32_t value);
    /* DMA memory through the IOVA view the driver itself mapped. */
    int (*iowrite)(void *ctx, uint64_t iova, const void *data, size_t len);
    int (*ioread)(void *ctx, uint64_t iova, void *data, size_t len);
    /* Map [iova, iova+size) to newly allocated, zeroed guest RAM. */
    int (*map_new)(void *ctx, uint64_t iova, uint64_t size);
    void (*barrier)(void *ctx);
    void (*stall_us)(void *ctx, uint32_t us);
    void *ctx;
};

struct aisp_mask_write {
    uint32_t offset, clear, set; /* new = (old & ~clear) | set */
};
/* M1N1-HW write_fabric_tunables, in order.  NOT applied by default: the
 * Asahi driver (and m1n1's Linux path, tunables_static.c) never writes them;
 * kept as a measured fallback for stage 1. */
uint32_t aisp_fabric_tunables(const struct aisp_mask_write **out);
void aisp_apply_m1n1_tunables(const struct aisp_ops *ops);

enum aisp_boot_phase {
    AISP_PHASE_OFF = 0,
    AISP_PHASE_POWERED,
    AISP_PHASE_ASC_READY,
    AISP_PHASE_STAGE1,
    AISP_PHASE_STAGE2,
    AISP_PHASE_STAGE3,
    AISP_PHASE_READY,
    AISP_PHASE_FAILED,
};

struct aisp_boot {
    enum aisp_boot_phase phase;
    int error;
    uint32_t revision;
    struct aisp_stage1_report stage1;
    struct aisp_iova_plan plan;
    struct aisp_chan_table chans;
    uint64_t table_iova;
};

#define AISP_POLL_STEPS              1000u /* ISP_FIRMWARE_MAX_TRIES */
#define AISP_POLL_STEP_US            1000u /* ISP_FIRMWARE_MDELAY */

/* Power the ISP-local domains low->high (target + actual poll). */
int aisp_power_on(const struct aisp_ops *ops);
/* High->low with the intermediate states m1n1 uses, then the DPE writes. */
void aisp_power_off(const struct aisp_ops *ops);
/* Runs the full handshake.  The caller has powered the parent domains (Mu
 * _PS0), called aisp_power_on, programmed the DART and mapped the firmware
 * segments + heap.  On failure the ASC is halted and phase = FAILED. */
int aisp_boot_firmware(const struct aisp_ops *ops, const struct aisp_segment seg[2],
                       uint64_t heap_top, uint32_t platform_id, struct aisp_boot *st);
/* After CISP_CMD_SUSPEND was acknowledged: wait for GPIO0 magic. */
int aisp_wait_suspended(const struct aisp_ops *ops);
void aisp_shutdown(const struct aisp_ops *ops, struct aisp_boot *st);

/* ------------------------------------------------------ stream machine --- */
/* Privacy contract (DESIGN.md "Privacy"): frames are delivered only while
 * the stream state is STREAMING, which is entered only after CH_START was
 * acknowledged; any frame message outside STREAMING is returned to the
 * firmware without its pixels being read. */
enum aisp_stream_state {
    AISP_STREAM_IDLE = 0,   /* firmware ready, sensor channel stopped */
    AISP_STREAM_CONFIGURED, /* start plan sent, buffers posted */
    AISP_STREAM_STREAMING,  /* CH_START acked */
    AISP_STREAM_STOPPING,
    AISP_STREAM_FAULT,
};
enum aisp_stream_event {
    AISP_EV_CONFIGURE,
    AISP_EV_CH_START_ACK,
    AISP_EV_STOP,
    AISP_EV_CH_STOP_ACK,
    AISP_EV_FAULT,
    AISP_EV_RESET,
};
int aisp_stream_next(enum aisp_stream_state s, enum aisp_stream_event ev,
                     enum aisp_stream_state *next);
bool aisp_stream_may_deliver(enum aisp_stream_state s);

#endif
