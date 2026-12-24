/* SPDX-License-Identifier: MIT */
/*
 * BCM4377-family Bluetooth boot and setup sequence as data: the MMIO write lists for
 * firmware load and RTI, the verdicts on the observed boot registers, the ring open
 * order, and the HCI setup command plan (calibration, PTB, BD address).
 * The driver executes the lists; this file decides.  Order and values follow Asahi
 * hci_bcm4377.c (MIT option): bcm4377_boot, bcm4377_setup_rti, bcm4377_hci_open,
 * bcm4377_hci_setup.
 */
#ifndef BCMBT_BOOT_H
#define BCMBT_BOOT_H

#include "bcmbt_hci.h"
#include "bcmbt_ring.h"

typedef struct bcmbt_mmio_write {
    uint8_t bar;        /* 0 or 2 */
    uint32_t offset;    /* bar2 offsets already include chip->bar2_offset */
    uint32_t value;
} bcmbt_mmio_write;

#define BCMBT_MAX_WRITES 8u

/* Boot preconditions: bootstage 0 and RTI 0 (fresh after FLR).  BCMBT_OK or E_PROTO. */
int bcmbt_boot_precheck(uint32_t bootstage, uint32_t rti);

/* Firmware load: host window, firmware address/size, firmware doorbell (last).  The
 * firmware image must lie inside the device DMA window.  Returns the count or E_DMA. */
int bcmbt_fw_load_writes(const bcmbt_chip *c, uint64_t fw_dma, uint32_t fw_size,
                         bcmbt_mmio_write out[BCMBT_MAX_WRITES]);

/* RTI step 1: RTI_CONTROL = 1.  Step 2: RTI window, context address, RTI_CONTROL = 2. */
int bcmbt_rti1_writes(bcmbt_mmio_write out[BCMBT_MAX_WRITES]);
int bcmbt_rti2_writes(const bcmbt_chip *c, uint64_t ctx_dma, bcmbt_mmio_write out[BCMBT_MAX_WRITES]);

/* Wait verdicts (polled or interrupt driven alike):
 * BCMBT_WAIT_MORE (0) = keep waiting, BCMBT_WAIT_REACHED (1) = reached,
 * BCMBT_E_PROTO = changed to a wrong value, BCMBT_E_TIMEOUT = deadline passed.
 * (0.0.1.0-0.0.2.0 returned BCMBT_OK == 0 for "reached": indistinguishable from "keep
 * waiting", so every successful boot would have timed out.) */
#define BCMBT_WAIT_MORE    0
#define BCMBT_WAIT_REACHED 1
int bcmbt_wait_bootstage(uint32_t bootstage, uint32_t elapsed_ms);
int bcmbt_wait_rti(uint32_t rti, uint32_t want, uint32_t elapsed_ms);

/* Ring open order after RTI 2: completion rings first, then transfer rings.  Entries
 * are {is_comp, ring_id}; close order is the exact reverse. */
typedef struct bcmbt_ring_ref { uint8_t is_comp; uint8_t ring_id; } bcmbt_ring_ref;
#define BCMBT_OPEN_STEPS 10u
const bcmbt_ring_ref *bcmbt_open_order(void);

/* HCI setup plan, executed after the rings are open, one command at a time, each
 * waiting for its Command Complete:
 *   calibration chunks (if the chip sends calibration), PTB chunks, Read_BD_ADDR.
 * The BD address command (0xfc01) follows only when the controller reports the chip
 * default AND the platform address is usable. */
typedef struct bcmbt_setup_plan {
    const bcmbt_chip *chip;
    const uint8_t *cal;      /* selected Taurus blob, NULL when chip sends none */
    size_t cal_size;
    const uint8_t *ptb;
    size_t ptb_size;
    size_t n_cal;
    size_t n_ptb;
} bcmbt_setup_plan;

/* E_NOENT: calibration needed but missing / PTB missing. */
int bcmbt_setup_plan_init(bcmbt_setup_plan *p, const bcmbt_chip *c, const char *stepping,
                          const uint8_t *cal_plain, size_t cal_plain_size,
                          const uint8_t *cal_bf, size_t cal_bf_size,
                          const uint8_t *ptb, size_t ptb_size);
size_t bcmbt_setup_steps(const bcmbt_setup_plan *p);   /* n_cal + n_ptb + 1 */
/* Builds command i; *opcode receives the expected Command Complete opcode;
 * *fatal_on_fail tells whether a non-zero status aborts setup. */
int bcmbt_setup_cmd(const bcmbt_setup_plan *p, size_t i, uint8_t *out, size_t cap,
                    uint16_t *opcode, int *fatal_on_fail);

/* Read_BD_ADDR reply (return params after status) -> decision.
 * Returns 1 = send 0xfc01 with *cmd built, 0 = keep the controller address,
 * BCMBT_E_PROTO = malformed reply, BCMBT_E_NOENT = chip default and no usable
 * platform address (the radio must not be exposed: every J313 would share one
 * address). */
int bcmbt_bdaddr_decide(const bcmbt_chip *c, const uint8_t *ret, size_t ret_len,
                        const uint8_t *adt_addr /* NULL when none */,
                        uint8_t *cmd, size_t cap, int *cmd_len);

/* Posted-write contract gate.  On this platform a BAR write must reach the device as a
 * posted write; Windows maps BARs non-posted, so only a hypervisor window that forwards
 * writes posted makes them safe (m1n1 WOM1_WIFI_PCIE_BAR_TRAP / _BAR_RO).  A non-posted
 * write can stall the CPU in hardware, where no driver timeout can recover (EXP2579).
 * The driver issues no BAR write unless both BARs lie entirely inside the window the
 * platform declares posted.  Returns BCMBT_OK, BCMBT_E_NOENT (no window declared) or
 * BCMBT_E_DMA (a BAR outside it). */
int bcmbt_bar_posted_ok(uint64_t win_base, uint64_t win_len, uint64_t bar0, uint64_t bar0_len,
                        uint64_t bar2, uint64_t bar2_len);

/* Stage-1 memory type of a BAR mapping, from PAR_EL1 after AT S1E1R (MAIR format): 0x00 Device-nGnRnE,
 * 0x04 Device-nGnRE, 0x44 Normal non-cacheable (write-combining).  The Apple PCIe window takes posted
 * writes only; under a stage-2 Device-nGnRE window that needs 0x44 or 0x04 here (the Wi-Fi driver's
 * bcm_attr_posted_ok, same rule). */
#define BCMBT_ATTR_NONE 0xffffffffu
uint32_t bcmbt_par_attr(uint64_t par);
int bcmbt_attr_posted_ok(uint32_t attr);

#endif
