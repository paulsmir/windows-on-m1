# TDR recovery: ordered work list

Date 2026-11-27 (UTC). Read-only and offline. No hardware, no code change, no commit.

This note turns the status of `investigation/analysis/TDR-FIRMWARE-RESTART-RECOVERY.md` (standing worktree; the "design note" below) into an ordered list. It re-pins the design note's m1n1 citations to the bench source bf9b7b8f.

Labels: **R** = read (file:line or ledger), **I** = inferred, **U** = unknown.

Prefixes:
- `K/` = `drivers/apple-agx/render-admission/`, `S/` = `drivers/apple-agx/shared/` (standing c96dd5862).
- `M/` = m1n1 at **bf9b7b8f** (`git -C m1n1_windows show bf9b7b8f:src/...`; HEAD of branch `el2/levers`, 2026-11-27, "hv: HV_AGX_PWRON_BLOCK ...").
- `EXP:` / `STATE:` = standing `investigation/EXPERIMENTS.md` / `GPU_CURRENT_STATE.md` line.

## 0. Evidence base (cited, not re-analysed)

| What | Where |
|---|---|
| A firmware that resumes but never retires: engine and adapter reset fail at the quiescence gate (F1) | EXP1964/1965; `investigation/analysis/RC34-tdr-recovery.md` |
| ChannelError → RecoverChannel implemented; CDM fault drill | `investigation/analysis/RC37-firmware-channel-recovery.md` |
| An unmapped CDM stream fetch gives 0x116 P3 0xC0000483, with and without fault_control 0xb | EXP2005 `EXP:68956`, EXP2007 `EXP:69008` |
| Shader data reads of unmapped VA are soft under 0xb | EXP2013 `EXP:69189-69194` |
| When the firmware retires the job, the TDR removes only the owning context and the desktop survives | EXP2032 `EXP:69676-69686`, EXP2034, EXP2042, EXP2094 (5/5), EXP2099, EXP2221, EXP2292 (as listed in B23-ANALYSIS §2) |
| A silent stall (F3) and a hung looping job end in 0x116, because ResetFromTimeout returns failure | EXP2283-2286; EXP2323/2324 (`STATE:3686-3692`) |
| Firmware 13.5 acknowledges the host halt 0x85 (H0 CONFIRMED); the reset after it is unchanged and fails | EXP2340 `EXP:77790-77797`; `STATE:5311-5332` |
| U4/U8/U9 settled from source; macOS recovers by halt/resume and boots the firmware only at wake | `investigation/analysis/TDR-RESTART-U4-U8-SOURCES.md`; design note §9 |
| U10: macOS never stops the ASC or power-cycles SGX for a hang; the plan moves to stage 3H first | `STATE:3751-3775` |
| Stage 2a/2b plus receipt v5/v6 merged; restart reachable only from the drill escape | `K/src/backend_platform_windows.c:9902, 10402-10496`; `tests/test_render_fw_restart.py`, `tests/test_render_gpu_reset_receipt_v5.py`, `tests/test_render_gpu_reset_receipt_v6.py` |
| Earlier design passes | `COMPLETENESS-A2A3-tdr-firmware-restart.md`, `T14-survivable-fault-recovery.md`, `T10-fw-timeout-reset.md` (same directory) |

## 1. Status (what exists)

| Item | State | Evidence |
|---|---|---|
| Stage 1 reset receipt v5 (v6 with H0 fields) | done, shipped | R: tests above; EXP2340 decoded v6 (`STATE:5315`) |
| Stage 2a shared warm restart | done, called only by 2b | R: `STATE:2585` |
| Stage 2b `AdmissionPlatformRuntimeRestart` plus drill `Wom1FwRestartDrillAllowed` plus tool | done, **never run** | R: `K/src/backend_platform_windows.c:9902, 10402`; `windows/icd/agx_fw_restart_drill.c` exists; no H1 entry in the ledger (grep `FwRestartDrill`/`FWRR` in EXPERIMENTS.md: none) |
| TDR-H0 host-halt observation (`Wom1TdrHaltObserve`) | done, confirmed | R: `K/src/backend_platform_windows.c:9916, 10944`; `K/src/scheduler_windows.c:969`; EXP2340 |
| TDR-3H-R1 (halt → one-step resume → RecoveryPending → reset) | **not implemented** | R: no code in standing (grep); specified at `.local/handoff/OV-ARCHITECT-HANDOFF.md` 2026-11-11T12:05Z (`STATE:5333-5336`, `EXP:77797`) |
| Stage 3H full, stage 3 wiring, T5/E9, stage 4, stage 5 | not implemented | design note §6, §10.3 E9, §10.6 |

## 2. Ordered work list

The order follows the U10 plan change (`STATE:3765-3775`): the firmware-cooperative path first, the warm ASC restart for the dead-firmware class second, the cold power cycle last.

| # | Step | Owner | Needs | Checkpoint (pass / fail) |
|---|---|---|---|---|
| W0 | **H1: idle warm ASC restart, three cycles** (smallest next hardware step, §3) | KMD (existing code) | the standing package (contains 2b), one device switch, drill tool, idle desktop | §3 |
| W1 | **TDR-3H-R1 implementation** (class C, opt-in switch, default off): after the acknowledged halt, Asahi one-step resume (halted=0, resume=1), then the existing recovery step including the queue runtime's RecoveryPending, then the unchanged reset; receipt of what the firmware does next | KMD (`K/src/scheduler_windows.c` reset entry, `K/src/backend_platform_windows.c` H0 path, `S/src/apple_agx_g13_queue_runtime.c`) | R1 spec in the handoff; host test that resume is written only after Acked with After[0] = Sent+1; MSVC build; full suite once | offline: RED/GREEN host tests; mutation (resume without ack) caught |
| W2 | **R1 hardware** on the EXP2324 @4128 looping-kernel arm | KMD | W1 package; switches `Wom1TdrHaltObserve=1` plus R1 switch; recovery `recXXXXh` | pass: the job retires or errors after the resume, ResetEngine returns success, the app sees DEVICE_HUNG, DWM keeps its PID, no 0x116. Fail: quiescence timeout again (as EXP2340), so the firmware ignores a host resume for an unretired entry: go to W3/W5 |
| W3 | **Stage 3H full**: halt; error-complete pending stamps of every queue; reset queue/ring state; resume (macOS two-phase 2/3/0 only if a 13.5 source or measurement supports it) | KMD (+ firmware behaviour) | W2 receipt (what the firmware did with the unretired entry); one bounded macOS RE pass for the ring rebuild (allowed) | hardware: @4128 arm plus the rc37 CDM fault drill (EXP2005 condition) both end in a recovered TDR |
| W4 | **Stage 3 wiring**: dead-firmware class (F2 RTKit crash, F3 no halt ack) → ResetFromTimeout = stop + prove RUN=0 + JOB_END/RELEASE every in-flight job + complete fences on both nodes + release private scenes under the stop proof (T5/E9); RestartFromTimeout = ISR reopen + warm start + clear the fault latch | KMD | **W0 PASS** (U1); withheld-kick stall drill (`Wom1FwStallDrillAllowed`) | H2: drill → TDR → restart → desktop alive, a new D3D12 device renders; DxgKrnl ETW answers U5 |
| W5 | **Stage 4 cold path**: m1n1 `AGX_RR_RECOVER` (power cycle of sgx + gfx-asc with the CPU stopped, root kept Prepared+Active) plus KMD use for "halt not acknowledged" and "warm boot failed" | **m1n1** (op) + KMD (caller) | `AGX-RR-RECOVER-SPEC.md`; m1n1 build with `HV_AGX_REAL_OFF=1` (without it the OFF writes nothing, §4); U3 proxy pre-check | m1n1 host tests green; proxy pre-check (python `agx_boot`, real gate/ungate, boot again); H3: EXP2283-2286 configuration and the @4128 arm with halt-ack suppressed end in a recovered TDR |
| W6 | **Stage 5**: default-on, drill gates out of production, repeated-TDR policy, render-dead mode T9 only if U6 needs it, perf gate, suite | KMD | W2-W5 verdicts | perf gate PASS; suite; no TDR/0x116 in standing runs |
| W7 | Close §10.6 items: outbox FIFO after a stop, timestamp calibration reset, DDI-by-DDI audit during a restart, owner lifetime words | KMD | — | offline audit plus host tests; W0 receipt (raw inbox/outbox words) |

Firmware's role (I): the firmware is not changed. Its behaviour after the host halt (W2) and after a second boot (W0) is what the KMD steps are measured against.

## 3. Smallest next hardware step: H1 (W0)

**Why this is the smallest step.**
- It needs no new code: stage 2b and the drill tool are merged and in the standing tree (R, §1).
- It touches no job and no TDR path.
- It settles U1 ("does the iBoot-loaded GFX image boot a second time"), which W4 and the warm half of W5 depend on.
- R1 (W1/W2) has more value for hung jobs, but it needs new code first.

**WHY THIS HYPOTHESIS** (for the BEFORE):
1. Nobody has ever restarted the GFX firmware in the same boot. EXP589 never ran; EXP1241/1278/1296 refused by design (design note §0.2).
2. The KMD start/stop state machines accept a second start (`S/src/apple_agx_rtkit_session.c:93-135, 361-413`; design note §0.3), and Linux RTKit supports quiesce → INIT wake for other coprocessors.
3. At idle with a healthy firmware, a failure can only mean "this image does not boot twice this way", or the named confound below.

**Needs.**
- **Package**:
  - the accepted standing AppleAgx package, built from a tree containing e6fb8736e (2b) and the restart receipt. The standing HEAD c96dd5862 contains `AdmissionPlatformRuntimeRestart` (R);
  - `agx_fw_restart_drill.exe` built from `windows/icd/agx_fw_restart_drill.c` with the same tree;
  - hashes recorded per AGENTS.md before staging;
  - single variable: the switch below.
- **Switch**: device key `Wom1FwRestartDrillAllowed=1`, read once at runtime start (`K/src/backend_platform_windows.c:9902`), so it must be set before the ordered device restart / boot. Every other switch is as in the standing profile. `Wom1TdrHaltObserve` stays unset.
- **m1n1**: the bench image (bf9b7b8f line) unchanged. The warm path needs no m1n1 change (design note §9.1 U4).
- **Guest state**:
  - standing profile, idle desktop, DWM composing, no GPU application running;
  - quiet-guest gate (no servicing);
  - guest-watchdog running;
  - recovery `recXXXXh` prepared.
  - The restart refuses while anything is in flight (`AdmissionPlatformRuntimeRestart` entry, design note §10.2). DWM submissions during the restart wait (§10.3 E6).
- **Run**: the drill tool three times, about 10 s apart. Then a fresh `agx_d3d12` smoke process. Then read `Wom1GpuReset` v5/v6 (Restart record).

**What it proves.**
- PASS = U1 closed for the warm path:
  - the drill receipt shows stop Complete with CPU_CONTROL RUN=0 and the ISR closed;
  - HELLO/EPMAP, endpoints, initdata, DC init acknowledged;
  - `RetainedCommandMask` without PREPARE/ACTIVATE/CLOSE, and the epoch unchanged;
  - `RetainedFlags` ACTIVE|PREFIX_UNCHANGED;
  - lifetime_fresh;
  - `Restarts=3 Succeeded=3`;
  - the smoke process renders correct pixels (first job InitBM, sequence 1) and DWM keeps its PID;
  - a LEASE of a previously used slot succeeds;
  - no TDR, no 0x116.
- It does not prove anything about a stalled GPU, a forced stop (U2), or a power cycle (U3).

**What failure looks like.**
- No HELLO within `J313_AGX_G2_ASC_BOOT_TIMEOUT_MS`, or handoff magic_fw never appears: `Restart.Stage` stops at boot, `SchedulerFaulted` is set (file tag 4) and the adapter fails closed. Expect a render device error, then DWM on fallback; SSH stays up because the display path does not depend on the GFX ASC (design note §4.5).
- An m1n1 exception or a broker `TAINTED` on the first RR/GPUVA response after the boot (the m1n1 "retained op" print).
- Wrong pixels after the restart.
- Any of these rejects the warm path and moves W4 to the cold path (W5).
- Confound to name in the BEFORE: a boot failure does not separate "the image does not boot twice" from "the firmware rejects a pre-populated slot 0" (design note §9.3).

**Recovery**: collect receipts over SSH first, then `recXXXXh/recover.sh` (AT_PROXY variant if the guest resets). The GPU-visible recovery profile and recovery m1n1 are unchanged.

## 4. m1n1 citations re-pinned: 0d3a75b3 → bf9b7b8f

Method: both trees extracted with `git show`. Each cited line range was mapped through a line diff (difflib opcodes); ranges whose text changed were read by hand.

| Design-note citation (0d3a75b3) | bf9b7b8f | Status |
|---|---|---|
| `M/src/asc.c:10-11,73-81` (CPU_CONTROL 0x44, asc_cpu_start/stop) | `asc.c:10-11, 73-81` | same |
| `M/src/rtkit.c:80-84` (power states) | `rtkit.c:81-85` | moved +1 |
| `M/src/rtkit.c:919-984` (rtkit_sleep path) | `rtkit.c:979-1044` | moved; text changed: `asc_send(rtk->asc,…)` → `rtkit_asc_send(rtk,…)`, sequence unchanged |
| `M/src/hv_autonomous_runtime.c:182-202,328` | same lines | same |
| `M/src/hv_agx_retained_platform.c:149-157` (gpuva_idle) | `:185-193` | moved +36 |
| `…:259-261` (GPUVA default case) | `:295-297` | moved. The design note's inference "no QUERY_CAPS/NEGOTIATE_LIVE case, so older than the bench" is **not supported**: neither op exists anywhere in bf9b7b8f `src/` (git grep) |
| `…:305-308` (cpu_stopped) | `:341-344` | moved |
| `…:323-364` (RR command switch) | `:359-400` (switch to `:454`) | moved |
| `…:404-418` (CLOSE) | `:440-454` | moved |
| `…:562-565` (can_power_off) | `:604-607` | moved |
| bench `hv_agx_retained_platform.c:465-474` (§10.3 E2, response flags; was cited from 83a9cf74) | `:465-474` (flags at `:472-474`) | same |
| `M/src/hv_agx_retained_root.c:246, 682` | same lines | same |
| `M/src/hv_agx_gpuva_v5.c:211` (epoch STALE) | `:214` | moved +3 |
| `M/src/hv_agx_power_broker.c:40-84, 45-59` | same lines | same |
| `M/src/hv_agx_power_mmio.c:326-337` (scanout DART) | `:600-611` | moved |
| `…:638` (scanout window) | `:1093` | moved |
| `…:657-661` (OFF refused while root Prepared/Active) | `:1111-1116` | moved, **changed**: `spin_lock(&broker_lock)` is now `broker_lock_enter(&ticket, BROKER_CLASS_POWER)`, under the documented lock order (`:42-75`); semantics unchanged |
| `M/src/hv_agx_power_platform.c:16-38` (j313_asc/sgx on/off via `pmgr_adt_power_*`) | `:16-20` (asc_on), `:93-174` (sgx_on variants, sgx_off, asc_off), `:176-213` (op table) | **changed in meaning**: commit 90f2878f says `pmgr_adt_power_disable` writes nothing for the virtual clock-gates of `/arm-io/sgx` and `/arm-io/gfx-asc`, so the old broker OFF never gated GFX. With `HV_AGX_REAL_OFF=1` (default off, `Makefile:244-247`) OFF gates the real GFX device, refuses while ASC RUN is set, and latches FAILED (`:177-203`; `src/pmgr_ps_unused.c:206-260`). `HV_AGX_PWRON_BLOCK` (`Makefile:212-215`) adds the macOS SGX power-on block after every ON (`:133-146`) |
| `M/src/hv_agx_g2.generated.h:46-55` (interrupt routes) | same lines | same |
| `M/src/hv_psci.c:1603-1609` (SYSTEM_RESET → reboot) | `:1612-1633` | moved, **changed**: a bounded console flush plus restore hooks (perf pin, perfstate, PMGR PS unused, PS auto) run before `reboot()`; still nothing touches GPU/ASC |
| `M/src/pmgr.c:327` (pmgr_reset) | `:386` | moved |
| `M/src/dcp.c:958` (pmgr_reset DCP) | `:1067` (also `:1175`) | moved |
| `M/src/nvme.c:418` (pmgr_reset ANS) | `:515` (also `:390, 618, 652`) | moved |
| "missing ops: no ASC stop/start, no pmgr reset of gfx-asc/sgx, no way to clear Tainted/FAILED" (§3.4) | still true: no `pmgr_reset` of GFX, no `asc_cpu_*` in `hv_*`, `power_on` refuses unless OFF and `power_off` refuses unless ON (`hv_agx_power_broker.c:37-86`) | still true |
| `AGX_RR_RECOVER` | absent (git grep) | not implemented |

Consequence for W5 (I): a cold power cycle that relies on the pre-90f2878f ops would be a no-op. The RECOVER op must run on a build with `HV_AGX_REAL_OFF=1` and must refuse to report success otherwise (`AGX-RR-RECOVER-SPEC.md`).

## 5. W0 result: EXP3038 (H1, first drill run, 2026-11-28): FAIL STOP_NOT_PROVEN

Bench: KIT-TDRH1R-e783c48bb, standing pair, accepted 2883, idle desktop. The IRQ gate, validity, quiet gate and baseline smoke all passed.

**Cycle 1:** `status 0xc0000483 stage 2 restarts 1 succeeded 0`.
- Receipt v6:
  - stage stop-warm, backend_stop_result 10 (CleanupFailed);
  - firmware phase 12 (Failed), completed_mask 0x7 (POWERED | UAT_READY | ASC_RUNNING), cleanup_mask 0x4 (ASC_RUNNING), last_result 6 (CleanupFailed);
  - StopMs 0 (KeQueryInterruptTime / 10000, i.e. under one clock tick, about 15.6 ms);
  - cpu_control None.
- Host log: no broker op.
- Afterwards: GPU_RESET ENGINE, faulted tag 4 line 10393; DWM restarted (PID 1320 → 2708) with no dump; no TDR event.

**Source (e783c48bb):**
- `AdmissionPlatformRuntimeRestartOwned` → `AppleAgxBackendRuntimeStopWarm` (backend_platform_windows.c:10164) returned CleanupFailed. That maps to 0xc0000483 at :10166-10168.
- Inside it, `AppleAgxFirmwareStopWarm` (apple_agx_firmware.c:403-438) completed the initdata unpublish and both endpoint stops (their bits are cleared). It then failed at `Io->StopAsc`, the only step whose bit is left in cleanup_mask.
- That step is `AdmissionFirmwareStopAscForRestart` (bpw:3880-3890) → `AppleAgxRtkitSessionStopForRestart` (apple_agx_rtkit_session.c). Its possible failures:
  - InvalidState: the boot is not Ready (the boot-time receipt says Ready, phase 4; the live state is not recorded), or StopPhase is past IopAcknowledged;
  - an AP or IOP power 0x10 send failure;
  - `AppleAgxRtkitSessionWaitPower`: it takes the NEXT mailbox message and returns ProtocolViolation on any message that is not the endpoint-0 power ack, e.g. a reply to the endpoint stops just sent, or a firmware-endpoint event already in the ring;
  - SetRun(false) failed, or RUN still reads set: CleanupFailed.
- A timeout of the 1000 ms class is excluded by StopMs 0. The receipt carries neither the session result nor StopPhase, so which of the rest it was is not recorded.
- cpu_control is None because the CPU_CONTROL read sits in the stop-proof stage (:10176-10180), which is never reached after a failed stop. It was not read; the read did not fail.

**Against EXP2340 (H0):** H0 sent the firmware's own halt command on endpoint 0x21 (message 0x0085…). It was acked in 2 ms, halt_count 0 → 1, under a hung GM job. H1 uses another path: the RTKit management power-down (AP 0x10, IOP 0x10) and clearing ASC CPU_CONTROL RUN, on an idle desktop. That path had never run on hardware. H0 says nothing about it.

**Broker silence:** expected. Before the warm publish (QUERY_ARENA at start-warm) the stop sequence contains no broker op, and the unpublish is KMD-local (its bit cleared with no host-log op).

**Fail-closed path:**
- RestartOwned failed, so SchedulerFaulted = 0x40000 | :10393 (bpw:10388-10390) and the adapter takes no more work.
- The stop had already unpublished initdata and stopped the endpoints, so this was not a refusal: the GPU was half-stopped.
- dxgkrnl's device-lost handling restarted DWM. That user-visible restart is the correct outcome for a destructive step that failed. A drill whose preconditions fail must refuse BEFORE the first destructive step, and today it cannot.

**Status:**
- U1 is NOT proven; the warm ASC stop is not proven on this stack.
- Blocked: W4 (stage 3 dead-firmware class) and the warm half of W5.
- NOT blocked: W1 / W2 (R1 builds on the acknowledged halt of H0 / EXP2340, not on the warm stop). The architect's "W1 blocked" needs that correction.

**Smallest next step (no hardware until reviewed):**
1. A receipt-only KMD change (diagnostic define), recording:
   - at drill entry: Boot.Phase, StopPhase, Running, CpuReady, the number of messages pending in the ISR ring and the raw CPU_CONTROL / inbox / outbox words (read-only register reads);
   - at the failing step: the RTKit session result, the StopPhase reached, and the endpoint and payload of the first unexpected message in WaitPower.
2. A non-destructive drill mode that does only the entry reads and returns, so the preconditions are seen without stopping anything.
3. The protocol question, offline first: Asahi's rtkit shutdown processes other endpoints' messages while it waits for the power ack (to check in the Asahi source). Our strict "next message must be the ack" is a candidate defect. Fixing it is a code change with host tests, not a hardware guess.
4. The m1n1 line: an opt-in HV trace of guest writes to gfx-asc +0x44 and of the mailbox traffic in the drill window. That shows whether the guest write reaches the ASC on the standing image (m1n1 reads +0x44 itself in hv_agx_retained_platform.c:341-344; no guest trap for it was found in this pass, which is a hypothesis to confirm).
