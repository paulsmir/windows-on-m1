/*
 * Apple keyboard backlight: portable, deterministic core.
 *
 * Shared by the KMDF driver and the host unit tests.  It contains no
 * Windows or hardware access: register values, the level state machine and
 * the HID LampArray report codec only.  No machine or SoC constant lives
 * here: per-machine data arrives through the ACPI KCFG package
 * (kbdbl_config_from_words) and the PWM block is described by an IP table
 * (kbdbl_pwm_ip_find).  See docs/drivers/kbd-backlight/DESIGN.md.
 */
#ifndef KBDBL_CORE_H
#define KBDBL_CORE_H

#ifdef _KERNEL_MODE
/* Kernel build: no user-mode CRT headers (same approach as apple_spihid.h). */
#include <ntddk.h>
#ifndef AI_KERNEL_FIXED_WIDTH_TYPES
#define AI_KERNEL_FIXED_WIDTH_TYPES
typedef UCHAR uint8_t;
typedef USHORT uint16_t;
typedef ULONG uint32_t;
typedef ULONGLONG uint64_t;
#endif
#else
#include <stddef.h>
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* PWM IP blocks.  Register layout of the Apple "s5l8920x" FPWM (ADT
 * compatible fpwm,s5l8920x; Asahi apple,s5l-fpwm on every Apple silicon SoC listed in
 * DESIGN.md PORTABILITY),
 * from the macOS AppleS5L8920XFPWM::startPWM/stopPWM disassembly. */
#define KBDBL_PWM_IP_S5L8920X_FPWM 1u

#define KBDBL_FPWM_REG_CONTROL     0x00u
#define KBDBL_FPWM_REG_OFF_CYCLES  0x18u
#define KBDBL_FPWM_REG_ON_CYCLES   0x1Cu
#define KBDBL_FPWM_MMIO_SIZE       0x4000u

/* CONTROL value macOS writes after ON/OFF on every start: 0x4021. */
#define KBDBL_FPWM_CTRL_ENABLE         (1u << 0)
#define KBDBL_FPWM_CTRL_UPDATE         (1u << 5)
#define KBDBL_FPWM_CTRL_OUTPUT_ENABLE  (1u << 14)
#define KBDBL_FPWM_CTRL_RUN \
    (KBDBL_FPWM_CTRL_ENABLE | KBDBL_FPWM_CTRL_UPDATE | KBDBL_FPWM_CTRL_OUTPUT_ENABLE)
#define KBDBL_FPWM_CTRL_STOP           0u

struct kbdbl_pwm_ip {
    uint32_t kind;
    uint32_t mmio_size;     /* exact window the driver must be given */
    uint32_t channels;      /* channels driven by this layout */
    uint32_t reg_control, reg_on_cycles, reg_off_cycles;
    uint32_t ctrl_run, ctrl_stop;
};

/* NULL for an unknown IP kind. */
const struct kbdbl_pwm_ip *kbdbl_pwm_ip_find(uint32_t kind);

/* UPDATE (bit 5) is a self-clearing latch strobe: after writing 0x4021 the
 * block reads back 0x4001 (EXP2433 3cfc5261 recheck: live 0x4001 with the
 * written ON/OFF cycles).  1 when 'live' is what 'programmed' should read. */
int kbdbl_control_readback_ok(uint32_t programmed, uint32_t live);

/* PMGR power-state register fields (m1n1 src/pmgr.c, Asahi pmgr-pwrstate). */
#define KBDBL_PMGR_PS_TARGET_MASK  0x0000000Fu
#define KBDBL_PMGR_PS_ACTUAL_SHIFT 4u
#define KBDBL_PMGR_PS_ACTUAL_MASK  0x000000F0u
#define KBDBL_PMGR_PS_ACTIVE       0xFu
#define KBDBL_PMGR_PS_PWRGATE      0x0u
/* Bits outside the fields m1n1 pmgr.c documents, and RESET | DEV_DISABLE:
 * a raw value with any of them (or all-ones) is an untrusted read. */
#define KBDBL_PMGR_PS_UNDOCUMENTED_MASK 0x60FFF000u
#define KBDBL_PMGR_PS_FORBIDDEN_MASK    0x80000400u
#define KBDBL_PS_INVALID                0xFFu   /* PSTA: unreadable */

#define KBDBL_LEVEL_MAX 255u

enum kbdbl_status {
    KBDBL_OK = 0,
    KBDBL_EINVAL = -1,
    KBDBL_ERANGE = -2,
    KBDBL_ESHORT = -3,
    KBDBL_EUNSUPPORTED = -4
};

/* Per-machine contract carried by the ACPI KCFG package, generated from
 * config/<machine>-kbd-backlight.json and checked against that machine's ADT. */
struct kbdbl_config {
    uint32_t contract_version;  /* must be KBDBL_CONTRACT_VERSION */
    uint32_t pwm_ip;            /* KBDBL_PWM_IP_* */
    uint32_t channel;           /* channel within the PWM block */
    uint32_t mmio_size;         /* size of the _CRS memory window */
    uint32_t clock_hz;          /* PWM input clock (ADT/DT clkref) */
    uint32_t pwm_hz;            /* ADT kbd-backlight default-hz */
    uint32_t max_duty_permille; /* upper duty cap, 1..1000 */
    uint32_t default_level;     /* 0..255, used when nothing is persisted */
    uint32_t dim_percent;       /* level kept while the display is dimmed */
    uint32_t idle_timeout_s;    /* 0 = never switch off on keyboard idle */
    uint32_t power_owner;       /* KBDBL_POWER_OWNER_* */
    uint32_t ps_poll_ms;        /* PMGR ACTUAL poll limit, 1..1000 */
};

#define KBDBL_CONTRACT_VERSION 3u
#define KBDBL_POWER_OWNER_ACPI   0u   /* ACPI _PS0/_PS3 on the PS word */
#define KBDBL_POWER_OWNER_DRIVER 1u   /* PS word is a _CRS resource */
#define KBDBL_CLOCK_HZ_MIN     1000000u
#define KBDBL_CLOCK_HZ_MAX     200000000u
#define KBDBL_PWM_HZ_MIN       100u
#define KBDBL_PWM_HZ_MAX       1000000u
#define KBDBL_PERIOD_MIN       16u   /* keep >= 16 steps of resolution */

int kbdbl_config_validate(const struct kbdbl_config *config);

/* ACPI KCFG package: flat list of integers, in this order. */
enum kbdbl_kcfg_word {
    KBDBL_KCFG_VERSION = 0, KBDBL_KCFG_PWM_IP, KBDBL_KCFG_CHANNEL,
    KBDBL_KCFG_MMIO_SIZE, KBDBL_KCFG_CLOCK_HZ, KBDBL_KCFG_PWM_HZ,
    KBDBL_KCFG_MAX_DUTY_PERMILLE, KBDBL_KCFG_DEFAULT_LEVEL,
    KBDBL_KCFG_DIM_PERCENT, KBDBL_KCFG_IDLE_TIMEOUT_S,
    KBDBL_KCFG_WIDTH_UM, KBDBL_KCFG_HEIGHT_UM, KBDBL_KCFG_DEPTH_UM,
    KBDBL_KCFG_UPDATE_INTERVAL_US, KBDBL_KCFG_POWER_OWNER,
    KBDBL_KCFG_PS_POLL_MS, KBDBL_KCFG_WORDS
};

struct kbdbl_geometry;
int kbdbl_config_from_words(const uint32_t *words, size_t count,
                            struct kbdbl_config *config,
                            struct kbdbl_geometry *geometry);

struct kbdbl_cycles {
    uint32_t on;
    uint32_t off;
};

/* period = round(clock / pwm_hz); 0 on invalid configuration. */
uint32_t kbdbl_period_cycles(const struct kbdbl_config *config);

/* Level 0..255 -> ON/OFF cycles.  level 0 yields on = 0.  The duty is
 * capped at max_duty_permille; ON is rounded to nearest, ON+OFF == period. */
int kbdbl_level_to_cycles(const struct kbdbl_config *config, uint32_t level,
                          struct kbdbl_cycles *out);

/* PMGR helper: value to write for a requested state, preserving the other
 * bits of the current register value. */
uint32_t kbdbl_pmgr_ps_request(uint32_t current, uint32_t target_state);
uint32_t kbdbl_pmgr_ps_actual(uint32_t value);
int kbdbl_pmgr_ps_raw_valid(uint32_t raw);

/* Driver-owned power: the value to write for TARGET 'target' (0x0, 0x4 or
 * 0xF) merged into a trusted read 'raw'.  KBDBL_EINVAL for an untrusted
 * read or another target: then nothing may be written. */
int kbdbl_pmgr_ps_target_write(uint32_t raw, uint32_t target, uint32_t *value);

/* MMIO to the PWM block is allowed only if ACPI reported the block active
 * (psta == 0xF) and the raw PS register it returned is a trusted read whose
 * ACTUAL nibble agrees.  Anything else must leave the driver inert. */
int kbdbl_power_ok(uint32_t psta, int raw_known, uint32_t raw);

/* ---- exit receipt ------------------------------------------------------ */

/* D0Exit to D3Final (shutdown, restart, device disable, rebalance) records
 * what it did in the device key, so the next boot can tell whether the lamp
 * was stopped and the leaf domain gated before the reset (item 3). */
#define KBDBL_EXIT_WAS_LIT       0x01u  /* a non-zero level was on the wire */
#define KBDBL_EXIT_STOP_WRITTEN  0x02u  /* CONTROL stop written in this exit */
#define KBDBL_EXIT_DRIVER_POWER  0x04u  /* driver gates the domain itself */
#define KBDBL_EXIT_GATED         0x08u  /* ACTUAL read back PWRGATE */
#define KBDBL_EXIT_FAULT         0x10u  /* inert start: no MMIO at all */
#define KBDBL_EXIT_READ_ONLY     0x20u  /* OutputEnable 0: never wrote PWM */

uint32_t kbdbl_exit_receipt(int was_lit, int stop_written, int driver_power,
                            int gated, int fault, int read_only);

/* 1 when the receipt proves no light was left on the wire: either nothing
 * was lit or the stop was written, and a driver-owned domain was gated. */
int kbdbl_exit_receipt_dark(uint32_t receipt);

/* ---- level state machine -------------------------------------------- */

enum kbdbl_display { KBDBL_DISPLAY_ON = 0, KBDBL_DISPLAY_DIMMED, KBDBL_DISPLAY_OFF };

struct kbdbl_state {
    uint32_t user_level;      /* persisted user/hotkey level, 0..255 */
    int user_level_explicit;  /* set by the user (persisted value / IOCTL) */
    uint32_t host_level;      /* Dynamic Lighting (LampArray) level */
    int host_controlled;      /* 1 when AutonomousMode == 0 */
    int in_d0;                /* device in D0 */
    enum kbdbl_display display;
    int keyboard_idle;        /* idle timeout elapsed */
    /* Diagnostic receipt of the last LampMulti/RangeUpdate seen (any mode,
     * before validation): report id, raw R, G, B, I and a running count. */
    uint32_t last_report_id;
    uint8_t last_rgbi[4];
    uint32_t report_count;
};

void kbdbl_state_init(struct kbdbl_state *state, const struct kbdbl_config *config);

/* The level that must be on the wire now (0 = PWM stopped). */
uint32_t kbdbl_effective_level(const struct kbdbl_state *state,
                               const struct kbdbl_config *config);

/* Persisted user level (9c930a8f): the service Parameters value wins; when it
 * is absent or out of range, a valid device-key value is used and *migrate is
 * set so the caller copies it to the service key once.  Returns
 * KBDBL_LEVEL_MAX + 1 when neither is valid ("user never chose", F2). */
uint32_t kbdbl_user_level_select(int service_present, uint32_t service_value,
                                 int device_present, uint32_t device_value,
                                 int *migrate);

/* S0-idle power reference (WdfDeviceStopIdle/ResumeIdle).  The decision is
 * taken under the driver's lock and the framework call is made outside it.
 * While an acquire is in flight no release is decided, so a ResumeIdle can
 * never precede the StopIdle it balances; the acquirer re-decides after its
 * StopIdle returns.  A hardware fault only blocks a new acquire. */
struct kbdbl_power_ref {
    int holding;              /* a StopIdle is (or is being) taken */
    int acquiring;            /* StopIdle decided, not yet returned */
};

enum {
    KBDBL_PREF_NONE = 0,
    KBDBL_PREF_ACQUIRE = 1,   /* call WdfDeviceStopIdle(FALSE) */
    KBDBL_PREF_RELEASE = 2    /* call WdfDeviceResumeIdle */
};

int kbdbl_power_ref_decide(struct kbdbl_power_ref *ref, int wanted, int fault);

/* After StopIdle returned; success = NT_SUCCESS.  Returns 1: re-decide. */
int kbdbl_power_ref_acquired(struct kbdbl_power_ref *ref, int success);

/* Hotkey / IOCTL step: +delta or -delta, clamped; returns new user level.
 * Steps follow a 16-step ladder so repeated presses reach 0 and 255. */
uint32_t kbdbl_step_level(uint32_t level, int direction);

/* Programming plan for a transition from 'from' to 'to' effective levels. */
struct kbdbl_reg_write {
    uint32_t offset;
    uint32_t value;
};

struct kbdbl_program {
    struct kbdbl_cycles cycles;   /* cycles the plan programs (0/0 = stop) */
    uint32_t count;               /* writes[0..count) in order */
    struct kbdbl_reg_write writes[3];
};

int kbdbl_plan_transition(const struct kbdbl_config *config, uint32_t from,
                          uint32_t to, struct kbdbl_program *out);

/* ---- HID LampArray (usage page 0x59) ----------------------------------- */

#define KBDBL_RID_ATTRIBUTES      1u
#define KBDBL_RID_ATTR_REQUEST    2u
#define KBDBL_RID_ATTR_RESPONSE   3u
#define KBDBL_RID_MULTI_UPDATE    4u
#define KBDBL_RID_RANGE_UPDATE    5u
#define KBDBL_RID_CONTROL         6u

#define KBDBL_LAMPARRAY_KIND_KEYBOARD 1u
#define KBDBL_LAMP_PURPOSE_CONTROL    1u
#define KBDBL_LAMP_PURPOSE_ACCENT     2u
#define KBDBL_INTENSITY_LEVELS        255u

#define KBDBL_ATTRIBUTES_REPORT_LEN     23u
#define KBDBL_ATTR_REQUEST_REPORT_LEN    3u
#define KBDBL_ATTR_RESPONSE_REPORT_LEN  29u
#define KBDBL_MULTI_UPDATE_REPORT_LEN    9u
#define KBDBL_RANGE_UPDATE_REPORT_LEN   10u
#define KBDBL_CONTROL_REPORT_LEN         2u

extern const uint8_t kbdbl_lamparray_descriptor[];
extern const size_t kbdbl_lamparray_descriptor_len;

/* Physical geometry of the keyboard deck backlight, micrometres. */
struct kbdbl_geometry {
    uint32_t width_um, height_um, depth_um;
    uint32_t update_interval_us;
};

int kbdbl_build_attributes(const struct kbdbl_geometry *geometry,
                           uint8_t *buffer, size_t length);

/* Lamp attributes for lamp 0 (the only lamp). */
int kbdbl_build_lamp_attributes(const struct kbdbl_geometry *geometry,
                                uint16_t lamp_id, uint8_t *buffer, size_t length);

/* Feature SET reports from Windows.  Each returns KBDBL_OK and updates
 * *state when the report is well-formed; malformed reports change nothing. */
int kbdbl_parse_attr_request(const uint8_t *buffer, size_t length,
                             uint16_t *lamp_id);
int kbdbl_apply_multi_update(struct kbdbl_state *state,
                             const uint8_t *buffer, size_t length);
int kbdbl_apply_range_update(struct kbdbl_state *state,
                             const uint8_t *buffer, size_t length);
int kbdbl_apply_control(struct kbdbl_state *state,
                        const uint8_t *buffer, size_t length);

/* RGBI -> level: round(max(R,G,B) x I / 255) (white programmable lamp). */
uint32_t kbdbl_rgbi_to_level(uint8_t r, uint8_t g, uint8_t b, uint8_t i);

#ifdef __cplusplus
}
#endif

#endif
