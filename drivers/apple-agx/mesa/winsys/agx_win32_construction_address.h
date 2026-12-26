#ifndef AGX_WIN32_CONSTRUCTION_ADDRESS_H
#define AGX_WIN32_CONSTRUCTION_ADDRESS_H

#include "apple_agx_state.h"

/* One object per live BO. No fixed number: 256 were not enough for DWM
 * (EXP1060), 4096 not for a game (EXP3286 o3311). */
typedef struct _AGX_WIN32_CONSTRUCTION_OBJECT {
  APPLE_AGX_U64 Token;
  APPLE_AGX_U64 Serial;
  APPLE_AGX_U64 Address;
  APPLE_AGX_U64 Bytes;
  APPLE_AGX_U32 Generation;
} AGX_WIN32_CONSTRUCTION_OBJECT;

typedef struct _AGX_WIN32_CONSTRUCTION_SPACE {
  APPLE_AGX_U64 Base;
  APPLE_AGX_U64 Next;
  APPLE_AGX_U32 Generation, Count, Capacity;
  AGX_WIN32_CONSTRUCTION_OBJECT *Objects; /* freed with the last object */
} AGX_WIN32_CONSTRUCTION_SPACE;

typedef enum _AGX_WIN32_CONSTRUCTION_RESULT {
  AgxWin32ConstructionSuccess = 0,
  AgxWin32ConstructionArgument,
  AgxWin32ConstructionState,
  AgxWin32ConstructionCapacity,
  AgxWin32ConstructionRange,
  AgxWin32ConstructionStale
} AGX_WIN32_CONSTRUCTION_RESULT;

AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionInitialize(
    AGX_WIN32_CONSTRUCTION_SPACE *Space, APPLE_AGX_U64 Base,
    APPLE_AGX_U32 Generation);
AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionReserve(
    AGX_WIN32_CONSTRUCTION_SPACE *Space, APPLE_AGX_U64 Token,
    APPLE_AGX_U64 Serial, APPLE_AGX_U64 Bytes, APPLE_AGX_U64 *Address);
AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionResolve(
    const AGX_WIN32_CONSTRUCTION_SPACE *Space, APPLE_AGX_U64 Token,
    APPLE_AGX_U64 Serial, APPLE_AGX_U64 Offset, APPLE_AGX_U64 Bytes,
    APPLE_AGX_U64 *Address);
AGX_WIN32_CONSTRUCTION_RESULT AgxWin32ConstructionRelease(
    AGX_WIN32_CONSTRUCTION_SPACE *Space, APPLE_AGX_U64 Token,
    APPLE_AGX_U64 Serial);

#endif
