# GPUVA v5 batched leaf mapping + pool-window range list (design, 2026-11-25)

Status: design only (architect order 2026-11-25 after EXP2913). No package and no m1n1 image until a GATE is
scheduled. Joint ABI with the m1n1 line: the broker side is theirs, the KMD client side is the GPU line's.

## Sources inspected
- KMD at e783c48bb (accepted 30.0.2883.0):
  - `shared/include/apple_agx_gpuva_broker_v5.h` (request 128 B, response 64 B, mailbox 16 KiB, response at +0x80,
    commands up to NEGOTIATE_LIVE, caps SYSMEM / LIVE_ADDITIVE / PRIVATE_CACHED);
  - `shared/src/apple_agx_gpuva_broker_v5_client.c` (one doorbell per call with a mailbox);
  - `shared/src/apple_agx_gpuva_g3_graph.c` (map_leaf: REGISTER_(SHARED_)BACKING when the page has no grant, then
    UPDATE_LEAF; unmap: UPDATE_LEAF clear, then REVOKE_BACKING when unused);
  - `render-admission/src/gpuva_g3_paging_windows.c` (DXGK_OPERATION_UPDATE_PAGE_TABLE: one call per 16 KiB group,
    KMD-side rollback of the groups already published when one is refused);
  - `render-admission/src/gpuva_g3_windows.c` (mailbox attach, Wom1G3Mailbox);
  - `render-admission/src/pool_windows.c` and `shared/include/apple_agx_pool_window_abi.h` (MAP_APPEND / MAP_AT /
    UNMAP_RANGE, 5 trapped accesses per command, one physically contiguous run per command).
- m1n1 at 81c450e2 (standing image 68993d14, flags in contract-v2b/matrix.txt: no AGX_GPUVA_MAP_NO_TLBI):
  - `src/hv_agx_gpuva_v5.c` (check(), register_backing, update_leaf, publish_entry, revoke_backing, flush_tlb);
  - `src/hv_agx_gpuva_v5_mmio.c` (doorbell dispatcher; one memcpy snapshot of the request; commands accepted only up
    to ATTACH_MAILBOX);
  - `src/hv_agx_retained_platform.c` (ops: `gpuva_sync` = `dsb oshst`; `gpuva_invalidate` = `TLBI ASIDE1OS` for the
    slot's ASID);
  - `src/hv_agx_power_mmio.c` (all broker classes on the one 4 KiB IPA page 0x300000000; v5 at 0x700, pool at 0xe00).
- Records:
  - EXP2913-el2: EL2DABT and BROKERLOCK per 10 s window;
  - EXP2906-trace0: `Wom1G3PagingProfile` before and after one GravityMark FULL run (warm-up, same base and
    configuration).

## Measured contract (one GravityMark FULL run, EXP2906 wu, QPC 24 MHz)
- **DXGK UPDATE_PAGE_TABLE:** 4134 operations, 3 635 037 PTEs of 4 KiB (about 908k 16 KiB groups, about 220 per
  operation). KMD time 4.02 s in total, 0.97 ms mean, 75.8 ms max.
- **FLUSH_TLB:** 3659 operations, 3 ms in total; none of them reaches the broker.
- **v5 broker calls (about 835k):**

  | Command | Calls |
  |---|---|
  | UPDATE_LEAF | 417 916 |
  | REVOKE_BACKING | 203 644 |
  | REGISTER_SHARED_BACKING | 195 080 |
  | REGISTER_BACKING | 13 444 |
  | JOB_BEGIN / JOB_END | 2236 each |
  | LEASE / RELEASE | 305 each |
  | REGISTER_TABLE / UPDATE_PARENT | 115 / 240 |

  Client time 2.39 s in total, i.e. 60 % of the UpdatePageTable time.
- **EL2 side (EXP2913):** 2.6 us per v5 exit. The v5 lock is held 2.4 us per call (BROKERLOCK `h` per count). The
  bursts are at GravityMark start and exit; in steady state v5 is 0-896 per 10 s.
- **Per published leaf, m1n1 does:**
  - check() at entry (prefix, slot 0, every occupied slot read back);
  - the full validation;
  - one `dsb oshst`;
  - one `TLBI ASIDE1OS` per occupied slot of the owner, also for an invalid->valid store, because the standing build
    lacks MAP_NO_TLBI;
  - check() again.

  A broadcast TLBI is a DVM operation that every core in the inner-shareable domain must complete.

## WINDOWS CONTRACT
- WDDM 2.0 GpuMmu. `DxgkDdiBuildPagingBuffer` with `DXGK_OPERATION_UPDATE_PAGE_TABLE` updates
  `NumPageTableEntries` consecutive entries of ONE page table (`PageTableAddress`, `StartIndex`,
  `pPageTableEntries`, `Flags.Repeat` / `InitialUpdate`).
- VidMm issues `DXGK_OPERATION_FLUSH_TLB` (RootPageTableAddress, VA range) when translations it changed must stop
  being used. An update need not invalidate by itself as long as the paging operation completes in order and FLUSH_TLB
  is honoured before VidMm reuses the memory.
- Paging operations run serialized on the paging node, in submission order. A paging operation may not fail at
  FLUSH_TLB (the source already says so: "BUSY and FLUSH_TLB may not fail").
- The KMD may implement an UpdatePageTable operation with any number of hardware or hypervisor calls.

## AGX CONTRACT
- UAT pages are 16 KiB; a level-2 table has 2048 leaves. Descriptors are produced by
  `AppleAgxUatEncodePageDescriptor` (GpuSharedReadOnly / ReadWrite); attributes are per leaf.
- The GPU walks the tables from memory and caches translations per ASID (slot). An invalid entry is not cached, so
  invalid->valid needs only the store ordering. This is Asahi's UAT semantics, recorded by EXP2261's MAP_NO_TLBI.
  Changing or removing a valid entry needs the owner's ASIDs invalidated before the page may be given to anyone else.
- Asahi (drm/asahi) and macOS: the kernel owns the tables. A map is PTE stores in memory plus one invalidate per range
  or flush, with no per-page call into a privileged layer.
- Here the security boundary stays in m1n1: the guest never writes UAT tables. Every descriptor is built and stored
  by the broker from a guest IPA the broker translates and checks itself.

## TRANSLATION
One DXGK UpdatePageTable operation becomes one (or a few, by capacity) broker batch for its table:
- `AGX_GPUVA_V5_MAP_LEAVES`: N leaves of one level-2 table, the backing grant implied.
- `AGX_GPUVA_V5_UNMAP_LEAVES`: N leaves cleared, each grant revoked once no leaf of that owner maps the page.

Each batch is all or nothing, so the KMD's group-by-group rollback goes away. TLB invalidation happens once per batch,
only when the batch changes or removes a valid entry, and always before any grant is dropped. The KMD's FLUSH_TLB
handling stays as it is: the broker keeps the TLB correct inside each batch, so FLUSH_TLB never has to carry a broker
call.

### ABI (proposal, joint)
Envelope unchanged: `AGX_GPUVA_V5_REQUEST` (Version 6, 128 B) in the mailbox page at +0, response at +0x80. New in
the envelope:
- `Command = AGX_GPUVA_V5_MAP_LEAVES` (20, after NEGOTIATE_LIVE = 19) or `AGX_GPUVA_V5_UNMAP_LEAVES` (21);
- `TableIpa` = the level-2 table;
- `Index` = the entry count N;
- `Flags` = 0;
- `AuxIpa` = 0 (the entries are in the same mailbox page);
- `Token` = the byte offset of the entry array in the mailbox page (0x100, fixed for this ABI);
- `Reserved` stays zero.

Entry array at mailbox + 0x100, 32 B per entry:

    typedef struct _AGX_GPUVA_V5_LEAF_ENTRY {
        unsigned long long Ipa;                  /* 16 KiB aligned base of the 4 x 4 KiB parts; 0 = clear (UNMAP) */
        unsigned long long AllocationGeneration; /* the grant generation (shared, private or local rules as today) */
        unsigned int Index;                      /* leaf index in TableIpa, < 2048 */
        unsigned int Flags;                      /* bit0 writable, bit1 shared grant, bit2 local, bit4 private-cached
                                                    (only with CAP_PRIVATE_CACHED); others zero */
        unsigned long long Reserved;             /* zero */
    } AGX_GPUVA_V5_LEAF_ENTRY;

- Capacity: (0x4000 - 0x100) / 32 = 504 entries per call. The broker also enforces a lower `MaxEntries` that it
  advertises, so the v5 lock hold stays bounded (see the lock note below).
- Response: `Status` = OK or the first refusal (the existing enum). `Flags` = the index in the array of the first
  refused entry (0xffffffff when none). `Reserved[0]` = entries applied, which is 0 or N because the batch is
  atomic. `Reserved[1]` = 1 when a TLB invalidate was issued.
- Discovery: `QUERY_CAPS` sets `AGX_GPUVA_V5_CAP_LEAF_BATCH = 8` and returns MaxEntries in `Reserved[2]`. The
  extension ABI number stays in Reserved[1] as today.

### Fall-back with an old m1n1
- The standing dispatcher (81c450e2) accepts commands only up to ATTACH_MAILBOX. QUERY_CAPS, MAP_LEAVES and
  UNMAP_LEAVES therefore come back with Status 1 and do nothing, so an old broker advertises no capability.
- The KMD uses the batch path only when CAP_LEAF_BATCH is set and a mailbox is attached. Otherwise it keeps today's
  per-leaf path unchanged. The two paths are behaviourally equivalent.
- A KMD switch `Wom1GpuvaLeafBatch` (default 1 = use when advertised, 0 = force per-leaf) gives the GATE its A/B
  without a second package.
- A new m1n1 with an old KMD: the old KMD never sends the new commands. Nothing changes.

### What the broker must validate (per batch, then per entry, before any store)
1. **Snapshot.** Copy the header and the N entries out of the guest page into EL2 memory before looking at any of
   them (TOCTOU: the guest may rewrite the page during the call). Require N in [1, MaxEntries] and
   Token == 0x100.
2. **Envelope, as today.** Version, Bytes, a sequence greater than the last one, epoch, check() once, owner process
   and generation (STALE), TableIpa a live level-2 table of that owner (table_index), and no job in flight for the
   owner (BUSY, as in publish_entry).
3. **Per entry:**
   - Index < 2048, and no index twice in one batch (INVALID).
   - MAP: Ipa 16 KiB aligned; translate_page succeeds, PA < 2^40, PA is not the mailbox page and not a live table
     (OWNERSHIP).
   - The grant rules of register_backing exactly:
     - local reserve: generation == local_base, PA == IPA, shared;
     - private_local: not shared, PA == IPA;
     - shared join: only another owner's exact shared identity and generation.
   - Capacity is counted for the whole batch first (CAPACITY), so no partial grant table is left behind.
   - The descriptor comes only from AppleAgxUatEncodePageDescriptor with the writable bit; PRIVATE_CACHED only with
     the capability.
   - The existing entry must decode to a descriptor this owner may replace (the `before` checks of update_leaf).
   - UNMAP: the existing entry belongs to this owner (OWNERSHIP otherwise); Ipa == 0 in the entry.
4. **Apply:**
   - store every descriptor, then one `dsb oshst`;
   - if any entry changed or removed a valid descriptor: `TLBI ASIDE1OS` once per occupied slot of the owner, then
     `dsb osh`;
   - then the leaf references, the grants made and the grants dropped (UNMAP revokes a grant only when its leaf_refs
     reach 0 after the batch);
   - then check() once, and map_generation += 1.

   A TLB failure rolls back the stores (as publish_entry does today) and taints on a second failure. An unrecoverable
   failure taints the broker, as today.
5. **Lock note:** the whole batch runs under the bhl -> v5_lock order. Hold time is about N x (validation + store).
   The broker advertises MaxEntries so a batch stays at about 100 us or less (measure it with the existing
   BROKERLOCK-LONG ring; the guess is 128-256 entries at about 0.4 us each). Other CPUs' trapped exits wait on bhl
   meanwhile.

### Pool window range list
- Today: one MAP_AT / UNMAP_RANGE per physically contiguous run, 5 trapped accesses each. UNMAP_RANGE invalidates the
  stage-2 TLBs per call. EXP2913 start/exit windows: pool 100k / 65k / 222k accesses per 10 s.
- Proposal: `AGX_POOL_WINDOW_CMD_MAP_LIST = 5` and `AGX_POOL_WINDOW_CMD_UNMAP_LIST = 6`, advertised by
  `AGX_POOL_WINDOW_STATUS_LIST = 8`. The version stays 1 (an extension, like STATUS_RANGES).
  - SOURCE_IPA = a guest page holding up to 1023 triples {window_offset, source_ipa, bytes} (u64 each, 16 B header
    with a count).
  - The broker snapshots the list and validates every triple with today's MAP_AT / UNMAP_RANGE rules:
    - alignment;
    - window bounds;
    - plain guest RAM;
    - no duplicates, inside the list or against the window;
    - Busy if the GPU broker holds a backing.

    It applies all or nothing and issues ONE stage-2 TLB invalidate per UNMAP_LIST.
  - RESULT = the first failing triple's result and index.
  - The list page is a KMD-owned contiguous page (like the v5 mailbox; the broker refuses a page that is a table, a
    backing or the window).
- Old m1n1: STATUS_LIST absent, so the KMD uses today's per-run commands.

## Expected effect (estimate, to be measured)
- **Calls per GravityMark FULL run.** Today about 835k v5 calls plus about 40k pool commands (about 200k accesses).
  With batching:
  - about 4134 UpdatePageTable operations x 1-2 batches (220 groups mean, MaxEntries 128-256);
  - plus about 6k other v5 calls (JOB, LEASE, TABLE, PARENT);
  - total about 10-15k v5 calls;
  - pool: one list per placement, an estimated few hundred.
  - Reduction: about 60-80x.
- **Time per run.** v5 client time today 2.39 s (start + exit). With batching: about 15k calls x about 3 us plus
  about 0.42M leaf entries x about 0.4 us, about 0.2 s. Saved: about 2.2 s of guest-visible paging time (the KMD
  UpdatePageTable total goes from 4.0 s to about 1.8 s), most of it at GravityMark start and exit. About 800k DVM TLBI
  broadcasts per run are also no longer issued. The remaining KMD time per operation (graph bookkeeping) is a separate
  item.
- **Score.** The scored part of a GravityMark run has v5 at about 12/s, so no score change is expected from this item.
  It shortens application start and exit and resource creation, and it bounds the cost of residency churn.

## Where residency churn would hit it in steady state
- Under memory pressure VidMm evicts and restores allocations (budget changes, MakeResident / Evict,
  over-commitment). Every restore is UpdatePageTable over the allocation's pages: today 2-4 broker calls plus a
  broadcast TLBI per 16 KiB, inside the frame.
- Sources of such pressure: FHD or larger GravityMark settings, a working set above the local budget, DWM plus the
  application, and the EXP2329 Windows Update case. The per-frame cost would then scale with the evicted bytes:
  64 MiB re-mapped in a frame = 4096 leaves, about 10 ms today versus well under 1 ms batched.
- The next kit that runs GravityMark anyway reads `Wom1G3PagingProfile` once about 30 s into the run (an extra kmd
  snapshot). That separates first-map at start from churn during the run.

## WHAT IS STILL UNKNOWN
- The split of the 2.4 us v5 lock hold per call into check(), validation, `dsb`, and TLBI with DVM completion. Only a
  broker-side per-phase counter in the BROKERLOCK line gives it; it decides MaxEntries.
- The first-map vs churn share of the 195k registrations (the 30 s snapshot above).
- Whether VidMm's UpdatePageTable spans in other workloads (D3D12 heaps, sparse resources) are as long as
  GravityMark's, about 220 groups.
- The macOS kext's exact invalidation granularity (kext reverse engineering is allowed; not needed for the ABI).
- Whether MAP_NO_TLBI (invalid->valid without TLBI) is hardware-clean on J313 in a full GravityMark run. EXP2261
  recorded the semantics; the batch keeps the TLBI whenever a valid entry changes, so this is an optimisation inside
  the batch, not a requirement.

## Smallest falsifiable checkpoint
- **Host tests (both lines):**
  - the m1n1 broker unit tests (hv_agx_gpuva_v5 host build) for MAP_LEAVES / UNMAP_LEAVES;
  - the KMD graph against a fake broker with the same rules;
  - RED cases: duplicate index, mid-batch ownership refusal leaves no store and no grant, capacity over the batch,
    jobs in flight -> BUSY, TOCTOU (page rewritten after the snapshot has no effect), old broker -> per-leaf path,
    valid->changed issues exactly one invalidate per slot, invalid->valid issues none (if adopted).
- **Hardware:** one GATE boot with the new m1n1 + KMD, `Wom1GpuvaLeafBatch` 1 vs 0 in one kit.
  - Expected: v5 calls per run about 835k -> about 15k, `Wom1G3PagingProfile` UpdatePageTable total 4.0 s ->
    about 2 s, EL2DABT on 0x300000000 at GravityMark start/exit about 400k -> a few thousand per window, FULL score
    unchanged within the GATE spread.
  - Recovery: the switch at 0, or the standing m1n1 (old broker -> per-leaf path).

## Rev 2 (2026-11-25): ABI as implemented on the KMD side (branch gpu/gpuva-leaf-batch)
The KMD client and graph implement the following against the draft. The broker side (m1n1) is not written yet; the
items marked [m1n1?] wait for the m1n1 line's answer.

- **Constants** (`shared/include/apple_agx_gpuva_broker_v5.h`, the header m1n1 includes):
  - commands `AGX_GPUVA_V5_MAP_LEAVES` (20) and `AGX_GPUVA_V5_UNMAP_LEAVES` (21), appended after NEGOTIATE_LIVE;
  - `AGX_GPUVA_V5_CAP_LEAF_BATCH` = 8;
  - `AGX_GPUVA_V5_LEAF_BATCH_OFFSET` = 0x100;
  - `AGX_GPUVA_V5_LEAF_BATCH_CAPACITY` = 504.
- **MaxEntries** travels in the QUERY_CAPS response **Token**, not Reserved[2]: the response has only Reserved[0..1],
  and Reserved[1] is already the extension ABI number. [m1n1?]
- **Entry (32 B):** `{u64 Ipa; u64 AllocationGeneration; u32 Index; u32 Flags; u64 PreviousGeneration}`.
  Flags:
  - WRITABLE 1;
  - SHARED 2;
  - REGISTER 4: grant the page first. The KMD says explicitly which pages are new grants, as it does today; the
    broker does not infer them;
  - REVOKE_PREVIOUS 8: after the stores and the TLBI, revoke the grant of the page this leaf mapped before, with
    PreviousGeneration;
  - PRIVATE_CACHED 0x10.

  Explicit REGISTER and REVOKE flags replace "implied registration". They keep the KMD's retained-local-grant policy
  (EXP1125: unreferenced local grants stay registered) in the KMD, where it lives today.
- **Batch response:**
  - Flags stays 0: non-zero Flags means an uncertain broker state, as for every command;
  - Status 0 = all N applied, with Reserved[0] == N;
  - Status != 0 = nothing applied, with Reserved[0] == 0 and Reserved[1] = the first refused index;
  - Token = 1 if a TLBI was issued.

  The client treats any other combination as no answer, and the graph becomes Uncertain.
- **KMD behaviour:**
  - The batch path runs only with `Wom1GpuvaLeafBatch` = 1 (exact), a mailbox, and CAP_LEAF_BATCH with
    1 <= MaxEntries <= 504. With the switch absent, no QUERY_CAPS is sent.
  - A refused batch is undone in the graph, and the same leaves then go through the unchanged per-leaf path. That path
    reports the refusal with today's handling (an unavailable system grant becomes a clear).
  - Without `APPLE_AGX_NATIVE_STAGING` only (that build keeps the per-leaf loop).
- **Batches split** at a change between map and unmap, and when one page would be touched twice in one batch (a swap,
  or a page left and re-mapped). The split avoids planning a revoke the broker must refuse with BUSY. [m1n1?] One
  command with Ipa = 0 as clear would remove the map/unmap split: a mixed sequence went from 1075 per-leaf calls to
  128 batches (16 entries each) because of it. A uniform table span (VidMm's usual case) is 1 call: 256 leaves map +
  unmap = 2 calls instead of 1024.
- **Host test** `tests/apple_agx_gpuva_g3_leaf_batch_test.c` (from `tests/test_gpuva_g3_contract.py`):
  - a model broker with the per-entry validation table;
  - batched vs per-leaf give identical broker state and identical graph state over local, system and private kinds,
    with and without a shared local generation, and MaxEntries 1/16/256;
  - refusal is atomic;
  - old broker, forced switch, job in flight, no mailbox and out-of-range MaxEntries all stay per-leaf;
  - a success that reports a short count makes the graph Uncertain;
  - the wire layout is checked;
  - 9 source mutations of the batch path are each caught (revoke flag, revoke bookkeeping, undo on refusal, both
    splits, retention, the applied-count check, the shared flag, the mapping generation).

### Rev 2b: m1n1 line's answers (2026-11-25), adopted
- Command numbers 20/21 and cap bit 8 are free. The batch build raises the dispatcher bound to the highest
  implemented command, not to a fixed 21.
- **TLBI:** one invalidate per batch, always, including an invalid->valid-only batch. Skipping it is EXP2261's
  separate variable (MAP_NO_TLBI), not part of batching. The KMD model broker in the host test does the same.
- **Snapshot:** the snapshot of the N entries goes into a static per-broker EL2 buffer held under v5_lock, not the EL2
  stack. Validate every entry with no side effects, then apply; only sync and invalidate can fail after validation,
  and they taint as today.
- **One owner per batch:** TableIpa implies it. check() runs once per batch.
- **Hold time per batch:** reported through BROKERLOCK; the response has no Reserved[3]. MaxEntries is fixed from the
  m1n1 line's instr-v5 spans (check, translate, sync, invalidate), which they asked the architect to schedule.
  Until then, size MaxEntries conservatively for <= 100 us, or less on CPU0, which carries the HV tick.
- **Pool lists:** 1023 triples x 24 B in one 16 KiB page, with the same snapshot rule.
