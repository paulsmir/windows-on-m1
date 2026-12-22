/* K48 transplant output gate (diagnostic builds only, APPLE_AGX_D3D12_SHADER_REPLACE_BUILD; included by
 * agx_d3d12_windows.cpp after the owner internals). One dispatch, one GPU batch, identical real inputs:
 *   A  copy every bound buffer view (UAVs, CBV buffer views or root constants, the indirect record) into
 *      READBACK-class buffers
 *   ours  dispatch our pipeline
 *   B  copy the UAVs (our outputs)
 *      restore the UAVs from A
 *   shadow  dispatch the shadow pipeline (the transplant blob)
 *   C  copy the UAVs (the shadow's outputs)
 *      restore the UAVs from B (the application continues with our outputs)
 * Then one synchronised read waits for that batch, <dir>\k48gate.bin is written (tools/agx_k48_gate.py compares B
 * with C, append-sorted) and the buffers are freed before the dispatch returns, so the application never runs with
 * the three sets allocated (EXP3015: one pool floor refusal in the gate run, the sets held ~4.1 s by the deferred
 * write). If the read fails, the write falls back to the next dispatch (AgxD3d12OwnerK48GatePoll). One shot per
 * process.
 * Memory (EXP3015): the gate refuses (reason 6) when available physical memory minus the three sets would fall under
 * AGX_K48_GATE_MIN_AVAIL_MB. EXP3020: inside GM available memory is ~1 GB (1053 MB at the gate dispatch; 4516 MB was
 * the kit's reading before GM started), so the first floor (4096 MB) refused every run. The floor guards Windows'
 * low-memory condition, which the pool's slab growth waits on: Microsoft documents its default as about 32 MB per 4 GB,
 * at most 64 MB (CreateMemoryResourceNotification); 256 MB left after the sets is four times that. Receipt measure-d3d12-k48-gate-mem
 * {phase, available MB, three sets in KB, held ms}: phase 0 at the gate dispatch before allocating, 1 after
 * allocating, 2 after freeing (held ms = allocation to free).
 * Windows (EXP3007: a GM root UAV view spans the rest of a 128-256 MiB buffer, over the 96 MiB cap, and the gate
 * refused at its first region): when the full views exceed the cap, each UAV is captured only where k48 writes,
 * from the params CBV (slot AGX_K48_GATE_PARAMS, our b1 = Metal buffer(1)) read on the CPU at record time. Apple's
 * m208 listing has exactly three store sites: atomic or/add on buffer(6) words cb[12] and cb[12]+55, nine vec4
 * device_store on buffer(3) at vec4 cb[4]+9n, one word device_store on buffer(5) at cb[6]+n, all for n < cb[0].
 * Window per UAV: words [cb[12], cb[12]+56) and [cb[6], cb[6]+cb[0]) on every UAV; vec4 [cb[4], cb[4]+9 cb[0])
 * on UAV 1 (buffer(3), ABI_EQUALITY). The CPU-read params go in the file (kind 3) so the verdict can check them
 * against the GPU copy of the CBV taken in A.
 * File: "K48G" u32 version 2, u32 regions, u32 tag; per region u32 kind (0 UAV, 1 CBV, 2 indirect record,
 * 3 params read on the CPU), u32 slot, u32 sets (1 or 3), u32 bytes, u64 base (byte offset of the window in the
 * view; 0 for whole views), then sets x bytes (A[, B, C]).
 * Receipt measure-d3d12-k48-gate {state, regions, total bytes, tag, fnv B, fnv C}: state 1 armed, 2 written,
 * 3 refused (the dispatch ran ours only; then fnv B = reason, fnv C = detail: 1 region too large (detail bytes >> 16),
 * 2 no readback memory, 3 params CBV not CPU-readable, 4 capacity cb[0] = 0, 5 copy or dispatch failed (detail hr),
 * 6 available memory under the floor (detail available MB), 7 traversal: a core window outside its view (detail slot), 8
 * traversal: a role UAV unbound (detail slot)),
 * 4 file error.
 * Profile 1 (APPLE_AGX_D3D12_GATE_PROFILE=trav, agx_d3d12_trav_gate_windows.h): the params are b1 words 0..5 and are always
 * read on the CPU (kind 3), because the traversal transplant is valid only on in-bounds data: Apple's kernel has no
 * bounds checks, ours guards its three atomics with exactly the core windows' words (ABI_EQUALITY "guard word" rows),
 * so a core window outside its view refuses the gate (reason 7) instead of comparing two different behaviours. When
 * the full views fit the cap they are captured whole (every byte compared); otherwise each role UAV is captured over
 * its core window plus AGX_TRAV_GATE_MARGIN bytes on each side (writes next to a window must not differ either), and
 * the restore before the shadow run covers the same regions (neither kernel stores outside its core windows).
 * Profile 2 (APPLE_AGX_D3D12_GATE_PROFILE=k49): k48's windows and verdict, plus the same in-bounds refusal (reason 7) for the
 * three role windows of m207.
 * Profile 3 (APPLE_AGX_D3D12_GATE_PROFILE=image): kernels that write an image (tools/agx_image_gate.py). In every profile a
 * texture view is captured too, or the gate refuses (reason 9, detail = slot).
 * File version 3 adds u32 profile, u32 nth (the gated dispatch's index of this pipeline, = the launch dump seq),
 * u32 x, y, z (workgroups) after the tag. */
#ifndef AGX_D3D12_K48_GATE_H
#define AGX_D3D12_K48_GATE_H

#define AGX_K48_GATE_REGIONS (3u * AGX_D3D12_UAV_SLOTS + AGX_D3D12_CBV_SLOTS + 2u)
#define AGX_K48_GATE_PARAMS 1u     /* params CBV slot (our b1) */
#define AGX_K48_GATE_RECORDS 1u    /* UAV of Metal buffer(3), the 9-vec4 records */
#include "agx_d3d12_k48_gate_windows.h"
#include "agx_d3d12_trav_gate_windows.h"
#define AGX_K48_GATE_MAX_TOTAL (96ull << 20) /* per set; three sets of UAVs */
#define AGX_K48_GATE_MIN_AVAIL_MB 256ull     /* available physical memory left after the three sets (EXP3020) */

#define AGX_K48_GATE_IMAGES 1
/* A 2D (array) texture view of one level: region kind 4. Captured and restored with AgxD3d12OwnerCopyTexture, tightly packed
 * rows. Gate file version 4 (only when such a region or kind 5 exists): the region header is followed by the seven words. */
struct AgxK48GateImage {
  UINT Level, FirstLayer, Layers, Width, Height, Block, Format;
};
struct AgxK48GateRegion {
  UINT Kind, Slot, Sets;
  struct AgxK48GateImage Image;
  unsigned long long Bytes, Base;
  AGX_D3D12_BUFFER Set[3];
  void *Root; /* root constants: a CPU copy instead of Set[0] */
};
struct AgxK48Gate {
  UINT State, Count, Tag, Profile, Nth, Groups[3];
  unsigned long long Total;
  LARGE_INTEGER Alloc;
  UINT MapUs; /* the synchronised read that waits for the gate's batch (EXP3022: phase timing) */
  struct AgxK48GateRegion R[AGX_K48_GATE_REGIONS];
  char Dir[MAX_PATH];
  char Name[48];
};
/* the in-run variant gate pass names each file; empty = k48gate.bin */
static char g_k48_gate_name[48];

static void k48_gate_receipt(UINT state, const AgxK48Gate *g, UINT fnv_b, UINT fnv_c) {
  const UINT v[6] = {state, g ? g->Count : 0u, g ? static_cast<UINT>(g->Total) : 0u, g ? g->Tag : 0u, fnv_b, fnv_c};
  AdmissionUmdDiagnostic("measure-d3d12-k48-gate", state == 1u || state == 2u ? S_OK : E_FAIL, v, 6);
}

static unsigned long long k48_avail_mb(void) {
  MEMORYSTATUSEX m = {};
  m.dwLength = sizeof(m);
  return GlobalMemoryStatusEx(&m) ? m.ullAvailPhys >> 20 : 0ull;
}

static void k48_gate_mem(UINT phase, const AgxK48Gate *g, unsigned long long avail) {
  UINT held = 0u;
  if (phase == 2u && g->Alloc.QuadPart) {
    LARGE_INTEGER now = {}, f = {};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    if (f.QuadPart) held = static_cast<UINT>((now.QuadPart - g->Alloc.QuadPart) * 1000 / f.QuadPart);
  }
  const UINT v[4] = {phase, static_cast<UINT>(avail), static_cast<UINT>((3ull * g->Total) >> 10), held};
  AdmissionUmdDiagnostic("measure-d3d12-k48-gate-mem", S_OK, v, 4);
}

static void k48_gate_free(AGX_D3D12_OWNER *owner, AgxK48Gate *g) {
  for (UINT i = 0; i < g->Count; ++i) {
    for (UINT s = 0; s < 3u; ++s)
      if (g->R[i].Set[s].Resource) AgxD3d12OwnerDestroyBuffer(owner, &g->R[i].Set[s]);
    if (g->R[i].Root) HeapFree(GetProcessHeap(), 0, g->R[i].Root);
    g->R[i].Root = NULL;
  }
}

static bool k48_gate_buffer(AGX_D3D12_OWNER *owner, unsigned long long bytes, AGX_D3D12_BUFFER *out) {
  AgxD3d12OwnerSetReadbackIntent(owner, TRUE);
  const HRESULT hr = AgxD3d12OwnerCreateBuffer(owner, bytes, TRUE, out);
  AgxD3d12OwnerSetReadbackIntent(owner, FALSE);
  if (FAILED(hr)) return false;
  if (!out->Cpu || AgxD3d12OwnerCpuMapIsPrivate(owner, out->Cpu)) {
    AgxD3d12OwnerDestroyBuffer(owner, out);
    return false;
  }
#ifdef APPLE_AGX_GPUVA_WINSYS
  remove_upload_target(owner, static_cast<struct pipe_resource *>(out->Resource));
#endif
  return true;
}

static bool k48_gate_add(AgxK48Gate *g, UINT kind, UINT slot, UINT sets, unsigned long long bytes,
                         unsigned long long base = 0ull) {
  if (!bytes || bytes > 0xffffffffull || g->Count >= AGX_K48_GATE_REGIONS) return false;
  if (kind == 0u || kind == 4u) {
    if (g->Total + bytes > AGX_K48_GATE_MAX_TOTAL) return false;
    g->Total += bytes;
  }
  AgxK48GateRegion &r = g->R[g->Count++];
  memset(&r, 0, sizeof(r));
  r.Kind = kind;
  r.Slot = slot;
  r.Sets = sets;
  r.Bytes = bytes;
  r.Base = base;
  return true;
}

/* the params words as the application left them for this dispatch (root constants, or the CPU view of the CBV) */
static bool k48_gate_params(const AGX_D3D12_CBV &c, UINT *cb, UINT words = AGX_K48_GATE_PARAM_WORDS) {
  const unsigned char *p = NULL;
  unsigned long long n = 0;
  if (c.Data) {
    p = static_cast<const unsigned char *>(c.Data);
    n = c.Bytes;
  } else if (c.Buffer && c.Buffer->Cpu && c.Offset < c.Buffer->Bytes) {
    p = static_cast<const unsigned char *>(c.Buffer->Cpu) + c.Offset;
    n = c.Buffer->Bytes - c.Offset;
    if (c.Bytes && c.Bytes < n) n = c.Bytes;
  }
  if (!p || n < 4ull * words) return false;
  memcpy(cb, p, 4u * words);
  return true;
}

static unsigned long long k48_uav_bytes(const AGX_D3D12_UAV &u) {
  if (!u.Buffer || u.Texture || u.Offset > u.Buffer->Bytes) return 0ull;
  return u.Bytes ? u.Bytes : u.Buffer->Bytes - u.Offset;
}
/* the size the shader's bounds guards see (set_shader_buffers buffer_size in bind_stage: the view, clipped to the rest of
 * the buffer); a root UAV has Bytes 0, so it is the rest of its heap from the root VA */
static unsigned long long trav_guard_bytes(const AGX_D3D12_UAV &u) {
  if (!u.Buffer || u.Texture || u.Offset >= u.Buffer->Bytes) return 0ull;
  const unsigned long long room = u.Buffer->Bytes - u.Offset;
  return u.Bytes && u.Bytes < room ? u.Bytes : room;
}

/* profile 1: params, refusal for out-of-bounds data, then whole views or the role windows */
static bool trav_gate_regions(AgxK48Gate *g, const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS],
                              const AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS], UINT *reason, UINT *detail) {
  UINT cb[AGX_TRAV_GATE_PARAM_WORDS] = {};
  if (!k48_gate_params(cbvs[AGX_K48_GATE_PARAMS], cb, AGX_TRAV_GATE_PARAM_WORDS)) { *reason = 3u; return false; }
  unsigned long long core_lo[AGX_D3D12_UAV_SLOTS], core_hi[AGX_D3D12_UAV_SLOTS], lo[AGX_D3D12_UAV_SLOTS],
      hi[AGX_D3D12_UAV_SLOTS];
  int role[AGX_D3D12_UAV_SLOTS] = {};
  for (UINT s = AGX_TRAV_SLOT_RECORDS; s <= AGX_TRAV_SLOT_FLAGS && s < AGX_D3D12_UAV_SLOTS; ++s) {
    const unsigned long long view = trav_guard_bytes(uavs[s]);
    if (!view) { *reason = 8u; *detail = s; return false; }
    role[s] = agx_trav_gate_window(cb, s, view, &core_lo[s], &core_hi[s], &lo[s], &hi[s]);
    if (role[s] < 0) { *reason = 7u; *detail = s; return false; }
  }
  if (!k48_gate_add(g, 3u, AGX_K48_GATE_PARAMS, 1u, sizeof(cb))) { *reason = 2u; return false; }
  AgxK48GateRegion &p = g->R[g->Count - 1u];
  p.Root = HeapAlloc(GetProcessHeap(), 0, sizeof(cb));
  if (!p.Root) { *reason = 2u; return false; }
  memcpy(p.Root, cb, sizeof(cb));
  unsigned long long full = 0ull;
  for (UINT i = 0; i < AGX_D3D12_UAV_SLOTS; ++i) full += trav_guard_bytes(uavs[i]);
  for (UINT i = 0; i < AGX_D3D12_UAV_SLOTS; ++i) {
    const unsigned long long view = trav_guard_bytes(uavs[i]);
    if (!view) continue;
    if (full <= AGX_K48_GATE_MAX_TOTAL) {
      if (!k48_gate_add(g, 0u, i, 3u, view)) { *reason = 1u; *detail = static_cast<UINT>(view >> 16); return false; }
    } else if (role[i] > 0) {
      if (!k48_gate_add(g, 0u, i, 3u, hi[i] - lo[i], lo[i])) {
        *reason = 1u;
        *detail = static_cast<UINT>((hi[i] - lo[i]) >> 16);
        return false;
      }
    }
  }
  return true;
}

/* every texture view: a kind 4 region, or a refusal (reason 9, detail = slot) - never skipped without a word */
static bool k48_gate_images(AgxK48Gate *g, const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS], UINT *reason, UINT *detail) {
  for (UINT i = 0; i < AGX_D3D12_UAV_SLOTS; ++i) {
    if (!uavs[i].Buffer || !uavs[i].Texture) continue;
    AgxK48GateImage m = {};
    if (!k48_gate_image_shape(uavs[i], &m) || !m.Width || !m.Height || !m.Block || !m.Layers ||
        !k48_gate_add(g, 4u, i, 3u, 1ull * m.Width * m.Height * m.Block * m.Layers)) {
      *reason = 9u;
      *detail = i;
      return false;
    }
    g->R[g->Count - 1u].Image = m;
  }
  return true;
}

/* one set of one written region: the application's view -> Set[set] (save) or back */
static HRESULT k48_gate_move(AGX_D3D12_OWNER *owner, const AgxK48GateRegion &r, UINT set, const AGX_D3D12_UAV &u,
                             bool save) {
  if (r.Kind == 0u)
    return save ? AgxD3d12OwnerCopy(owner, &r.Set[set], 0u, u.Buffer, u.Offset + r.Base, r.Bytes)
                : AgxD3d12OwnerCopy(owner, u.Buffer, u.Offset + r.Base, &r.Set[set], 0u, r.Bytes);
  if (r.Kind != 4u) return S_OK;
  HRESULT hr = S_OK;
  for (UINT l = 0; SUCCEEDED(hr) && l < r.Image.Layers; ++l) {
    AGX_D3D12_TEXTURE_COPY c = {};
    c.Texture = u.Buffer;
    c.Level = r.Image.Level;
    c.Layer = r.Image.FirstLayer + l;
    c.Width = r.Image.Width;
    c.Height = r.Image.Height;
    c.Depth = 1u;
    c.Buffer = &r.Set[set];
    c.Pitch = r.Image.Width * r.Image.Block;
    c.SlicePitch = c.Pitch * r.Image.Height;
    c.Offset = 1ull * l * c.SlicePitch;
    c.ToBuffer = save ? 1 : 0;
    hr = AgxD3d12OwnerCopyTexture(owner, &c);
  }
  return hr;
}

static void k48_gate_finish(AGX_D3D12_OWNER *owner, AgxK48Gate *g);

extern "C" HRESULT AgxD3d12OwnerK48Gate(AGX_D3D12_OWNER *owner, const AGX_D3D12_COMPUTE *ours,
                                        const AGX_D3D12_COMPUTE *shadow, const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS],
                                        const AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS],
                                        const AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS],
                                        const AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS], unsigned x,
                                        unsigned y, unsigned z, const AGX_D3D12_INDIRECT *indirect, const char *dir,
                                        unsigned tag, unsigned nth) {
  OwnerLock lock(owner);
  if (!owner || owner->K48Gate || !shadow || !dir)
    return AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  AgxK48Gate *g = static_cast<AgxK48Gate *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AgxK48Gate)));
  if (!g) return AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  owner->K48Gate = g; /* one shot, refused or not */
  g->Tag = tag;
  strncpy_s(g->Dir, sizeof(g->Dir), dir, _TRUNCATE);
  strncpy_s(g->Name, sizeof(g->Name), g_k48_gate_name[0] ? g_k48_gate_name : "k48gate.bin", _TRUNCATE);
  g->Profile = g_shader_replace_profile;
  g->Nth = nth;
  g->Groups[0] = x;
  g->Groups[1] = y;
  g->Groups[2] = z;
  bool ok = true;
  UINT reason = 0u, detail = 0u;
  unsigned long long full = 0ull;
  for (UINT i = 0; i < AGX_D3D12_UAV_SLOTS; ++i)
    if (uavs[i].Buffer) full += k48_uav_bytes(uavs[i]);
  if (g->Profile == AGX_GATE_PROFILE_K49) {
    /* k49 (m207): k48's store-site layout (records UAV 1 vec4 [cb4, cb4 + 9 cb0), slots UAV 3 [cb6, cb6 + cb0),
     * counter/flag UAV 4 words cb12, cb12 + 55; the k49 REPORT store-site table), but Apple's kernel has no bounds checks
     * and ours guards the UAV 4 atomics: a window outside its view refuses (reason 7), as in the traversal profile */
    UINT cb[AGX_K48_GATE_PARAM_WORDS] = {};
    const UINT role[3] = {1u, 3u, 4u};
    if (!k48_gate_params(cbvs[AGX_K48_GATE_PARAMS], cb)) { ok = false; reason = 3u; }
    for (UINT k = 0; ok && k < 3u; ++k) {
      const unsigned long long view = trav_guard_bytes(uavs[role[k]]);
      const unsigned long long hi = k == 0u ? 16ull * cb[4] + 144ull * cb[0] : k == 1u ? 4ull * cb[6] + 4ull * cb[0]
                                                                                   : 4ull * cb[12] + 224ull;
      if (!view) { ok = false; reason = 8u; detail = role[k]; }
      else if (hi > view || hi > 0xffffffffull) { ok = false; reason = 7u; detail = role[k]; }
    }
  }
  if (!ok) {
  } else if (g->Profile == AGX_GATE_PROFILE_IMAGE) {
    /* a kernel whose output is an image: the images alone, every buffer view only named (kind 5, no data), so the reader
     * can say which writes this file cannot show */
    bool any = false;
    for (UINT i = 0; ok && i < AGX_D3D12_UAV_SLOTS; ++i) {
      if (uavs[i].Buffer && uavs[i].Texture) any = true;
      if (!k48_uav_bytes(uavs[i])) continue;
      const unsigned long long view = k48_uav_bytes(uavs[i]);
      ok = k48_gate_add(g, 5u, i, 0u, view < 0xffffffffull ? view : 0xffffffffull);
      if (!ok) { reason = 1u; detail = i; }
    }
    if (ok && !any) { ok = false; reason = 8u; }
  } else if (g->Profile == AGX_GATE_PROFILE_TRAV) {
    ok = trav_gate_regions(g, uavs, cbvs, &reason, &detail);
  } else if (full <= AGX_K48_GATE_MAX_TOTAL) {
    for (UINT i = 0; ok && i < AGX_D3D12_UAV_SLOTS; ++i)
      if (uavs[i].Buffer && k48_uav_bytes(uavs[i])) { /* an empty view cannot be written */
        ok = k48_gate_add(g, 0u, i, 3u, k48_uav_bytes(uavs[i]));
        if (!ok) { reason = 1u; detail = static_cast<UINT>(k48_uav_bytes(uavs[i]) >> 16); }
      }
  } else {
    UINT cb[AGX_K48_GATE_PARAM_WORDS] = {};
    ok = k48_gate_params(cbvs[AGX_K48_GATE_PARAMS], cb);
    if (!ok) reason = 3u;
    if (ok && !cb[0]) { ok = false; reason = 4u; }
    if (ok) {
      ok = k48_gate_add(g, 3u, AGX_K48_GATE_PARAMS, 1u, sizeof(cb));
      if (ok) {
        AgxK48GateRegion &r = g->R[g->Count - 1u];
        r.Root = HeapAlloc(GetProcessHeap(), 0, sizeof(cb));
        ok = r.Root != NULL;
        if (ok) memcpy(r.Root, cb, sizeof(cb));
      }
      if (!ok) reason = 2u;
    }
    for (UINT i = 0; ok && i < AGX_D3D12_UAV_SLOTS; ++i) {
      if (!uavs[i].Buffer || !k48_uav_bytes(uavs[i])) continue;
      unsigned long long lo[3], hi[3];
      const UINT n = agx_k48_gate_windows(cb, i == AGX_K48_GATE_RECORDS, k48_uav_bytes(uavs[i]), lo, hi);
      for (UINT k = 0; ok && k < n; ++k) {
        ok = k48_gate_add(g, 0u, i, 3u, hi[k] - lo[k], lo[k]);
        if (!ok) { reason = 1u; detail = static_cast<UINT>((hi[k] - lo[k]) >> 16); }
      }
    }
  }
  if (ok) ok = k48_gate_images(g, uavs, &reason, &detail);
  for (UINT i = 0; ok && i < AGX_D3D12_CBV_SLOTS; ++i) {
    if (cbvs[i].Data) {
      ok = k48_gate_add(g, 1u, i, 1u, cbvs[i].Bytes);
      if (!ok) reason = 1u;
      if (ok) {
        AgxK48GateRegion &r = g->R[g->Count - 1u];
        r.Root = HeapAlloc(GetProcessHeap(), 0, cbvs[i].Bytes);
        ok = r.Root != NULL;
        if (ok) memcpy(r.Root, cbvs[i].Data, cbvs[i].Bytes);
      }
    } else if (cbvs[i].Buffer && cbvs[i].Offset < cbvs[i].Buffer->Bytes) {
      const unsigned long long rest = cbvs[i].Buffer->Bytes - cbvs[i].Offset;
      ok = k48_gate_add(g, 1u, i, 1u, cbvs[i].Bytes && cbvs[i].Bytes < rest ? cbvs[i].Bytes : (rest < 65536u ? rest : 65536u));
      if (!ok) reason = 1u;
    }
  }
  if (ok && indirect && indirect->Buffer && indirect->Offset <= indirect->Buffer->Bytes &&
      indirect->Buffer->Bytes - indirect->Offset >= 12u)
    ok = k48_gate_add(g, 2u, 0u, 1u, 12u);
  if (ok) {
    const unsigned long long avail = k48_avail_mb();
    k48_gate_mem(0u, g, avail);
    if (avail < AGX_K48_GATE_MIN_AVAIL_MB + ((3ull * g->Total) >> 20)) {
      ok = false;
      reason = 6u;
      detail = static_cast<UINT>(avail);
    }
  }
  if (ok) QueryPerformanceCounter(&g->Alloc);
  for (UINT i = 0; ok && i < g->Count; ++i)
    for (UINT s = 0; ok && s < g->R[i].Sets; ++s)
      if (!g->R[i].Root) {
        ok = k48_gate_buffer(owner, g->R[i].Bytes, &g->R[i].Set[s]);
        if (!ok) reason = 2u;
      }
  if (ok) k48_gate_mem(1u, g, k48_avail_mb());
  if (!ok) {
    k48_gate_free(owner, g);
    g->State = 3u;
    k48_gate_receipt(3u, g, reason, detail);
    return AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  }
  /* A: every view, before anything runs */
  HRESULT hr = S_OK;
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i) {
    const AgxK48GateRegion &r = g->R[i];
    if (r.Kind == 0u || r.Kind == 4u)
      hr = k48_gate_move(owner, r, 0u, uavs[r.Slot], true);
    else if (r.Kind == 1u && !r.Root)
      hr = AgxD3d12OwnerCopy(owner, &r.Set[0], 0u, cbvs[r.Slot].Buffer, cbvs[r.Slot].Offset, r.Bytes);
    else if (r.Kind == 2u)
      hr = AgxD3d12OwnerCopy(owner, &r.Set[0], 0u, indirect->Buffer, indirect->Offset, 12u);
  }
  if (SUCCEEDED(hr)) hr = AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i) /* B, then restore A */
    hr = k48_gate_move(owner, g->R[i], 1u, uavs[g->R[i].Slot], true);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i)
    hr = k48_gate_move(owner, g->R[i], 0u, uavs[g->R[i].Slot], false);
  if (SUCCEEDED(hr)) hr = AgxD3d12OwnerDispatch(owner, shadow, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i) /* C, then restore B */
    hr = k48_gate_move(owner, g->R[i], 2u, uavs[g->R[i].Slot], true);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i)
    hr = k48_gate_move(owner, g->R[i], 1u, uavs[g->R[i].Slot], false);
  g->State = SUCCEEDED(hr) ? 1u : 3u;
  k48_gate_receipt(g->State, g, g->State == 3u ? 5u : 0u, g->State == 3u ? static_cast<UINT>(hr) : 0u);
  if (g->State == 3u) return hr; /* the batch may still hold the sets: freed at owner destruction, as before */
  /* wait for the batch once (a synchronised map of the last copy's destination), then write and free now */
  UINT probe = 0u;
  const AgxK48GateRegion *last = NULL;
  for (UINT i = 0; i < g->Count; ++i)
    if (g->R[i].Kind == 0u || g->R[i].Kind == 4u) last = &g->R[i];
  LARGE_INTEGER m0 = {}, m1 = {}, mf = {};
  QueryPerformanceCounter(&m0);
  const bool read = last && SUCCEEDED(AgxD3d12OwnerReadBuffer(owner, &last->Set[2], 0ull, 4u, &probe));
  QueryPerformanceCounter(&m1);
  QueryPerformanceFrequency(&mf);
  g->MapUs = mf.QuadPart ? static_cast<UINT>((m1.QuadPart - m0.QuadPart) * 1000000 / mf.QuadPart) : 0u;
  if (read) k48_gate_finish(owner, g);
  return hr;
}

static bool k48_gate_write(HANDLE f, const void *p, unsigned long long n) {
  DWORD w = 0;
  return n <= 0xffffffffull && WriteFile(f, p, static_cast<DWORD>(n), &w, NULL) && w == n;
}

/* after each dispatch: write the file once no batch holds the buffers (never waits) */
static void k48_gate_finish(AGX_D3D12_OWNER *owner, AgxK48Gate *g) {
  for (UINT i = 0; i < g->Count; ++i)
    for (UINT s = 0; s < g->R[i].Sets; ++s)
      if (g->R[i].Set[s].Resource &&
          AgxWin32AsahiResourceBusy(owner->Context, static_cast<struct pipe_resource *>(g->R[i].Set[s].Resource)))
        return;
  /* EXP3022 (held 4240 ms, ~4.04 s of uninstrumented CPU time): copy each set once into a cached heap buffer and
   * write / hash from it instead of reading the readback mapping byte by byte; time every step
   * (measure-d3d12-k48-gate-steps {map, copy, write, hash, free in us, staged 1|0}). */
  LARGE_INTEGER qf = {}, q0 = {}, q1 = {};
  QueryPerformanceFrequency(&qf);
  auto us = [&](const LARGE_INTEGER &a, const LARGE_INTEGER &b) {
    return qf.QuadPart ? static_cast<UINT>((b.QuadPart - a.QuadPart) * 1000000 / qf.QuadPart) : 0u;
  };
  UINT copy_us = 0u, write_us = 0u, hash_us = 0u, free_us = 0u;
  unsigned long long biggest = 0ull;
  for (UINT i = 0; i < g->Count; ++i)
    if (g->R[i].Bytes > biggest) biggest = g->R[i].Bytes;
  unsigned char *staging = biggest ? static_cast<unsigned char *>(HeapAlloc(GetProcessHeap(), 0, biggest)) : NULL;
  char path[MAX_PATH + 64];
  _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\%s", g->Dir, g->Name);
  HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  bool ok = f != INVALID_HANDLE_VALUE;
  UINT version = 3u;
  for (UINT i = 0; i < g->Count; ++i)
    if (g->R[i].Kind >= 4u) version = 4u;
  const UINT head[9] = {0x4734384bu /* "K48G" */, version, g->Count, g->Tag, g->Profile, g->Nth,
                        g->Groups[0], g->Groups[1], g->Groups[2]};
  ok = ok && k48_gate_write(f, head, sizeof(head));
  UINT fnv_b = 2166136261u, fnv_c = 2166136261u;
  for (UINT i = 0; ok && i < g->Count; ++i) {
    const AgxK48GateRegion &r = g->R[i];
    const UINT rh[6] = {r.Kind, r.Slot, r.Sets, static_cast<UINT>(r.Bytes), static_cast<UINT>(r.Base),
                        static_cast<UINT>(r.Base >> 32)};
    ok = k48_gate_write(f, rh, sizeof(rh));
    if (ok && r.Kind == 4u) ok = k48_gate_write(f, &r.Image, sizeof(r.Image));
    for (UINT s = 0; ok && s < r.Sets; ++s) {
      const void *data = r.Root ? r.Root : r.Set[s].Cpu;
      if (staging && !r.Root) {
        QueryPerformanceCounter(&q0);
        memcpy(staging, data, static_cast<size_t>(r.Bytes));
        QueryPerformanceCounter(&q1);
        copy_us += us(q0, q1);
        data = staging;
      }
      QueryPerformanceCounter(&q0);
      ok = k48_gate_write(f, data, r.Bytes);
      QueryPerformanceCounter(&q1);
      write_us += us(q0, q1);
      if ((r.Kind == 0u || r.Kind == 4u) && s >= 1u) {
        QueryPerformanceCounter(&q0);
        const unsigned char *p = static_cast<const unsigned char *>(data);
        UINT &h = s == 1u ? fnv_b : fnv_c;
        for (unsigned long long k = 0; k < r.Bytes; ++k) h = (h ^ p[k]) * 16777619u;
        QueryPerformanceCounter(&q1);
        hash_us += us(q0, q1);
      }
    }
  }
  if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  if (staging) HeapFree(GetProcessHeap(), 0, staging);
  QueryPerformanceCounter(&q0);
  k48_gate_free(owner, g);
  QueryPerformanceCounter(&q1);
  free_us = us(q0, q1);
  g->State = ok ? 2u : 4u;
  k48_gate_receipt(g->State, g, fnv_b, fnv_c);
  k48_gate_mem(2u, g, k48_avail_mb());
  const UINT steps[6] = {g->MapUs, copy_us, write_us, hash_us, free_us, staging ? 1u : 0u};
  AdmissionUmdDiagnostic("measure-d3d12-k48-gate-steps", S_OK, steps, 6);
}

extern "C" void AgxD3d12OwnerK48GatePoll(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  AgxK48Gate *g = owner ? owner->K48Gate : NULL;
  if (g && g->State == 1u) k48_gate_finish(owner, g);
}

static void k48_gate_destroy(AGX_D3D12_OWNER *owner) {
  if (!owner->K48Gate) return;
  k48_gate_free(owner, owner->K48Gate);
  HeapFree(GetProcessHeap(), 0, owner->K48Gate);
  owner->K48Gate = NULL;
}

/* the next gate of a gate pass: only when no batch can still hold the last one's buffers */
extern "C" BOOL AgxD3d12OwnerK48GateNext(AGX_D3D12_OWNER *owner, unsigned tag, unsigned variant) {
  OwnerLock lock(owner);
  if (!owner) return FALSE;
  const AgxK48Gate *g = owner->K48Gate;
  if (g) {
    if (g->State == 1u) return FALSE;
    for (UINT i = 0; i < g->Count; ++i)
      for (UINT s = 0; s < 3u; ++s)
        if (g->R[i].Set[s].Resource) return FALSE;
    k48_gate_destroy(owner);
  }
  _snprintf_s(g_k48_gate_name, sizeof(g_k48_gate_name), _TRUNCATE, "abgate-%08x-%u.bin", tag, variant);
  return TRUE;
}

#endif
