#ifndef APPLE_AGX_GFX_HANDOFF_H
#define APPLE_AGX_GFX_HANDOFF_H

#include "j313_agx_g2.generated.h"

#define APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET 0x010u
#define APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET 0x011u
#define APPLE_AGX_GFX_HANDOFF_TURN_OFFSET 0x014u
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
  unsigned char (*Read8)(void *, unsigned int, unsigned char *);
  unsigned char (*Read32)(void *, unsigned int, unsigned int *);
  unsigned char (*Write8)(void *, unsigned int, unsigned char);
  unsigned char (*Write32)(void *, unsigned int, unsigned int);
  void (*Barrier)(void *);
  void (*Relax)(void *);
  unsigned long long (*Now)(void *);
} APPLE_AGX_GFX_HANDOFF_IO;

typedef struct _APPLE_AGX_GFX_HANDOFF_STATE {
  APPLE_AGX_GFX_HANDOFF_REGION Region;
  APPLE_AGX_GFX_HANDOFF_IO Io;
  unsigned char Bound;
  unsigned char Locked;
} APPLE_AGX_GFX_HANDOFF_STATE;

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffBindJ313(
    APPLE_AGX_GFX_HANDOFF_STATE *, const APPLE_AGX_GFX_HANDOFF_REGION *,
    const APPLE_AGX_GFX_HANDOFF_IO *);
APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffAcquire(
    APPLE_AGX_GFX_HANDOFF_STATE *, unsigned long long);
APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffRelease(
    APPLE_AGX_GFX_HANDOFF_STATE *);

#endif
