/* Traversal transplant diagnostics (diagnostic builds only, APPLE_AGX_D3D12_SHADER_REPLACE_BUILD; included by
 * agx_d3d12_windows.cpp after agx_d3d12_k48_gate.h).
 * Launch dump (APPLE_AGX_D3D12_LAUNCH_DUMP=<tag>): GravityMark dispatches the traversal several times per frame (five in
 * the EXP3015-era traces) and the code depends on the launch only through b1 (cb0..cb5), the workgroup count and the
 * root pointers. measure-d3d12-launch {tag, pso, seq, x, y, z, readable, cb0..cb5, guard bytes of UAV 5, of UAV 6} per
 * dispatch names each launch; seq is the pipeline's dispatch index, the same count the gate's nth uses, so the verdict
 * can tell which launch the gate compared and the timing can be split per launch class (tools/agx_trav_gate.py,
 * tools/agx_k48_timing.py --per-launch).
 * Overflow observer (APPLE_AGX_D3D12_TRAV_OBSERVE=1, profile trav): the traversal appends into capacity-bounded
 * windows and sets flag 4 (leaves) or 128 (records) in u16[cb5] when a launch's demand exceeds the room; a run in which
 * a launch overflowed does different work, so its timing must not be read. Phase 0 (before the dispatch's split, so it
 * lands in the previous job) and phase 1 (after the split that follows the dispatch, APPLE_AGX_D3D12_SPLIT_AFTER, so it
 * lands in the next job) copy the flags word, the record counter (cb5 + 31, UAV 6) and the leaf counter (cb5 + 8,
 * UAV 5) into a readback ring of AGX_TRAV_OBS_CHUNKS chunks; the traversal's own job holds no observer work. A filled
 * chunk is read once no batch holds it and gives one measure-d3d12-trav-observe {seq, flags, records, leaves before,
 * flags, records, leaves after} per launch; a launch that finds no free chunk, unreadable params or words outside the
 * views is counted in measure-d3d12-trav-observe-drop {seq, reason (1 no chunk, 2 params, 3 bounds, 4 copy), total}.
 * Profile k49 (APPLE_AGX_D3D12_GATE_PROFILE=k49, architect 2026-11-27): the observed words are m207's flag word cb12
 * (bit 0x2000) and its counter cb12 + 55, both in UAV 4; the third word repeats the counter. */
#ifndef AGX_D3D12_TRAV_OBSERVE_H
#define AGX_D3D12_TRAV_OBSERVE_H

#define AGX_TRAV_OBS_CHUNK 64u   /* launches per chunk */
#define AGX_TRAV_OBS_CHUNKS 16u  /* ~3 frames of five launches per chunk; 16 chunks cover ~0.8 s of GPU latency */
#define AGX_TRAV_OBS_ENTRY 24u   /* 3 words before, 3 words after */

struct AgxTravObsChunk {
  AGX_D3D12_BUFFER Buf;
  UINT State; /* 0 free, 1 filling, 2 full (waiting for its batch) */
  UINT Used;
  UINT Seq[AGX_TRAV_OBS_CHUNK];
  UINT Valid[AGX_TRAV_OBS_CHUNK]; /* bit 0 before copied, bit 1 after copied */
};
struct AgxTravObs {
  struct AgxTravObsChunk C[AGX_TRAV_OBS_CHUNKS];
  UINT Cur, Dropped, Failed;
  int Pending; /* entry index of the launch between its two phases, -1 none */
  UINT PendingChunk;
};

extern "C" void AgxD3d12OwnerLaunchDump(AGX_D3D12_OWNER *owner, unsigned tag, unsigned pso, unsigned seq, unsigned x,
                                        unsigned y, unsigned z, const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS],
                                        const AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS]) {
  (void)owner;
  UINT cb[AGX_TRAV_GATE_PARAM_WORDS] = {};
  const bool readable = k48_gate_params(cbvs[AGX_K48_GATE_PARAMS], cb, AGX_TRAV_GATE_PARAM_WORDS);
  UINT v[15] = {tag, pso, seq, x, y, z, readable ? 1u : 0u};
  for (UINT i = 0; i < AGX_TRAV_GATE_PARAM_WORDS; ++i) v[7 + i] = readable ? cb[i] : 0xffffffffu;
  v[13] = static_cast<UINT>(trav_guard_bytes(uavs[AGX_TRAV_SLOT_LEAFCTR]));
  v[14] = static_cast<UINT>(trav_guard_bytes(uavs[AGX_TRAV_SLOT_FLAGS]));
  AdmissionUmdDiagnostic("measure-d3d12-launch", readable ? S_OK : E_FAIL, v, 15);
}

static void trav_observe_drop(AgxTravObs *o, UINT seq, UINT reason) {
  ++o->Dropped;
  const UINT v[3] = {seq, reason, o->Dropped};
  AdmissionUmdDiagnostic("measure-d3d12-trav-observe-drop", E_FAIL, v, 3);
}

/* full chunks whose batch completed: one receipt per launch, then the chunk is free again (never waits) */
static void trav_observe_poll(AGX_D3D12_OWNER *owner, AgxTravObs *o) {
  for (UINT c = 0; c < AGX_TRAV_OBS_CHUNKS; ++c) {
    AgxTravObsChunk &k = o->C[c];
    if (k.State != 2u || !k.Buf.Resource) continue;
    if (AgxWin32AsahiResourceBusy(owner->Context, static_cast<struct pipe_resource *>(k.Buf.Resource))) continue;
    UINT words[AGX_TRAV_OBS_CHUNK * AGX_TRAV_OBS_ENTRY / 4u];
    memcpy(words, k.Buf.Cpu, sizeof(words)); /* one pass over the readback mapping */
    for (UINT e = 0; e < k.Used; ++e) {
      if (k.Valid[e] != 3u) continue;
      const UINT *w = &words[e * (AGX_TRAV_OBS_ENTRY / 4u)];
      const UINT v[7] = {k.Seq[e], w[0], w[1], w[2], w[3], w[4], w[5]};
      AdmissionUmdDiagnostic("measure-d3d12-trav-observe", S_OK, v, 7);
    }
    k.State = 0u;
    k.Used = 0u;
  }
}

static AgxTravObs *trav_observe_state(AGX_D3D12_OWNER *owner) {
  if (!owner->TravObs) {
    owner->TravObs = static_cast<AgxTravObs *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AgxTravObs)));
    if (owner->TravObs) owner->TravObs->Pending = -1;
  }
  return owner->TravObs;
}

/* the observed words per profile: UAV slot and byte offset of (flags, counter, second counter) */
static void trav_observe_words(const UINT *cb, UINT slot[3], unsigned long long off[3]) {
  if (g_shader_replace_profile == AGX_GATE_PROFILE_K49) {
    slot[0] = slot[1] = slot[2] = 4u;
    off[0] = 4ull * cb[12];
    off[1] = off[2] = 4ull * cb[12] + 220ull;
  } else {
    slot[0] = slot[1] = AGX_TRAV_SLOT_FLAGS;
    slot[2] = AGX_TRAV_SLOT_LEAFCTR;
    off[0] = 4ull * cb[5];
    off[1] = 4ull * cb[5] + 124ull;
    off[2] = 4ull * cb[5] + 32ull;
  }
}
static UINT trav_observe_param_words(void) {
  return g_shader_replace_profile == AGX_GATE_PROFILE_K49 ? AGX_K48_GATE_PARAM_WORDS : AGX_TRAV_GATE_PARAM_WORDS;
}

/* copy the three observed words of this launch to entry e of chunk k at byte offset half (0 before, 12 after) */
static bool trav_observe_copy(AGX_D3D12_OWNER *owner, AgxTravObsChunk &k, UINT e, UINT half,
                              const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS], const UINT *cb) {
  const unsigned long long dst = 1ull * e * AGX_TRAV_OBS_ENTRY + half;
  UINT slot[3];
  unsigned long long words[3];
  trav_observe_words(cb, slot, words);
  const AGX_D3D12_UAV *src[3] = {&uavs[slot[0]], &uavs[slot[1]], &uavs[slot[2]]};
  for (UINT i = 0; i < 3u; ++i)
    if (FAILED(AgxD3d12OwnerCopy(owner, &k.Buf, dst + 4u * i, src[i]->Buffer, src[i]->Offset + words[i], 4u)))
      return false;
  return true;
}

extern "C" void AgxD3d12OwnerTravObserve(AGX_D3D12_OWNER *owner, unsigned phase, unsigned seq,
                                         const AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS],
                                         const AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS]) {
  OwnerLock lock(owner);
  if (!owner) return;
  AgxTravObs *o = trav_observe_state(owner);
  if (!o) return;
  trav_observe_poll(owner, o);
  UINT cb[AGX_K48_GATE_PARAM_WORDS] = {};
  const UINT words = trav_observe_param_words();
  if (phase == 1u) { /* the after copy of the launch phase 0 started */
    if (o->Pending < 0) return;
    AgxTravObsChunk &k = o->C[o->PendingChunk];
    const UINT e = static_cast<UINT>(o->Pending);
    o->Pending = -1;
    if (k.Seq[e] != seq || !k48_gate_params(cbvs[AGX_K48_GATE_PARAMS], cb, words) || !trav_observe_copy(owner, k, e, 12u, uavs, cb)) {
      trav_observe_drop(o, seq, 4u);
    } else {
      k.Valid[e] |= 2u;
    }
    if (k.Used == AGX_TRAV_OBS_CHUNK) k.State = 2u;
    return;
  }
  if (!k48_gate_params(cbvs[AGX_K48_GATE_PARAMS], cb, words)) { trav_observe_drop(o, seq, 2u); return; }
  {
    UINT slot[3];
    unsigned long long off[3];
    trav_observe_words(cb, slot, off);
    for (UINT i = 0; i < 3u; ++i)
      if (off[i] + 4ull > trav_guard_bytes(uavs[slot[i]]) || off[i] + 4ull > 0xffffffffull) {
        trav_observe_drop(o, seq, 3u);
        return;
      }
  }
  AgxTravObsChunk *k = &o->C[o->Cur];
  if (k->State == 1u && k->Used == AGX_TRAV_OBS_CHUNK) k->State = 2u;
  if (k->State == 2u) { /* move to the next chunk; it must be free */
    o->Cur = (o->Cur + 1u) % AGX_TRAV_OBS_CHUNKS;
    k = &o->C[o->Cur];
  }
  if (k->State == 2u) { trav_observe_drop(o, seq, 1u); return; }
  if (!k->Buf.Resource && !k48_gate_buffer(owner, 1ull * AGX_TRAV_OBS_CHUNK * AGX_TRAV_OBS_ENTRY, &k->Buf)) {
    trav_observe_drop(o, seq, 1u);
    return;
  }
  k->State = 1u;
  const UINT e = k->Used++;
  k->Seq[e] = seq;
  k->Valid[e] = 0u;
  if (!trav_observe_copy(owner, *k, e, 0u, uavs, cb)) {
    trav_observe_drop(o, seq, 4u);
    if (k->Used == AGX_TRAV_OBS_CHUNK) k->State = 2u;
    return;
  }
  k->Valid[e] = 1u;
  o->Pending = static_cast<int>(e);
  o->PendingChunk = o->Cur;
}

static void trav_observe_destroy(AGX_D3D12_OWNER *owner) {
  if (!owner->TravObs) return;
  for (UINT c = 0; c < AGX_TRAV_OBS_CHUNKS; ++c)
    if (owner->TravObs->C[c].Buf.Resource) AgxD3d12OwnerDestroyBuffer(owner, &owner->TravObs->C[c].Buf);
  HeapFree(GetProcessHeap(), 0, owner->TravObs);
  owner->TravObs = NULL;
}

#endif
