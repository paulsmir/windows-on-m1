/* SPDX-License-Identifier: MIT */
/*
 * One display pipe of the machine for display_ext_on_test.c: the coprocessor
 * model, registers, page tables.  Compiled once per pipe.
 */
#ifndef DISPLAY_EXT_MACHINE_H
#define DISPLAY_EXT_MACHINE_H

#include <stddef.h>
#include <stdint.h>

#define MACHINE_READS 24

typedef struct MACHINE {
  uint64_t BootBase; /* what the boot firmware reserved lies here */
  void (*Load)(char **files);
  void (*Boot)(void);
  /* The driver's backend and core, for the model's own checks.  NULL: gone. */
  void (*Attach)(void *backend, void *core);
  void (*Leave)(void); /* the driver is freeing both */
  void (*SetClock)(uint64_t microseconds);
  uint32_t (*Read32)(uint32_t block, uint32_t at);
  void (*Write32)(uint32_t block, uint32_t at, uint32_t value);
  uint64_t (*Read64)(uint32_t block, uint32_t at);
  void (*Write64)(uint32_t block, uint32_t at, uint64_t value);
  int (*Pulse)(void);
  /* Memory that the driver takes and gives back. */
  void (*AddRam)(uint8_t *cpu, uint64_t physical, size_t size);
  void (*RemoveRam)(uint64_t physical);
  uint8_t *(*Reserved)(uint64_t physical, uint64_t size);
  void (*Port)(uint32_t port); /* the PHY that is routed to the pipe */
  int (*Step)(void); /* 0: nothing to do */
  int (*Line)(void); /* the interrupt line */
  uint64_t (*Next)(void); /* when it goes on by itself, 0 = never */
  /* Physical addresses outside RAM that the display may read now. */
  uint32_t (*Reads)(uint64_t *physical);
  int (*Running)(void);
  int (*Showing)(void); /* a picture, not black */
  uint32_t (*Resets)(void);
  /* The n-th event of a kind goes wrong; kinds: FAULT of the model. */
  void (*Fault)(uint32_t kind, uint32_t at);
  int (*Hit)(void);
  /* So many resets are ignored, so many invalidations not confirmed. */
  void (*Broken)(uint32_t resets, uint32_t stuck);
  void (*Silent)(int silent); /* the firmware reads no mail any more */
  void (*Chatter)(void); /* the line goes up though nobody has started it */
  void (*Again)(void); /* the same list of modes once more */
} MACHINE;

enum { MachineDrop = 1, MachineCrash = 3, MachineLink = 10, MachineUnplug = 11,
       MachineRefuseSubmit = 15, MachineAbort = 16 };

extern const MACHINE Machine0, Machine1;

#endif
