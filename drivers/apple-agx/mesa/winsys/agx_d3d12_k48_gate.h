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
 * Once no batch holds the buffers, <dir>\k48gate.bin is written (tools/agx_k48_gate.py compares B with C,
 * append-sorted) and the buffers are freed. One shot per process.
 * File: "K48G" u32 version 1, u32 regions, u32 tag; per region u32 kind (0 UAV, 1 CBV, 2 indirect record),
 * u32 slot, u32 sets (1 or 3), u32 bytes, then sets x bytes (A[, B, C]).
 * Receipt measure-d3d12-k48-gate {state, regions, total bytes, tag, fnv B, fnv C}: state 1 armed, 2 written,
 * 3 refused (too large / no readback memory / write failure; the dispatch ran ours only), 4 file error. */
#ifndef AGX_D3D12_K48_GATE_H
#define AGX_D3D12_K48_GATE_H

#define AGX_K48_GATE_REGIONS (AGX_D3D12_UAV_SLOTS + AGX_D3D12_CBV_SLOTS + 1u)
#define AGX_K48_GATE_MAX_TOTAL (96ull << 20) /* per set; three sets of UAVs */

struct AgxK48GateRegion {
  UINT Kind, Slot, Sets;
  unsigned long long Bytes;
  AGX_D3D12_BUFFER Set[3];
  void *Root; /* root constants: a CPU copy instead of Set[0] */
};
struct AgxK48Gate {
  UINT State, Count, Tag;
  unsigned long long Total;
  struct AgxK48GateRegion R[AGX_K48_GATE_REGIONS];
  char Dir[MAX_PATH];
};

static void k48_gate_receipt(UINT state, const AgxK48Gate *g, UINT fnv_b, UINT fnv_c) {
  const UINT v[6] = {state, g ? g->Count : 0u, g ? static_cast<UINT>(g->Total) : 0u, g ? g->Tag : 0u, fnv_b, fnv_c};
  AdmissionUmdDiagnostic("measure-d3d12-k48-gate", state == 1u || state == 2u ? S_OK : E_FAIL, v, 6);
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

static bool k48_gate_add(AgxK48Gate *g, UINT kind, UINT slot, UINT sets, unsigned long long bytes) {
  if (!bytes || bytes > 0xffffffffull || g->Count >= AGX_K48_GATE_REGIONS) return false;
  if (kind == 0u) {
    if (g->Total + bytes > AGX_K48_GATE_MAX_TOTAL) return false;
    g->Total += bytes;
  }
  AgxK48GateRegion &r = g->R[g->Count++];
  memset(&r, 0, sizeof(r));
  r.Kind = kind;
  r.Slot = slot;
  r.Sets = sets;
  r.Bytes = bytes;
  return true;
}

static unsigned long long k48_uav_bytes(const AGX_D3D12_UAV &u) {
  if (!u.Buffer || u.Texture || u.Offset > u.Buffer->Bytes) return 0ull;
  return u.Bytes ? u.Bytes : u.Buffer->Bytes - u.Offset;
}

extern "C" HRESULT AgxD3d12OwnerK48Gate(AGX_D3D12_OWNER *owner, const AGX_D3D12_COMPUTE *ours,
                                        const AGX_D3D12_COMPUTE *shadow, const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS],
                                        const AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS],
                                        const AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS],
                                        const AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS], unsigned x,
                                        unsigned y, unsigned z, const AGX_D3D12_INDIRECT *indirect, const char *dir,
                                        unsigned tag) {
  OwnerLock lock(owner);
  if (!owner || owner->K48Gate || !shadow || !dir)
    return AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  AgxK48Gate *g = static_cast<AgxK48Gate *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AgxK48Gate)));
  if (!g) return AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  owner->K48Gate = g; /* one shot, refused or not */
  g->Tag = tag;
  strncpy_s(g->Dir, sizeof(g->Dir), dir, _TRUNCATE);
  bool ok = true;
  for (UINT i = 0; ok && i < AGX_D3D12_UAV_SLOTS; ++i)
    if (uavs[i].Buffer) ok = k48_gate_add(g, 0u, i, 3u, k48_uav_bytes(uavs[i]));
  for (UINT i = 0; ok && i < AGX_D3D12_CBV_SLOTS; ++i) {
    if (cbvs[i].Data) {
      ok = k48_gate_add(g, 1u, i, 1u, cbvs[i].Bytes);
      if (ok) {
        AgxK48GateRegion &r = g->R[g->Count - 1u];
        r.Root = HeapAlloc(GetProcessHeap(), 0, cbvs[i].Bytes);
        ok = r.Root != NULL;
        if (ok) memcpy(r.Root, cbvs[i].Data, cbvs[i].Bytes);
      }
    } else if (cbvs[i].Buffer && cbvs[i].Offset < cbvs[i].Buffer->Bytes) {
      const unsigned long long rest = cbvs[i].Buffer->Bytes - cbvs[i].Offset;
      ok = k48_gate_add(g, 1u, i, 1u, cbvs[i].Bytes && cbvs[i].Bytes < rest ? cbvs[i].Bytes : (rest < 65536u ? rest : 65536u));
    }
  }
  if (ok && indirect && indirect->Buffer && indirect->Offset <= indirect->Buffer->Bytes &&
      indirect->Buffer->Bytes - indirect->Offset >= 12u)
    ok = k48_gate_add(g, 2u, 0u, 1u, 12u);
  for (UINT i = 0; ok && i < g->Count; ++i)
    for (UINT s = 0; ok && s < g->R[i].Sets; ++s)
      if (!g->R[i].Root) ok = k48_gate_buffer(owner, g->R[i].Bytes, &g->R[i].Set[s]);
  if (!ok) {
    k48_gate_free(owner, g);
    g->State = 3u;
    k48_gate_receipt(3u, g, 0u, 0u);
    return AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  }
  /* A: every view, before anything runs */
  HRESULT hr = S_OK;
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i) {
    const AgxK48GateRegion &r = g->R[i];
    if (r.Kind == 0u)
      hr = AgxD3d12OwnerCopy(owner, &r.Set[0], 0u, uavs[r.Slot].Buffer, uavs[r.Slot].Offset, r.Bytes);
    else if (r.Kind == 1u && !r.Root)
      hr = AgxD3d12OwnerCopy(owner, &r.Set[0], 0u, cbvs[r.Slot].Buffer, cbvs[r.Slot].Offset, r.Bytes);
    else if (r.Kind == 2u)
      hr = AgxD3d12OwnerCopy(owner, &r.Set[0], 0u, indirect->Buffer, indirect->Offset, 12u);
  }
  if (SUCCEEDED(hr)) hr = AgxD3d12OwnerDispatch(owner, ours, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i) /* B, then restore A */
    if (g->R[i].Kind == 0u)
      hr = AgxD3d12OwnerCopy(owner, &g->R[i].Set[1], 0u, uavs[g->R[i].Slot].Buffer, uavs[g->R[i].Slot].Offset, g->R[i].Bytes);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i)
    if (g->R[i].Kind == 0u)
      hr = AgxD3d12OwnerCopy(owner, uavs[g->R[i].Slot].Buffer, uavs[g->R[i].Slot].Offset, &g->R[i].Set[0], 0u, g->R[i].Bytes);
  if (SUCCEEDED(hr)) hr = AgxD3d12OwnerDispatch(owner, shadow, uavs, cbvs, srvs, samplers, x, y, z, indirect);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i) /* C, then restore B */
    if (g->R[i].Kind == 0u)
      hr = AgxD3d12OwnerCopy(owner, &g->R[i].Set[2], 0u, uavs[g->R[i].Slot].Buffer, uavs[g->R[i].Slot].Offset, g->R[i].Bytes);
  for (UINT i = 0; SUCCEEDED(hr) && i < g->Count; ++i)
    if (g->R[i].Kind == 0u)
      hr = AgxD3d12OwnerCopy(owner, uavs[g->R[i].Slot].Buffer, uavs[g->R[i].Slot].Offset, &g->R[i].Set[1], 0u, g->R[i].Bytes);
  g->State = SUCCEEDED(hr) ? 1u : 3u;
  k48_gate_receipt(g->State, g, 0u, 0u);
  return hr;
}

static bool k48_gate_write(HANDLE f, const void *p, unsigned long long n) {
  DWORD w = 0;
  return n <= 0xffffffffull && WriteFile(f, p, static_cast<DWORD>(n), &w, NULL) && w == n;
}

/* after each dispatch: write the file once no batch holds the buffers (never waits) */
extern "C" void AgxD3d12OwnerK48GatePoll(AGX_D3D12_OWNER *owner) {
  OwnerLock lock(owner);
  AgxK48Gate *g = owner ? owner->K48Gate : NULL;
  if (!g || g->State != 1u) return;
  for (UINT i = 0; i < g->Count; ++i)
    for (UINT s = 0; s < g->R[i].Sets; ++s)
      if (g->R[i].Set[s].Resource &&
          AgxWin32AsahiResourceBusy(owner->Context, static_cast<struct pipe_resource *>(g->R[i].Set[s].Resource)))
        return;
  char path[MAX_PATH + 16];
  _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\k48gate.bin", g->Dir);
  HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  bool ok = f != INVALID_HANDLE_VALUE;
  const UINT head[4] = {0x4734384bu /* "K48G" */, 1u, g->Count, g->Tag};
  ok = ok && k48_gate_write(f, head, sizeof(head));
  UINT fnv_b = 2166136261u, fnv_c = 2166136261u;
  for (UINT i = 0; ok && i < g->Count; ++i) {
    const AgxK48GateRegion &r = g->R[i];
    const UINT rh[4] = {r.Kind, r.Slot, r.Sets, static_cast<UINT>(r.Bytes)};
    ok = k48_gate_write(f, rh, sizeof(rh));
    for (UINT s = 0; ok && s < r.Sets; ++s) {
      const void *data = r.Root ? r.Root : r.Set[s].Cpu;
      ok = k48_gate_write(f, data, r.Bytes);
      if (r.Kind == 0u && s >= 1u) {
        const unsigned char *p = static_cast<const unsigned char *>(data);
        UINT &h = s == 1u ? fnv_b : fnv_c;
        for (unsigned long long k = 0; k < r.Bytes; ++k) h = (h ^ p[k]) * 16777619u;
      }
    }
  }
  if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  k48_gate_free(owner, g);
  g->State = ok ? 2u : 4u;
  k48_gate_receipt(g->State, g, fnv_b, fnv_c);
}

static void k48_gate_destroy(AGX_D3D12_OWNER *owner) {
  if (!owner->K48Gate) return;
  k48_gate_free(owner, owner->K48Gate);
  HeapFree(GetProcessHeap(), 0, owner->K48Gate);
  owner->K48Gate = NULL;
}

#endif
