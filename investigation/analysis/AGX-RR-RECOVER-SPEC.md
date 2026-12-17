# AGX_RR_RECOVER: retained-root broker op for a cold GFX power cycle (m1n1 handover spec)

Date 2026-11-27 (UTC). Specification only: no code, no hardware.

Base trees:
- m1n1 at **bf9b7b8f** (bench source, branch `el2/levers`), prefix `M/`.
- AppleAgx standing c96dd5862: `K/` = `drivers/apple-agx/render-admission/`, `S/` = `drivers/apple-agx/shared/`.

Labels: **R** = read (file:line), **I** = inferred, **U** = unknown. Context: stage 4 / W5 of `TDR-RECOVERY-WORKLIST.md`, design `investigation/analysis/TDR-FIRMWARE-RESTART-RECOVERY.md` §4.4 and §9.2.

## 1. Purpose and contract

When the GFX firmware neither retires a job nor acknowledges the host halt, or a warm ASC restart fails to boot, the KMD needs the SGX block and the GFX ASC silent and in a known state before it may complete the job's fences and release memory (Windows W4 rule in the design note). Today the broker cannot provide that:
- OFF is refused while the retained root is Prepared/Active (R `M/src/hv_agx_power_mmio.c:1111-1116`; `M/src/hv_agx_retained_platform.c:604-607`), and with DWM alive the root is always Active;
- a FAILED power state has no exit (R `M/src/hv_agx_power_broker.c:37-86`: ON needs OFF, OFF needs ON).

**Contract.** `AGX_RR_RECOVER` power-cycles the GFX power domain, SGX and GFX ASC, while the ASC CPU is stopped. It keeps everything the broker owns that is independent of the firmware:
- the retained root stays Prepared+Active with the same epoch;
- slot 0 / TTBR1 prefix are unchanged;
- every GPUVA v5 process, table, backing and slot lease stays valid under the same epoch.

It changes nothing else. It is the only path out of the power FAILED latch. It never starts the ASC CPU: the KMD boots the firmware afterwards, warm-publish path, without PREPARE/ACTIVATE (design note §9.1 U9).

## 2. Facts the implementation relies on

| # | Fact | Evidence |
|---|---|---|
| F1 | Without `HV_AGX_REAL_OFF`, the broker's OFF writes nothing: `/arm-io/sgx` and `/arm-io/gfx-asc` resolve to virtual clock-gates, so `pmgr_adt_power_disable` is a no-op | R commit 90f2878f message; `M/src/hv_agx_power_platform.c:177-178` |
| F2 | With `HV_AGX_REAL_OFF=1` (`M/Makefile:244-247`), the last user's OFF gates the real GFX device. It refuses while ASC CPU_CONTROL RUN (bit 4) is set, leaving the domain ACTIVE and returning false, so the broker goes FAILED. A gate timeout writes the boot word back and fails | R `M/src/pmgr_ps_unused.c:206-260`; `M/src/pmgr_ps_unused.h:96-105` |
| F3 | ON with `HV_AGX_PWRON_BLOCK` writes the macOS SGX power-on block after every SGX power-on | R `M/src/hv_agx_power_platform.c:133-146`; `M/Makefile:212-215` |
| F4 | The slot table / TTBAT `HV_AGX_G2_GPU_BASE` = 0x9fffb8000 (16 KiB) is a stage-2-hooked guest-RAM page. A power cycle does not clear it (I: DRAM address); the existing post-check compares slot 0 after every RR op | R `M/src/hv_agx_g2.generated.h:12-13`; `M/src/hv_agx_retained_platform.c:456-462` |
| F5 | RR ops run with broker_lock then v5_lock (class RR, `BROKER_LOCKS_SHARED`) | R `M/src/hv_agx_power_mmio.c:1068-1073`; lock order `:42-75` |
| F6 | The v5 class reads `broker.state` without broker_lock, on the invariant "the state it can observe while doing work is constantly ON" | R `M/src/hv_agx_power_mmio.c:62-66, 1076-1080` |
| F7 | The RR doorbell accepts `Command` in [PREPARE, QUERY_TABLE_HASH] only; anything else gets Status `AGX_RR_STATUS_REQUEST` (0x100) | R `M/src/hv_agx_retained_mmio.c:15-28` |
| F8 | ASC CPU_CONTROL = asc_base + 0x44, RUN = bit 4; `cpu_stopped()` exists | R `M/src/asc.c:10-11`; `M/src/hv_agx_retained_platform.c:341-344` |
| F9 | GPUVA v5 slots carry `occupied` and `jobs` | R `M/src/hv_agx_gpuva_v5.h:71-74` |
| F10 | The KMD sends RR requests through `AgxRrExchange` (Version = `AGX_RR_ABI_VERSION`); success = Receipt match && Status 0 | R `S/include/apple_agx_retained_root_client.h:10-29`; `K/src/backend_platform_windows.c` AdmissionRetainedExchange |
| F11 | The shared ABI header lives in the AppleAgx tree and is compiled into both sides | R `S/include/apple_agx_retained_root_abi.h:1-52`; m1n1 includes `../../drivers/apple-agx/shared/include/...` (`M/src/hv_agx_retained_platform.c:16`) |

## 3. ABI (`S/include/apple_agx_retained_root_abi.h`)

- `#define AGX_RR_RECOVER 10u`, the next number after `AGX_RR_QUERY_TABLE_HASH 9u`.
- **Keep `AGX_RR_ABI_VERSION 4u`.** A bump would make an old/new KMD-m1n1 pair refuse every RR request, since the doorbell checks Version equality. Discovery is by refusal instead:
  - an old m1n1 answers command 10 with Status 0x100 (F7);
  - the KMD treats that as "RECOVER unsupported".
- New response flag: `#define AGX_RR_FLAG_POWER_ON 8u` (broker state == ON after the op). It is reported on every RR response, which is harmless for old KMDs that mask flags.
- New status value, appended to `enum hv_agx_retained_result` (`M/src/hv_agx_retained_root.h:17-23`): `HV_AGX_RETAINED_POWER = 7` (power step failed). Also add a KMD-side mirror `#define AGX_RR_STATUS_POWER 7u` and `#define AGX_RR_STATUS_UNSUPPORTED 8u` (built without real gating).

Request (`AGX_RR_REQUEST`):

| Field | Value |
|---|---|
| Version / Bytes / Reserved / Sequence | as today (AgxRrExchange) |
| Command | 10 |
| Epoch | the current root epoch (non-zero, == root_owner.Epoch) |
| Va | flags: bit 0 `AGX_RR_RECOVER_FROM_FAILED` (the caller knows the power state is FAILED and accepts the cycle from there); all other bits 0 |
| Ipa, Length, Handle | 0 |

Response (`AGX_RR_RESPONSE`), all existing fields keep their meaning:

| Field | Meaning for RECOVER |
|---|---|
| Status | OK / STATE (precondition) / POWER (step failed) / TAINTED (post-check) / UNSUPPORTED / 0x100 (old m1n1) |
| Flags | PREPARED, ACTIVE, PREFIX_UNCHANGED, POWER_ON |
| Epoch, Root, Ttbr0, SystemVa, SystemBytes | as for every RR op (`M/src/hv_agx_retained_platform.c:456-466`) |
| Count | power broker state after the op (`enum hv_agx_power_state`) |
| Pa | step report: bits 0-7 the last step reached (§5 numbering), bits 8-15 the failing step (0 = none), bits 16-31 the precondition bit that refused (§4), bits 32-63 the real PS word read after the last gate/ungate (low 32 bits) |
| Handle | RECOVER success counter for this boot |

## 4. Preconditions

Checked in this order under both locks, before any write. A failure returns Status STATE (UNSUPPORTED for P0), sets the bit in `Pa[16:31]`, and changes nothing.

| Bit | Check |
|---|---|
| P0 (1<<0) | the build has `HV_AGX_REAL_OFF`. Otherwise UNSUPPORTED: a cycle would be a no-op (F1) and must not be reported as done |
| P1 (1<<1) | `root_base` set; Va has only bit 0; Ipa/Length/Handle == 0; Epoch == root_owner.Epoch |
| P2 (1<<2) | root_owner.Prepared && Active && !Tainted, and slot 0 equals {Ttbr0Pa\|1, root_base\|1} (same test as `:456-462`) |
| P3 (1<<3) | `cpu_stopped()` (RUN = 0) |
| P4 (1<<4) | GPUVA v5: `active`, not `tainted`, every slot 1..63 has `jobs == 0`. Leases (`occupied`) are allowed and kept; the KMD has ended the jobs with JOB_END/RELEASE (design note §9.1 U4) |
| P5 (1<<5) | power broker state == ON, or == FAILED with Va bit 0 set; never a transition state |

## 5. Sequence

All steps run inside the RR handler with broker_lock and v5_lock held. Implement the power steps in `M/src/hv_agx_power_mmio.c`, the owner of the static `broker`, through a hook passed into `hv_agx_retained_platform_mmio()` (§8).

| Step | Action |
|---|---|
| 1 | Snapshot: slot 0 words, `root_owner.PrivatePrefix`, epoch, `gpuva_v5.epoch`, count of live processes/tables/backings, occupied slots, broker state |
| 2 | `broker.state = DISABLING_SGX`; `ops.sgx_off` (PS AUTO cleared first if built, `M/src/hv_agx_power_platform.c:62-75, 194-199`). From FAILED, mark both users as held first so the release path counts correctly (`pmgr_agx_real_acquired` for both, F2) |
| 3 | `broker.state = DISABLING_ASC`; `ops.asc_off`. This is the last user, so the real GFX device is gated with the table's bounded poll (F2) |
| 4 | Verify gated: read every real PS register behind the AGX nodes (helper `pmgr_agx_real_words()`, new, read-only); require actual == PWRGATE (0) |
| 5 | `broker.state = ENABLING_ASC`; `ops.asc_on` |
| 6 | `broker.state = ENABLING_SGX`; `ops.sgx_on` (writes the PWRON block if built, F3) |
| 7 | Verify active: actual == target == ACTIVE (0xf) on every real PS register |
| 8 | `broker.state = ON`; `broker.receipt_sequence` is not touched (the power window keeps its own sequence) |
| 9 | Post-checks (§6) |
| 10 | Log one flushed line: `HV: AGX RR RECOVER seq= status= steps= ps_off= ps_on= slot0_ok= prefix_ok= epoch= ms=` |

Time bound (I): the table poll per gate/ungate (`psu_soc.poll_us`) times two, plus the ops. Target ≤ 50 ms. Report the hold in the existing broker_lock statistics; an over-bound hold is a test failure, not a silent pass.

## 6. Postconditions and post-checks

Every check must hold for Status OK:
- C1: broker state ON; real PS words ACTIVE (step 7).
- C2: slot 0 words equal the snapshot, and equal {Ttbr0Pa|1, root_base|1}. On mismatch, set root Tainted and return Status TAINTED: the existing rule, unrecoverable in this boot (R `:456-462`).
- C3: `hv_agx_retained_prefix_unchanged(&root_owner)` true, so flag PREFIX_UNCHANGED is set.
- C4: root_owner.Prepared && Active, epoch unchanged; `gpuva_v5.epoch` unchanged, so no GPUVA record goes STALE (`M/src/hv_agx_gpuva_v5.c:214`).
- C5: `hv_agx_gpuva_v5_verify(&gpuva_v5) != TAINTED`; live process/table/backing counts and occupied slots equal the snapshot.
- C6: CPU still stopped (RUN = 0). RECOVER never starts the ASC.

## 7. Error and latch exits

| Case | Result |
|---|---|
| Precondition | Status STATE/UNSUPPORTED; no write; broker state unchanged |
| A step 2-7 op returns false, or a verify fails | `broker.state = FAILED`; Status POWER; Pa names the step. The root stays Prepared+Active (no root write happened). The FAILED latch persists |
| Post-check C2 | root Tainted, Status TAINTED (existing semantics) |
| Post-check C3-C5 failure | Status TAINTED. Same treatment: the broker cannot prove the firmware-independent state survived |
| FAILED latch exit | only a later RECOVER with Va bit 0 that completes steps 2-9. Plain power ON/OFF keep refusing in FAILED (unchanged broker semantics) |
| v5 requests while FAILED | `powered` is false, so v5 does not act (F6 invariant kept: v5 is blocked by v5_lock during the op and sees ON or FAILED afterwards, never a transition) |

## 8. Locking and code placement

- No new lock. The RR class already holds broker_lock then v5_lock (F5); RECOVER runs entirely inside that hold, so power, pool, hwdata, fwio and v5 requests are excluded for its duration.
- Update the lock comment at `M/src/hv_agx_power_mmio.c:42-75`: "rr RECOVER writes broker.state while holding broker_lock and v5_lock; v5 observes ON or FAILED only".
- Placement:
  - `M/src/hv_agx_retained_mmio.c:23`: widen the accepted range to `AGX_RR_RECOVER`.
  - `M/src/hv_agx_retained_platform.c` `execute()`: `case AGX_RR_RECOVER:` checks P1-P4 and the snapshot, calls the hook, then runs C2-C5. The existing `done:` block already does C2 and the flags.
  - `M/src/hv_agx_retained_platform.h`: `struct hv_agx_rr_power_hook { int (*recover)(void *ctx, bool from_failed, uint64_t *report); void *ctx; }` and an extra parameter of `hv_agx_retained_platform_mmio()`.
  - `M/src/hv_agx_power_mmio.c`: the hook implementation on `broker` (P0, P5, steps 2-8), passed from the RR branch (`:1068-1073`).
  - `M/src/pmgr_ps_unused.c/.h`: read-only `pmgr_agx_real_words(u32 *out, int max)`; a `pmgr_agx_real_acquire_both()` used by the FAILED path.

## 9. KMD caller (for the KMD line; listed so the contract is complete)

- `S/include/apple_agx_retained_root_abi.h`: the §3 constants.
- `K/src/backend_platform_windows.c`: `AdmissionRetainedRecover(runtime, fromFailed, &response)`, built on `AdmissionRetainedExchange` with Command 10, Epoch = RetainedEpoch, Va = fromFailed. It reads the raw response, because AgxRrExchange reports only Status 0 as success.
- Used only in the stage-4 ResetFromTimeout path, in this order:
  1. dispatch frozen (`SchedulerFaulted`);
  2. ISR closed;
  3. ASC force-stopped (`AdmissionFirmwareForceStopAsc`) with RUN read 0;
  4. JOB_END (twice when nested) + RELEASE for every in-flight job;
  5. **RECOVER**;
  6. on OK: fences completed on both nodes, private scenes released under the stop proof, return success. RestartFromTimeout then runs the warm start (no PREPARE/ACTIVATE; QUERY_ARENA must report ACTIVE|PREFIX_UNCHANGED).
- Status mapping:
  - POWER / TAINTED / STATE: render-dead mode (design note T9);
  - 0x100 or UNSUPPORTED: the current behaviour (0x116 path) plus a receipt naming it.
- The `Wom1GpuReset` receipt records Status, Pa, Count and Handle.

## 10. Host tests (m1n1 `tests/`)

Extend `tests/hv_agx_power_broker_test.c` and `tests/pmgr_ps_unused_test.c`, and add `tests/hv_agx_retained_recover_test.c`. Each case is written RED first:

1. ASC RUN set: STATE, P3; no PS write (mock MMIO log empty).
2. A slot with jobs > 0: STATE, P4; leases with jobs 0 accepted.
3. Root not Active, Tainted, or wrong Epoch: STATE.
4. Power state FAILED without Va bit 0: STATE, P5; with bit 0: cycle runs and the state ends ON.
5. Build without `HV_AGX_REAL_OFF`: UNSUPPORTED, no state change.
6. Happy path:
   - the order is sgx_off, asc_off (gate), asc_on, sgx_on;
   - PS words go to PWRGATE, then ACTIVE;
   - epoch, slot 0, prefix, process/table/backing counts and occupied slots are unchanged;
   - a subsequent v5 LEASE/JOB_BEGIN in the same epoch is accepted;
   - Handle increments.
7. Each failure injection at steps 2-7: Status POWER, state FAILED, root still Prepared+Active, Pa names the step. A following RECOVER (bit 0) with healthy ops recovers to ON.
8. Gate poll timeout (F2): POWER, boot word restored, FAILED.
9. Slot 0 altered by the mock between snapshot and post-check: TAINTED, root Tainted.
10. Old doorbell bound: a test that command 11 still returns 0x100 (range widened by exactly one).
11. Lock-contract test (static, like the existing contract tests): RECOVER is reachable only from the RR branch holding `BROKER_LOCKS_SHARED`.
12. Regression: the existing power broker, GPUVA v5, retained response and pmgr_ps_unused suites unchanged.

## 11. Open points (U) for the m1n1 line

- U3 (design note): whether the iBoot-loaded GFX image boots after a real GFX power-gate/ungate with the CPU stopped. A proxy pre-check needs no Windows: python `agx_boot`, real gate/ungate through the same helpers, boot again.
- Whether `pmgr_reset` of the GFX device is a better primitive than gate/ungate. Not used for GFX anywhere today (R `M/src/pmgr.c:386` callers: DCP, ANS only); behind a measurement.
- Whether a gate with SGX mid-job (hung shader threads) completes within the table poll. The H3 hardware run answers it; the receipt carries the PS words.
