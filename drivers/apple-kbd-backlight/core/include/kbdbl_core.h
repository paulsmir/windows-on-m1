/*
 * J313 keyboard backlight: portable, deterministic core.
 *
 * Shared by the KMDF driver and the host unit tests.  It contains no
 * Windows or hardware access: register values, the level state machine and
 * the HID LampArray report codec only.  See
 * docs/drivers/kbd-backlight/DESIGN.md for the sources of every constant.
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

/* FPWM register offsets, from the macOS AppleS5L8920XFPWM::startPWM/stopPWM
 * disassembly (kernelcache 15.7.8 J313) and the ADT node /arm-io/fpwm. */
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

/* PMGR power-state register fields (m1n1 src/pmgr.c, Asahi pmgr-pwrstate). */
#define KBDBL_PMGR_PS_TARGET_MASK  0x0000000Fu
#define KBDBL_PMGR_PS_ACTUAL_SHIFT 4u
#define KBDBL_PMGR_PS_ACTUAL_MASK  0x000000F0u
#define KBDBL_PMGR_PS_ACTIVE       0xFu
#define KBDBL_PMGR_PS_PWRGATE      0x0u

#define KBDBL_LEVEL_MAX 255u

enum kbdbl_status {
    KBDBL_OK = 0,
    KBDBL_EINVAL = -1,
    KBDBL_ERANGE = -2,
    KBDBL_ESHORT = -3,
    KBDBL_EUNSUPPORTED = -4
};

/* Hardware contract carried by ACPI _DSD (generated from config JSON). */
struct kbdbl_config {
    uint32_t contract_version;  /* must be KBDBL_CONTRACT_VERSION */
    uint32_t clock_hz;          /* FPWM input clock, 24 MHz on J313 */
    uint32_t pwm_hz;            /* ADT kbd-backlight default-hz, 25 kHz */
    uint32_t max_duty_permille; /* upper duty cap, 1..1000 */
    uint32_t default_level;     /* 0..255, used when nothing is persisted */
    uint32_t dim_percent;       /* level kept while the display is dimmed */
    uint32_t idle_timeout_s;    /* 0 = never switch off on keyboard idle */
};

#define KBDBL_CONTRACT_VERSION 1u
#define KBDBL_CLOCK_HZ_MIN     1000000u
#define KBDBL_CLOCK_HZ_MAX     200000000u
#define KBDBL_PWM_HZ_MIN       100u
#define KBDBL_PWM_HZ_MAX       1000000u
#define KBDBL_PERIOD_MIN       16u   /* keep >= 16 steps of resolution */

int kbdbl_config_validate(const struct kbdbl_config *config);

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

/* ---- level state machine -------------------------------------------- */

enum kbdbl_display { KBDBL_DISPLAY_ON = 0, KBDBL_DISPLAY_DIMMED, KBDBL_DISPLAY_OFF };

struct kbdbl_state {
    uint32_t user_level;      /* persisted user/hotkey level, 0..255 */
    uint32_t host_level;      /* Dynamic Lighting (LampArray) level */
    int host_controlled;      /* 1 when AutonomousMode == 0 */
    int in_d0;                /* device in D0 */
    enum kbdbl_display display;
    int keyboard_idle;        /* idle timeout elapsed */
};

void kbdbl_state_init(struct kbdbl_state *state, const struct kbdbl_config *config);

/* The level that must be on the wire now (0 = PWM stopped). */
uint32_t kbdbl_effective_level(const struct kbdbl_state *state,
                               const struct kbdbl_config *config);

/* Hotkey / IOCTL step: +delta or -delta, clamped; returns new user level.
 * Steps follow a 16-step ladder so repeated presses reach 0 and 255. */
uint32_t kbdbl_step_level(uint32_t level, int direction);

/* Programming plan for a transition from 'from' to 'to' effective levels. */
struct kbdbl_program {
    int write_cycles;         /* write ON then OFF */
    struct kbdbl_cycles cycles;
    int write_control;
    uint32_t control;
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

/* Physical geometry of the J313 keyboard deck backlight, micrometres. */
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

/* RGBI -> level for the fixed-colour lamp: the Intensity channel. */
uint32_t kbdbl_rgbi_to_level(uint8_t r, uint8_t g, uint8_t b, uint8_t i);

#ifdef __cplusplus
}
#endif

#endif
