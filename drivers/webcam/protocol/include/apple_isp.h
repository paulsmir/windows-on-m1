/*
 * Apple ISP camera host protocol, portable C11 and portable across Apple SoCs.
 *
 * Portability rule (DESIGN.md "Portability"): nothing here names a SoC or a
 * machine.  SoC differences live in struct aisp_soc tables
 * (src/aisp_soc_tables.c), sensors in struct aisp_sensor tables
 * (src/aisp_sensor_tables.c), OS-firmware-version differences in the
 * versioned firmware-ABI module (src/aisp_fwabi.c), and machine values in
 * the generated ACPI contract (struct aisp_machine, decoded here).
 *
 * Pure encoders/decoders and state machines.  No OS calls: MMIO, DMA memory
 * and delays go through struct aisp_ops so the same code runs in the Windows
 * kernel driver and in the host test (tests/test_apple_isp_protocol.py).
 *
 * Sources (read 2026-11-12, behaviour reference only, no code copied):
 *   m1n1  proxyclient/m1n1/hw/isp.py            register offsets   [M1N1-HW]
 *   m1n1  proxyclient/m1n1/fw/isp (Python)       boot/IPC/commands  [M1N1-FW]
 *   m1n1  src/isp.c                             revision, heap top [M1N1-C]
 *   m1n1  src/dart.c, src/dapf.c                DART formats       [M1N1-DART]
 *   Asahi drivers/media/platform/apple/isp @77cb8f24 (GPL-2.0, read only,
 *         nothing copied)                       production contract [ASAHI-DRV]
 *   Asahi arch/arm64/boot/dts/apple (.dtsi)     addresses, presets [ASAHI-DT]
 *   (SoC/sensor/machine values and their sources live in the tables.)
 * Every value whose meaning is not established by a source is named unk_* and
 * is reproduced exactly as traced; see docs/drivers/webcam/DESIGN.md.
 */
#ifndef APPLE_ISP_H
#define APPLE_ISP_H

#include "aisp_types.h"

/* ------------------------------------------------ generic PMGR word -- */
/* PMGR power-state word: TARGET[3:0], ACTUAL[7:4] (m1n1 src/pmgr.c). */
#define AISP_PS_ON                   0xfu
#define AISP_PMGR_POLL_US            10000u /* m1n1 pmgr.c PMGR_POLL_TIMEOUT */
bool aisp_pmgr_ps_active(uint32_t ps_word);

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

void aisp_bootargs_pack(const struct aisp_bootargs *ba, uint8_t out[AISP_BOOTARGS_SIZE]);

/* ------------------------------------------- OS firmware versions ---- */
/* The system firmware (iBoot) pairs an ISP firmware build with the OS; the
 * version comes from the machine contract (Mu reads the ADT). */
enum aisp_os_fw {
    AISP_OS_FW_UNKNOWN = 0,
    AISP_OS_FW_12_3,
    AISP_OS_FW_12_4,
    AISP_OS_FW_13_5,
    AISP_OS_FW_14_7,
    AISP_OS_FW_COUNT
};

/* ------------------------------------------------------ SoC tables ----- */
struct aisp_mask_write {
    uint32_t offset, clear, set; /* new = (old & ~clear) | set */
};
struct aisp_reg_write {
    uint32_t offset, value;      /* coproc offset, or PS index for power words */
};

/* Byte offsets from the ISP coprocessor base (ACPI memory window 0). */
struct aisp_soc_regs {
    uint32_t fabric[4];       /* reset words */
    uint32_t busy[2];         /* reset: poll each until 0 */
    uint32_t edprcr, control, status;
    uint32_t irq_mask0;       /* six consecutive words written at reset */
    uint32_t revision;
    uint32_t mbox_irq_status, mbox_irq_enable;
    uint32_t gpio0;           /* GPIO n at gpio0 + 4n, n = 0..7 */
    uint32_t sensor_clock_en;
    uint32_t doorbell, ack;
    uint32_t power_unk[3];    /* m1n1 fallback tunables only */
};

/* Physical addresses the firmware itself uses (handed over in commands). */
struct aisp_soc_addrs {
    uint64_t pmu_base;
    uint32_t dsid_count;      /* 1 -> SET_DSID_CLR_REG_BASE, 4 -> ..._BASE2 */
    uint64_t dsid_base[4];
    uint32_t dsid_range[4];
    uint64_t clock_scratch, clock_base;
    uint8_t clock_bit, clock_size;
    uint64_t bandwidth_scratch, bandwidth_base;
    uint8_t bandwidth_bit, bandwidth_size;
};

/* DART generation of the SoC (formats in src/aisp_dart_tables.c). */
enum aisp_dart_gen {
    AISP_DART_GEN1 = 1,      /* 32 streams, 4 TTBRs, stream-select invalidate */
    AISP_DART_GEN1_WIDE,     /* GEN1 registers, wider PTE address field */
    AISP_DART_GEN2,          /* 256 streams, 1 TTBR, TLB command invalidate */
};

struct aisp_soc {
    const char *name;
    uint32_t soc_id;          /* matches the machine contract */
    uint32_t revision;        /* value of reg.revision on this SoC */
    struct aisp_soc_regs reg;
    uint32_t ps_count, ps_stride; /* ISP-local power states in the ACPI PS window */
    uint32_t dart_count;      /* DART instances sharing one table (ACPI windows 1..n) */
    enum aisp_dart_gen dart_gen;
    uint32_t dart_sid;        /* stream id of the ISP on its DARTs */
    uint64_t dart_vm_size;
    uint32_t meta_size;       /* metadata buffer bytes */
    bool scl1;                /* scaler-1 variants of crop/output/pool (Asahi hw->scl1) */
    bool lpdp;                /* LPDP receiver tuning before SBS (Asahi hw->lpdp) */
    struct aisp_soc_addrs fw;
    uint64_t heap_top[AISP_OS_FW_COUNT]; /* firmware heap top per OS firmware, 0 = unsupported */
    /* Power-off: PS writes in order (after all states above the list's
     * domains are set to 0, high to low), then register writes. */
    const struct aisp_reg_write *ps_off;
    uint32_t ps_off_count;
    const struct aisp_reg_write *off_writes;
    uint32_t off_write_count;
    const struct aisp_mask_write *m1n1_tunables;
    uint32_t m1n1_tunable_count;
    uint32_t m1n1_power_unk_values[3];
};
const struct aisp_soc *aisp_soc_lookup(uint32_t soc_id);
uint32_t aisp_soc_frame_pool(const struct aisp_soc *soc);
uint32_t aisp_reg_gpio(const struct aisp_soc *soc, uint32_t n);
uint32_t aisp_ps_offset(const struct aisp_soc *soc, uint32_t n);

/* ---------------------------------------------- firmware ABI module ---- */
/* Every layout that changes with the OS firmware version (src/aisp_fwabi.c). */
int aisp_fw_heap_top(const struct aisp_soc *soc, enum aisp_os_fw fw, uint64_t *heap_top);
bool aisp_fw_setfile_load64(enum aisp_os_fw fw);
/* ADT /chosen "firmware-version" (iBoot build string) -> OS firmware. */
int aisp_fw_from_iboot(const char *iboot, enum aisp_os_fw *fw);

/* --------------------------------------------------- sensor tables ----- */
struct aisp_preset {
    uint32_t config_index;
    uint32_t in_w, in_h, out_w, out_h;
    uint32_t crop_x, crop_y, crop_w, crop_h;
};
struct aisp_sensor {
    uint32_t version;         /* CH_INFO_GET sensor id */
    const char *name;
    const struct aisp_preset *presets;
    uint32_t preset_count;
    const char *setfile_name; /* user-supplied calibration file, may be NULL */
    uint32_t setfile_magic;   /* big-endian first word */
    uint32_t setfile_size;
};
const struct aisp_sensor *aisp_sensor_lookup(uint32_t version);
const struct aisp_preset *aisp_sensor_preset(const struct aisp_sensor *s, uint32_t index);

/* ------------------------------------------------- machine contract ---- */
/* One ACPI buffer "ICFG" per machine, generated from config/<machine>-isp.json
 * and patched by Mu at boot.  Little-endian u64 fields, layout version 1:
 *   0x00 magic "AISPCFG1"   0x08 version         0x10 soc id
 *   0x18 platform id        0x20 temporal filter
 *   0x28 low-window IPA     0x30 low-window PA   0x38 low-window size
 *   0x40 identity RAM base  0x48 identity RAM end
 *   0x50 fw text phys       0x58 text iova       0x60 text size
 *   0x68 fw data phys       0x70 data iova       0x78 data size
 *   0x80 OS firmware (enum aisp_os_fw)
 * Fields 0x50..0x80 carry "IPAT" sentinels until Mu patches them. */
#define AISP_MACHINE_MAGIC           0x3147464350534941ull /* "AISPCFG1" */
#define AISP_MACHINE_VERSION         1u
#define AISP_MACHINE_SIZE            0x88u
#define AISP_SENTINEL_TAG            0x49504154u /* "IPAT" in the high word */

/* Windows guest physical view: identity RAM except a low window whose IPAs
 * are backed elsewhere (hypervisor layout, per machine). */
struct aisp_dma_view {
    uint64_t low_ipa, low_pa, low_size, ram_base, ram_end;
};
/* ADT "segment-ranges": iBoot-loaded firmware text and data. */
struct aisp_segment {
    uint64_t phys, iova, remap;
    uint32_t size;
};
struct aisp_machine {
    uint32_t soc_id, platform_id, temporal_filter;
    struct aisp_dma_view dma;
    struct aisp_segment seg[2];
    enum aisp_os_fw fw;
};
/* Rejects a bad magic/version, any surviving sentinel, unaligned or
 * overlapping segments, segments inside guest RAM, unknown versions. */
int aisp_machine_decode(const uint8_t *buf, size_t len, struct aisp_machine *out);

/* Platform-firmware side (src/aisp_icfg.c): fill the seven boot fields of
 * the ICFG buffer inside an AML table, all or nothing. */
#define AISP_ADT_SEGMENT_SIZE        32u
#define AISP_ICFG_BOOT_FIELDS        7u
int aisp_adt_segments(const uint8_t *prop, size_t len, struct aisp_segment seg[2]);
int aisp_icfg_patch(uint8_t *aml, size_t len, const struct aisp_segment seg[2], enum aisp_os_fw fw);

/* ------------------------------------------- ISP DART address filter --- */
/* DAPF (docs/drivers/webcam/DAPF.md option A).  A second ACPI buffer "IDAP"
 * per machine, generated from config/<machine>-isp.json; Mu copies the ADT
 * DART node's "filter-data-instance-0" into it at boot (this boot's firmware
 * placement is entry 0).  Little-endian, layout version 1:
 *   0x00 magic "AISPDAP1"     0x08 u32 version      0x0c u32 format
 *   0x10 u32 entry size       0x14 u32 capacity     0x18 u64 count
 *   0x20 u64 DAPF base, coproc-relative (a "dapf" _CRS window)
 *   0x28 capacity x entry size bytes: the ADT entries, zero after count
 * count carries the IPAT sentinel (tag | AISP_IDAP_SENTINEL_ID) until Mu
 * fills it; Mu writes the entries first and count last, all or nothing. */
#define AISP_IDAP_MAGIC              0x3150414450534941ull /* "AISPDAP1" */
#define AISP_IDAP_VERSION            1u
#define AISP_IDAP_HEADER             0x28u
#define AISP_IDAP_CAPACITY           32u
#define AISP_IDAP_SENTINEL_ID        0x10u
#define AISP_DAPF_FORMAT_T8020       1u   /* m1n1 dapf.c struct dapf_t8020_config, 24 bytes */
#define AISP_DAPF_T8020_ENTRY        24u
#define AISP_DAPF_SLOT               0x40u
#define AISP_IDAP_SIZE(entry)        (AISP_IDAP_HEADER + AISP_IDAP_CAPACITY * (entry))
/* Mu side (src/aisp_icfg.c, no libc): fill IDAP inside an AML table from the
 * ADT property.  AISP_E_FORMAT: magic not exactly once, header mismatch, no
 * sentinel, property not a whole number of entries or above capacity. */
int aisp_idap_patch(uint8_t *aml, size_t len, const uint8_t *prop, size_t prop_len);

struct aisp_dapf_entry {
    uint64_t start, end;  /* inclusive physical range */
    uint32_t r4;
    uint8_t r0;           /* (r0_hi << 4) | r0_lo, written last */
};
struct aisp_dapf {
    uint32_t format, count;
    uint64_t base;        /* coproc-relative */
    struct aisp_dapf_entry entry[AISP_IDAP_CAPACITY];
};
/* Driver side: rejects a bad magic/version/format/entry size, a surviving
 * sentinel, count 0 or above capacity, start > end, r0 nibbles > 0xf, a
 * misaligned base, and non-zero bytes after count (fail closed). */
int aisp_idap_decode(const uint8_t *buf, size_t len, struct aisp_dapf *out);

/* The exact register writes (m1n1 dapf_init_t8020, per entry i at
 * base + 0x40 * i): +0x04 = r4 (32), +0x08 = start (64), +0x10 = end (64),
 * +0x00 = r0 (32) last. */
struct aisp_dapf_write {
    uint64_t offset;      /* coproc-relative */
    uint64_t value;
    uint8_t width;        /* 32 or 64 */
};
#define AISP_DAPF_WRITES_PER_ENTRY   4u
int aisp_dapf_plan(const struct aisp_dapf *d, struct aisp_dapf_write *w, uint32_t cap, uint32_t *n);
/* Cross-check against the ICFG contract of the same boot (cross-review F4):
 * entry 0 must be exactly firmware segment 0 (text), and no entry may reach
 * into memory the guest owns (identity RAM or the low window's backing).
 * AISP_E_STATE: entry 0 differs; AISP_E_RANGE: an entry overlaps guest RAM. */
int aisp_dapf_check_machine(const struct aisp_dapf *d, const struct aisp_machine *m);
/* Read-back check of one slot after the plan ran: r0 (+0x00, low byte),
 * r4 and start must equal the entry; end must equal it apart from the low
 * AISP_DAPF_END_IGNORED bits, which the hardware does not store (EXP2687).
 * What is written is unchanged: the end exactly as the ADT gives it. */
#define AISP_DAPF_END_IGNORED 0x3u
bool aisp_dapf_slot_ok(const struct aisp_dapf_entry *e, uint32_t r0_word, uint32_t r4_word, uint64_t start,
                       uint64_t end);

/* ------------------------------------------------------------ IOVA plan -- */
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

int aisp_plan_static(const struct aisp_segment seg[2], uint64_t heap_top,
                     struct aisp_iova_plan *plan);
int aisp_plan_after_stage1(const struct aisp_stage1_report *rep, uint64_t dart_vm_size,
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
/* ------------------------------------- service ownership + teardown ----- */
/* One model for everything that touches the SHAREDMALLOC ring and the DMA
 * map (IOVA allocator, region table, DART) and for teardown.  The OS glue
 * keeps one struct aisp_svc under one spinlock and calls exactly these
 * functions; host-tested breadth-first over every reachable state x event
 * (apple_isp_test.c test_svc_model) with the invariants:
 *   - a firmware request posted while running is always served, or a pass
 *     that will serve it is pending (no lost wakeup);
 *   - at most one pass touches the ring/map at a time;
 *   - nothing is freed or unmapped while the service work item or the DPC
 *     can still run; a drain timeout leaks instead (WEDGED, fail closed);
 *   - the privacy gate (aisp_cmd_allowed) is unchanged.
 * Roles: CMD = a command/buffer wait loop pass (serves), WORK = the service
 * work item's pass (serves), HOST = a host mapping (AllocSurface, boot maps;
 * never serves, waits for the token).  A pass that cannot get the token
 * leaves "pending" set; whoever exits a pass re-queues the work item when
 * "pending" is set.  The ISR only acknowledges while not RUN (glue Halting);
 * the glue removes and flushes the DPC before aisp_svc_drain. */
enum aisp_svc_phase {
    AISP_SVC_OFF = 0,    /* no firmware, no DMA, windows may be unmapped */
    AISP_SVC_RUN,        /* firmware up; DPC/work item/passes allowed */
    AISP_SVC_QUIESCING,  /* stopping: no new service passes, draining */
    AISP_SVC_DRAINED,    /* drained: only the stopping thread's commands (SUSPEND) */
    AISP_SVC_WEDGED,     /* drain timed out: DMA and mappings leaked, no boot */
    AISP_SVC_GONE,       /* removed */
};
enum aisp_svc_role { AISP_SVC_NONE = 0, AISP_SVC_CMD = 1, AISP_SVC_WORK = 2, AISP_SVC_HOST = 3 };
#define AISP_SVC_QUEUE 1u /* action: queue the service work item */
#define AISP_SVC_RETRY_MAX 3u /* failed serving passes re-queued before the session faults */
/* The token covers every host-served firmware ring (SHAREDMALLOC and
 * TERMINAL) plus the DMA map; a CMD/WORK pass serves both rings.  BUF_T2H has
 * a single server (the DPC) and is not part of the token.  A pass that could
 * not serve a request (allocation, map or decode failure) exits with
 * aisp_svc_exit_failed: "pending" stays set and the work item is re-queued
 * up to AISP_SVC_RETRY_MAX times, then the session is marked faulted (no
 * silent stall: the glue records it and the stream fails visibly). */
struct aisp_svc {
    uint8_t phase, owner, pending, queued, wrun, leaked, retries, faulted;
};
void aisp_svc_init(struct aisp_svc *s);
int aisp_svc_boot(struct aisp_svc *s);                     /* OFF -> RUN */
uint32_t aisp_svc_dpc(struct aisp_svc *s);                 /* a firmware interrupt was serviced */
int aisp_svc_work_start(struct aisp_svc *s);               /* AISP_OK: serve; else only end */
void aisp_svc_work_end(struct aisp_svc *s);
int aisp_svc_enter(struct aisp_svc *s, uint32_t role);     /* AISP_E_STATE: token busy / not allowed */
uint32_t aisp_svc_exit(struct aisp_svc *s, uint32_t role); /* may return AISP_SVC_QUEUE */
uint32_t aisp_svc_exit_failed(struct aisp_svc *s, uint32_t role); /* a request stayed unserved */
bool aisp_svc_faulted(const struct aisp_svc *s);
int aisp_svc_stop(struct aisp_svc *s);                     /* RUN -> QUIESCING; OFF: nothing to do */
int aisp_svc_drain(struct aisp_svc *s);                    /* AISP_OK when nothing can run any more */
void aisp_svc_timeout(struct aisp_svc *s);                 /* QUIESCING and busy -> WEDGED (leak) */
int aisp_svc_release(struct aisp_svc *s);                  /* DRAINED -> OFF: free DMA, power off */
bool aisp_svc_may_unmap(const struct aisp_svc *s);
int aisp_svc_remove(struct aisp_svc *s);                   /* AISP_OK: free context; else leak it */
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
    AISP_POOL_RENDERED_SCL1 = 0x9, /* NV12 output on scl1 SoCs */
    AISP_POOL_META_CAPTURE = 0x8, /* configured, not posted */
};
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
    CISP_CMD_CH_CROP_SCL1_SET = 0x080c,
    CISP_CMD_CH_LPDP_HS_RECEIVER_TUNING_SET = 0x051b,
    CISP_CMD_CH_CNR_START = 0x0a2f,
    CISP_CMD_CH_MBNR_ENABLE = 0x0a3a,
    CISP_CMD_CH_OUTPUT_CONFIG_SET = 0x0b01,
    CISP_CMD_CH_OUTPUT_CONFIG_SCL1_SET = 0x0b09,
    CISP_CMD_CH_PREVIEW_STREAM_SET = 0x0b0d,
    CISP_CMD_SET_DSID_CLR_REG_BASE2 = 0x3204,
    CISP_CMD_SET_DSID_CLR_REG_BASE = 0x3205,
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

/* Frame rate field: fps in 8.8 fixed point (ASAHI-DRV ISP_FRAME_RATE_NUM 256,
 * DEN 7680 = 30 fps max, DEN2 3840 = 15 fps min). */
uint32_t aisp_fps_q8(uint32_t fps_num, uint32_t fps_den);
#define AISP_FPS_MAX_Q8              7680u
#define AISP_FPS_MIN_Q8              3840u

/* NV12 with 64-byte aligned strides (ASAHI-DRV isp-v4l2.c). */
uint32_t aisp_nv12_stride(uint32_t w);
uint32_t aisp_nv12_luma_size(uint32_t w, uint32_t h);
uint32_t aisp_nv12_chroma_size(uint32_t w, uint32_t h);

/* Calibration "setfile" (ASAHI-DRV isp-cam.c), identified by the sensor
 * table.  The file is the user's own, extracted from their macOS; it is
 * optional (streaming works uncalibrated). */
#define AISP_DATA_SURFACE_SIZE       0x28000u    /* ISP_FIRMWARE_DATA_SIZE */
int aisp_setfile_check(const struct aisp_sensor *sensor, const uint8_t *data, size_t len,
                       uint32_t *load_size);

struct aisp_stream_cfg {
    uint32_t chan;
    uint32_t temporal_filter; /* machine contract */
    const struct aisp_soc *soc; /* meta size, scl1/lpdp command variants */
    const struct aisp_preset *preset; /* sensor table */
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
    uint32_t version;     /* sensor id, selects the sensor table */
    uint32_t num_presets;
    uint32_t timestamp_freq;
    char module_sn[21];
};
int aisp_config_decode(const uint8_t *buf, size_t len, struct aisp_config_info *out);
int aisp_ch_info_decode(const uint8_t *buf, size_t len, struct aisp_ch_info *out);

/* ------------------------------------------------------- DART formats -- */
/* DART register/page-table layouts differ between SoC generations; the SoC
 * table names one (src/aisp_dart_tables.c, values from m1n1 src/dart.c).
 * Page tables: two levels, 16 KiB pages, L1 index iova[35:25], L2 index
 * iova[24:14], entry = ((pa >> 14) << offset_lsb) & offset_mask | flags. */
struct aisp_dart_format {
    enum aisp_dart_gen gen;
    uint64_t pte_flags, offset_mask;
    uint32_t offset_lsb;
    uint32_t tcr_off, tcr_enable;
    uint32_t ttbr_off, ttbr_valid, ttbr_addr_mask, ttbr_addr_lsb, ttbr_shift, ttbr_count;
    uint32_t lock_reg, lock_bit;
    uint32_t streams_reg;      /* GEN1: set bit; GEN2: write bit in reg + 4 * (sid >> 5) */
    uint32_t inval_select_reg, inval_cmd_reg, inval_cmd, inval_busy;
    /* Fault reporting (m1n1 dart.c / proxyclient hw/dart8020.py, dart8110.py):
     * ERROR latches FLAG (bit 31) with a cause code, write-1-to-clear. */
    uint32_t error_reg, error_addr_lo, error_addr_hi, error_flag;
};
const struct aisp_dart_format *aisp_dart_format(enum aisp_dart_gen gen);
#define AISP_DART_PTE_VALID          0x1ull
uint64_t aisp_dart_l1_entry(const struct aisp_dart_format *f, uint64_t l2_table_pa);
uint64_t aisp_dart_pte(const struct aisp_dart_format *f, uint64_t page_pa);
uint32_t aisp_dart_ttbr(const struct aisp_dart_format *f, uint64_t l1_table_pa);
uint32_t aisp_dart_tcr_reg(const struct aisp_dart_format *f, uint32_t sid);
uint32_t aisp_dart_ttbr_reg(const struct aisp_dart_format *f, uint32_t sid, uint32_t idx);
/* Invalidate command for one stream: write `value` to `reg` (after
 * selecting the stream where the format needs it), poll `busy` in `reg`. */
void aisp_dart_inval(const struct aisp_dart_format *f, uint32_t sid, uint32_t *select_value,
                     uint32_t *cmd_value);
/* DART fault line (U10): one ISR pass over `n` instances.  For each ERROR
 * with FLAG set: record it in *first if first->error is still 0 (the first
 * fault of the boot is kept), then write the read value back (W1C), which
 * drops the level interrupt.  A clean instance is never written.  Returns the
 * number of instances that had a fault; 0 on bad arguments. */
#define AISP_DART_MAX_INSTANCES 8u
struct aisp_dart_fault {
    uint32_t instance, error, addr_lo, addr_hi;
};
uint32_t aisp_dart_service_errors(const struct aisp_dart_format *f, uint32_t n,
                                  uint32_t (*rd)(void *ctx, uint32_t inst, uint32_t off),
                                  void (*wr)(void *ctx, uint32_t inst, uint32_t off, uint32_t v), void *ctx,
                                  struct aisp_dart_fault *first);
/* EXP2800: clear every DART status bit (write all ones, W1C) on every
 * instance - before the fault line is connected and at every shutdown (Asahi
 * apple_dart_hw_reset clears ERROR before the interrupt is unmasked; m1n1
 * dart8020.py writes all ones).  Returns how many instances held any bit. */
uint32_t aisp_dart_quiesce(const struct aisp_dart_format *f, uint32_t n,
                           uint32_t (*rd)(void *ctx, uint32_t inst, uint32_t off),
                           void (*wr)(void *ctx, uint32_t inst, uint32_t off, uint32_t v), void *ctx);

/* Interrupt storm guard (EXP2800): unproductive invocations (nothing to
 * acknowledge, nothing cleared) are counted per window; more than
 * AISP_STORM_LIMIT in one window trips the guard once, and the platform masks
 * the line (disconnect) and fails the device.  The limit (2000/s) sits below
 * the m1n1 IRQ_PACE ceiling (one re-enable per 200 us tick, 5000/s): a paced
 * storm still trips within one window; 171 411/s trips in ~1.2 ms. */
#define AISP_STORM_WINDOW_US 100000u
#define AISP_STORM_LIMIT     200u
struct aisp_storm {
    uint64_t window_us, trip_us;
    uint32_t count;
    bool tripped;
};
void aisp_storm_init(struct aisp_storm *g);
/* Returns true exactly once, on the invocation that trips the guard. */
bool aisp_storm_note(struct aisp_storm *g, uint64_t now_us, bool productive);
uint32_t aisp_dart_l1_index(uint64_t iova);
uint32_t aisp_dart_l2_index(uint64_t iova);
bool aisp_dart_iova_ok(uint64_t iova, uint64_t size, uint64_t vm_size);
/* Check-then-commit for one DART mapping: validate every page before any PTE
 * is written, so a refused mapping leaves the tables untouched.  l2[i] is
 * the CPU view of L2 table i, or NULL when not allocated yet (no valid PTE
 * there).  AISP_E_RANGE: a page needs an L2 table >= max_l1 (max 32);
 * AISP_E_STATE: a page already holds a valid PTE.  On success *need_l2 has
 * bit i set for every L2 table the mapping touches (allocate those first). */
int aisp_dart_map_precheck(const uint64_t *const *l2, uint32_t max_l1, uint64_t iova, uint64_t size,
                           uint64_t vm_size, uint32_t *need_l2);

/* ---------------------------------------------------- DMA admission ---- */
/* The DMA view comes from the machine contract (struct aisp_dma_view).  The
 * low-window backing range is never handed out under its own address.  A
 * DART entry may only point at a translated guest page or at an iBoot
 * firmware segment. */
/* Translate a Windows physical address (IPA) range to the bus address the
 * DART must use.  Returns false for anything outside guest RAM. */
bool aisp_dma_translate(const struct aisp_dma_view *v, uint64_t ipa, uint64_t size, uint64_t *pa);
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
    const struct aisp_soc *soc; /* register layout of the SoC behind ctx */
    /* Monotonic microseconds.  When set, every bounded poll ends at its
     * deadline in wall time, however long stall_us really sleeps (Windows:
     * a 1 ms delay lasts one 15.6 ms tick, CAM-E2d 16 s instead of 1 s);
     * NULL (host tests, firmware) counts the requested stall time instead. */
    uint64_t (*now_us)(void *ctx);
};

/* m1n1 experiment tunables from the SoC table.  NOT applied by default: the
 * Asahi driver (and m1n1's Linux path, tunables_static.c) never writes them;
 * kept as a measured fallback for stage 1. */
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
/* Teardown: true for every state in which the firmware may hold a configured
 * or running sensor channel (CONFIGURED, STREAMING, STOPPING, FAULT); the
 * caller then sends CH_STOP + BUFFER_RETURN and shuts the firmware down.
 * aisp_stream_teardown_done walks the accepted events back to IDLE. */
bool aisp_stream_needs_teardown(enum aisp_stream_state s);

/* Session sequencer (aisp_session.c): the order of power-up, stream start and
 * stop, with the platform's work as callbacks, so the "nothing stays powered,
 * nothing keeps streaming" rule is host-tested (privacy review P1/P2/P3/P6).
 *  - power_up: PARENT, POWER_ON, SVC_BOOT, FW_BOOT.  A failure in PARENT
 *    leaves nothing powered; in POWER_ON or SVC_BOOT -> power_off; in
 *    FW_BOOT (svc running) -> shutdown.
 *  - start: power_up, CONFIGURE, then HOLD (S2a: always refused afterwards)
 *    or CH_START, SUBMIT_FRAMES.  Any failure after the firmware booted ->
 *    stop_channel, scrub, shutdown.
 *  - stop: stop_channel, scrub, shutdown. */
enum aisp_session_step {
    AISP_SS_PARENT = 0,
    AISP_SS_POWER_ON,
    AISP_SS_SVC_BOOT,
    AISP_SS_FW_BOOT,
    AISP_SS_CONFIGURE,
    AISP_SS_HOLD,
    AISP_SS_CH_START,
    AISP_SS_SUBMIT_FRAMES,
};
struct aisp_session_ops {
    int (*step)(void *ctx, enum aisp_session_step s);
    void (*power_off)(void *ctx);    /* ISP-local domains off; nothing booted */
    void (*shutdown)(void *ctx);     /* quiesce, SUSPEND, ASC halt, DART clear, scrub DMA, power off */
    void (*stop_channel)(void *ctx); /* CH_STOP + BUFFER_RETURN, stream back to IDLE */
    void (*scrub)(void *ctx);        /* zero every host copy of frame data */
    bool (*faulted)(void *ctx);      /* round 3 H3: a fault was seen since this start began (may be NULL) */
    void *ctx;
};
int aisp_session_power_up(const struct aisp_session_ops *o);
int aisp_session_start(const struct aisp_session_ops *o, bool hold_only);
void aisp_session_stop(const struct aisp_session_ops *o);

/* Device policy (round-2 review R1/R8): the decisions of the Windows layer's
 * teardown, resume and DART-fault paths, host-tested by test_device_policy.
 * Platform fields: stream (StreamLock), client_acquired (StateLock),
 * device_fault, dart_faulted (atomics), in_d0 (StateLock). */
struct aisp_dev_state {
    enum aisp_stream_state stream;
    bool client_acquired;
    bool device_fault; /* sticky "fault seen" (round 3 H1): set by the ISR, cleared only by a new acquisition */
    bool dart_faulted; /* the ISR's latch, consumed by the DPC or a teardown */
    bool in_d0;
    uint32_t gen;      /* stream generation: incremented by every acquisition (G2) */
};
/* A new acquisition (pin STOP -> ACQUIRE, a user action): clears the fault,
 * starts a new generation. */
void aisp_policy_acquire(struct aisp_dev_state *d);
/* ISR, DART fault found: latch it and record it sticky. */
void aisp_policy_isr_fault(struct aisp_dev_state *d);
/* Fault work item queued for generation `gen`: true if it must tear down
 * (same generation and a channel is held); a stale item does nothing. */
bool aisp_policy_fault_work(const struct aisp_dev_state *d, uint32_t gen);
/* A start in progress must fail (round 3 H3). */
bool aisp_policy_start_faulted(const struct aisp_dev_state *d);
/* Start of every teardown (pin stop/close, D3, PnP stop, fault work, start
 * failure).  If the stream holds a channel and it is FAULT or a DART fault is
 * latched, the acquisition ends and the device fault is recorded.  The latch
 * is consumed.  Returns aisp_stream_needs_teardown(stream). */
bool aisp_policy_teardown(struct aisp_dev_state *d);
/* D0 resume: restart only in D0, with an acquisition that saw no fault, from IDLE. */
bool aisp_policy_resume_restart(const struct aisp_dev_state *d);
/* DPC with a DART fault latched: the fault is recorded sticky; a held channel
 * moves to FAULT and a fault teardown must be queued for *gen (true); without
 * a channel the latch is cleared. */
bool aisp_policy_dart_fault(struct aisp_dev_state *d, uint32_t *gen);
int aisp_stream_teardown_done(enum aisp_stream_state s, enum aisp_stream_state *next);

/* Privacy gate, enforced by the core for every OS port (DESIGN.md §5,
 * §2.5).  CH_START is the only command that makes the sensor stream (and,
 * per hypothesis U7, lights the indicator).  It is allowed only in
 * CONFIGURED and only while a capture client holds the pin (KS ACQUIRE or
 * above).  Every other command neither starts the sensor nor is restricted. */
bool aisp_cmd_allowed(enum aisp_stream_state s, bool client_acquired, uint32_t opcode);

/* What the host does with a frame buffer the firmware returns: its pixels are
 * read only in STREAMING and only when the firmware marked it rendered;
 * anything else goes back to the free list unread. */
enum aisp_frame_action {
    AISP_FRAME_RECYCLE_UNREAD = 0,
    AISP_FRAME_DELIVER,
};
enum aisp_frame_action aisp_frame_disposition(enum aisp_stream_state s, bool rendered);

/* Formats a capture pin offers.  fixed = true: exactly one, the sensor
 * preset with the largest output (first bring-up format); false: every
 * preset in table order.  Returns the number written to out (0 on error). */
uint32_t aisp_formats_select(const struct aisp_sensor *s, bool fixed, const struct aisp_preset **out,
                             uint32_t cap);

#endif
