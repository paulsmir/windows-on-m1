#ifndef AGX_D3D12_ENHANCED_BARRIER_H
#define AGX_D3D12_ENHANCED_BARRIER_H

/* Enhanced barriers (command-list table 3D_0094, pfnBarrier) in the terms of
 * the ResourceBarrier code. AGX needs no work for either kind: Asahi's hazard
 * tracking orders the batches and layouts do not exist (a texture has one
 * layout for its life). What reads barriers is the overlap logic
 * (agx_d3d12_job_barriers.h), the deferred resolves and the receipts, so a
 * translated barrier must never say less than the application's: whatever
 * is not exactly one resource going from one access to another becomes the
 * barrier that orders everything (an aliasing barrier without a resource).
 *
 * Contract (d3d12umddi.h D3D12DDI_BARRIER_ACCESS / _SYNC / _LAYOUT). A
 * global barrier names no resource; one that only orders unordered access is
 * D3D12's UAV barrier of a null resource. ACCESS_COMMON (0) means any access
 * the layout allows. Plain C: also host-tested. */
#define AGX_D3D12_ENHANCED_GLOBAL 0u
#define AGX_D3D12_ENHANCED_TEXTURE 1u
#define AGX_D3D12_ENHANCED_BUFFER 2u

#define AGX_D3D12_ENHANCED_SYNC_SPLIT 0x80000000u
#define AGX_D3D12_ENHANCED_ACCESS_UAV 0x10u
#define AGX_D3D12_ENHANCED_ACCESS_NONE 0x80000000u

typedef struct AGX_D3D12_LEGACY_BARRIER {
  unsigned Type;  /* D3D12DDI_RESOURCE_BARRIER_TYPE: 0 transition, 2 UAV, 3 ranged */
  unsigned Flags; /* D3D12DDI_RESOURCE_BARRIER_FLAGS: 1 begin, 2 end, 8 aliasing */
  unsigned Before, After; /* D3D12DDI_RESOURCE_STATES of a transition */
} AGX_D3D12_LEGACY_BARRIER;

/* PIXEL_SHADER_RESOURCE, NON_PIXEL_SHADER_RESOURCE or both, by the stages
 * that read: SYNC_ALL, DRAW and ALL_SHADING hold pixel and other stages */
static inline unsigned AgxD3d12EnhancedShaderReads(unsigned sync) {
  const unsigned both = 0x1u | 0x2u | 0x1000u;
  const unsigned pixel = sync & 0x10u, other = sync & (0x8u | 0x80u | 0x2000u);
  if ((sync & both) || (pixel && other) || (!pixel && !other)) return 0x40u | 0x80u;
  return pixel ? 0x80u : 0x40u;
}

static inline unsigned AgxD3d12EnhancedState(unsigned sync, unsigned access, unsigned layout) {
  unsigned state = 0;
  if (access == AGX_D3D12_ENHANCED_ACCESS_NONE) return 0;
  if (access) {
    if (access & (0x1u | 0x2u)) state |= 0x1u;  /* vertex, constant buffer */
    if (access & 0x4u) state |= 0x2u;           /* index buffer */
    if (access & 0x8u) state |= 0x4u;           /* render target */
    if (access & AGX_D3D12_ENHANCED_ACCESS_UAV) state |= 0x8u;
    if (access & 0x20u) state |= 0x10u;         /* depth write */
    if (access & 0x40u) state |= 0x20u;         /* depth read */
    if (access & 0x80u) state |= AgxD3d12EnhancedShaderReads(sync);
    /* stream output, indirect argument, copy dest/source, resolve
     * dest/source: the same bits in both enumerations */
    state |= access & (0x100u | 0x200u | 0x400u | 0x800u | 0x1000u | 0x2000u);
    return state;
  }
  switch (layout) {
  case 2u: return 0x4u;                  /* RENDER_TARGET */
  case 3u: case 20u: case 26u: return 0x8u;  /* UNORDERED_ACCESS, direct, compute queue */
  case 4u: return 0x10u;                 /* DEPTH_STENCIL_WRITE */
  case 5u: return 0x20u;                 /* DEPTH_STENCIL_READ */
  case 6u: case 21u: case 27u: case 0x80000002u: return AgxD3d12EnhancedShaderReads(sync);
  case 0x80000003u: return 0x80u;        /* LEGACY_PIXEL_SHADER_RESOURCE */
  case 7u: case 22u: case 28u: case 0x80000000u: return 0x800u; /* COPY_SOURCE */
  case 8u: case 23u: case 29u: case 0x80000001u: return 0x400u; /* COPY_DEST */
  case 9u: return 0x2000u;               /* RESOLVE_SOURCE */
  case 10u: return 0x1000u;              /* RESOLVE_DEST */
  /* GENERIC_READ: every read a texture can have */
  case 1u: case 19u: case 25u: case 31u: return 0x40u | 0x80u | 0x800u;
  default: return 0;                     /* COMMON, PRESENT, UNDEFINED, video */
  }
}

static inline AGX_D3D12_LEGACY_BARRIER
AgxD3d12EnhancedBarrier(unsigned kind, unsigned sync_before, unsigned sync_after, unsigned access_before,
                        unsigned access_after, unsigned layout_before, unsigned layout_after) {
  AGX_D3D12_LEGACY_BARRIER out = {0, 0, 0, 0};
  const int uav = access_before == AGX_D3D12_ENHANCED_ACCESS_UAV && access_after == AGX_D3D12_ENHANCED_ACCESS_UAV;
  if (sync_after & AGX_D3D12_ENHANCED_SYNC_SPLIT) out.Flags |= 0x1u;
  if (sync_before & AGX_D3D12_ENHANCED_SYNC_SPLIT) out.Flags |= 0x2u;
  if (uav && (kind != AGX_D3D12_ENHANCED_TEXTURE || layout_before == layout_after)) {
    out.Type = 2u;
    return out;
  }
  if (kind == AGX_D3D12_ENHANCED_GLOBAL) {
    out.Type = 3u;
    out.Flags = 0x8u;
    return out;
  }
  if (kind == AGX_D3D12_ENHANCED_BUFFER) layout_before = layout_after = 0u; /* buffers have none */
  out.Before = AgxD3d12EnhancedState(sync_before, access_before, layout_before);
  out.After = AgxD3d12EnhancedState(sync_after, access_after, layout_after);
  return out;
}

#endif
