/* SPDX-License-Identifier: MIT */
/*
 * Guest view of the m1n1 USB-C port mailbox (docs/drivers/usb/DESIGN.md section 5.4).
 * Must match m1n1 src/hv_usb_mailbox.h; tests/test_apple_typec.py compares the two.
 * One 0x100-byte window per guest port; little-endian 32-bit registers.
 */
#ifndef APPLE_TYPEC_MAILBOX_H
#define APPLE_TYPEC_MAILBOX_H

#define ATC_MBOX_STRIDE 0x100u

#define ATC_MBOX_MAGIC          0x00u
#define ATC_MBOX_VERSION        0x04u
#define ATC_MBOX_PORT_STATE     0x08u
#define ATC_MBOX_EVENT_SEQ      0x0cu
#define ATC_MBOX_ACK_SEQ        0x10u
#define ATC_MBOX_GUEST_ROLE     0x14u
#define ATC_MBOX_FLAGS          0x18u
#define ATC_MBOX_DRIVER_PRESENT 0x1cu
#define ATC_MBOX_PC_STATUS      0x20u
#define ATC_MBOX_PC_DATA        0x24u
#define ATC_MBOX_PC_POWER       0x28u
#define ATC_MBOX_PHY_REQUEST    0x2cu
#define ATC_MBOX_PHY_RESULT     0x30u
#define ATC_MBOX_INT_EVENTS     0x38u
#define ATC_MBOX_CAPS           0x3cu
#define ATC_MBOX_PHY_PLAN       0x40u
#define ATC_MBOX_PLAN_SEQ       0x44u
#define ATC_MBOX_REQUEST_SEQ    0x48u

#define ATC_MBOX_MAGIC_VALUE    0x52425355u /* "USBR" */
#define ATC_MBOX_VERSION_MAJOR  1u

#define ATC_PORT_NONE        0u
#define ATC_PORT_HOST_READY  1u
#define ATC_PORT_UNSUPPORTED 2u
#define ATC_PORT_FAULT       3u

#define ATC_RESULT_PENDING 0u
#define ATC_RESULT_DONE    1u

#define ATC_PLAN_VALID          (1u << 31)
#define ATC_PLAN_HOST           (1u << 8)
#define ATC_PLAN_REASON_SHIFT   12u
#define ATC_PLAN_REASON_MASK    (0xfu << ATC_PLAN_REASON_SHIFT)
#define ATC_PLAN_REASON_BOOT    4u

#endif
