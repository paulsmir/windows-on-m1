/* SPDX-License-Identifier: MIT
 * A render of several layers (cube shadow maps, slices chosen by a geometry
 * shader, SV_RenderTargetArrayIndex): what the winsys checks before the KMD is
 * asked for a scene. A refused batch is dropped alone, the device stays: its
 * scene memory grows with the layer count, so a refusal is a matter of size,
 * not of a broken device.
 * APPLE_AGX_LAYERED_RENDER: exactly "1" = render several layers. Off until the
 * first hardware run; every such render was a lost device before (the KMD
 * refused its scene).
 * Pure: no Windows or Mesa types, so the host test runs it. */
#ifndef AGX_WIN32_LAYERED_H
#define AGX_WIN32_LAYERED_H

#include "apple_agx_g3_private_storage.h"
#include "apple_agx_g4_layers.h"
#include <stdlib.h>

#define AGX_WIN32_LAYERED_OK 0u
#define AGX_WIN32_LAYERED_OFF 1u     /* the switch */
#define AGX_WIN32_LAYERED_TOO_BIG 2u /* the scene can never be backed */
#define AGX_WIN32_LAYERED_TARGET 3u  /* a target has fewer layers than the render */
#define AGX_WIN32_LAYERED_NO_ROOM 4u /* the KMD had no room now */

static inline int agx_win32_layered_enabled(void) {
  const char *value = getenv("APPLE_AGX_LAYERED_RENDER");
  return value && value[0] == '1' && !value[1];
}

/* The KMD's own predicates, asked first. Never called for one layer. */
static inline unsigned agx_win32_layered_refusal(int enabled,
    const APPLE_AGX_G4_NATIVE_RENDER *render,
    const APPLE_AGX_G4_ATTACHMENT *attachments, unsigned count,
    unsigned color_bytes) {
  APPLE_AGX_G4_NATIVE_RENDER scene;
  if (!enabled) return AGX_WIN32_LAYERED_OFF;
  scene = *render;
  scene.Samples = 1; /* scene storage does not depend on the sample count */
  if (!AppleAgxG3PrivateSceneCanFit(&scene)) return AGX_WIN32_LAYERED_TOO_BIG;
  if (!AppleAgxG4LayersInAttachments(render, attachments, count, color_bytes))
    return AGX_WIN32_LAYERED_TARGET;
  return AGX_WIN32_LAYERED_OK;
}
#endif
