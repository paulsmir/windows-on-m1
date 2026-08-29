#ifndef APPLE_AGX_GFX_HANDOFF_H
#define APPLE_AGX_GFX_HANDOFF_H

#include "j313_agx_g2.generated.h"

/* Offsets are the GFXHandoffStruct contract used by m1n1. */
#define APPLE_AGX_GFX_HANDOFF_MAGIC_AP_OFFSET 0x000u
#define APPLE_AGX_GFX_HANDOFF_MAGIC_FW_OFFSET 0x008u
#define APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET 0x010u
#define APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET 0x011u
#define APPLE_AGX_GFX_HANDOFF_TURN_OFFSET 0x014u
#define APPLE_AGX_GFX_HANDOFF_CURRENT_CONTEXT_OFFSET 0x018u
#define APPLE_AGX_GFX_HANDOFF_FLUSH_STATE_OFFSET 0x020u
#define APPLE_AGX_GFX_HANDOFF_FLUSH_ADDRESS_OFFSET 0x028u
#define APPLE_AGX_GFX_HANDOFF_FLUSH_SIZE_OFFSET 0x030u
#define APPLE_AGX_GFX_HANDOFF_FLUSH_STRIDE 0x018u
#define APPLE_AGX_GFX_HANDOFF_FLUSH_CONTEXT_COUNT 0x041u
#define APPLE_AGX_GFX_HANDOFF_UNKNOWN2_OFFSET 0x638u
#define APPLE_AGX_GFX_HANDOFF_UNKNOWN3_OFFSET 0x640u
#define APPLE_AGX_GFX_HANDOFF_MINIMUM_SIZE 0x648u

typedef enum _APPLE_AGX_GFX_HANDOFF_RESULT {
  AppleAgxGfxHandoffResultOk = 0,
  AppleAgxGfxHandoffResultInvalidArgument,
  AppleAgxGfxHandoffResultInvalidGeometry,
  AppleAgxGfxHandoffResultInvalidState,
  AppleAgxGfxHandoffResultAccessFailed,
  AppleAgxGfxHandoffResultTimeout,
} APPLE_AGX_GFX_HANDOFF_RESULT;

typedef struct _APPLE_AGX_GFX_HANDOFF_REGION {
  unsigned long long PhysicalBase;
  unsigned int Length;
} APPLE_AGX_GFX_HANDOFF_REGION;

typedef struct _APPLE_AGX_GFX_HANDOFF_IO {
  void *Context;
  unsigned char (*Read8)(void *Context, unsigned int Offset,
                         unsigned char *Value);
  unsigned char (*Read32)(void *Context, unsigned int Offset,
                          unsigned int *Value);
  unsigned char (*Write8)(void *Context, unsigned int Offset,
                          unsigned char Value);
  unsigned char (*Write32)(void *Context, unsigned int Offset,
                           unsigned int Value);
  void (*Barrier)(void *Context);
  void (*Relax)(void *Context);
  unsigned long long (*Now)(void *Context);
} APPLE_AGX_GFX_HANDOFF_IO;

typedef struct _APPLE_AGX_GFX_HANDOFF_STATE {
  APPLE_AGX_GFX_HANDOFF_REGION Region;
  APPLE_AGX_GFX_HANDOFF_IO Io;
  unsigned char Bound;
  unsigned char Locked;
} APPLE_AGX_GFX_HANDOFF_STATE;

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffBindJ313(
    APPLE_AGX_GFX_HANDOFF_STATE *State,
    const APPLE_AGX_GFX_HANDOFF_REGION *Region,
    const APPLE_AGX_GFX_HANDOFF_IO *Io);

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffAcquire(
    APPLE_AGX_GFX_HANDOFF_STATE *State,
    unsigned long long TimeoutTicks);

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffRelease(
    APPLE_AGX_GFX_HANDOFF_STATE *State);

#endif /* APPLE_AGX_GFX_HANDOFF_H */
