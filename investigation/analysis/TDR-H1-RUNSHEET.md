# TDR-H1 run sheet: idle warm restart of a healthy GFX firmware

2026-11-17, written offline. Nothing here has run on hardware. Design and call sequence:
`investigation/analysis/TDR-FIRMWARE-RESTART-RECOVERY.md` sections 6, 8.3, 9.3, 10.2, 10.4. This sheet is
the preregistration text for the bench owner; the experiment number, UTC stamps and the BEFORE/ACTUAL
entries in `investigation/EXPERIMENTS.md` are the bench owner's.

Position in the TDR line: since EXP2340 (TDR-H0) the first recovery step for a firmware that still
answers is the host halt / resume path (stage 3H). H1 is the first checkpoint of the other path, the one
for a firmware that does not answer (classes F2 and F3). Which runs first is the architect's order.

## 1. Sources and contract

| Layer | What was read | Contract used |
|---|---|---|
| m1n1, bench build 6a9c2435 = `gpu/bench-int` 54c329a4 | `src/hv_agx_retained_root.c:231-247,272-281,442-470,625-651`, `src/hv_agx_retained_platform.c:355-477` at 54c329a4 | section 2 below |
| KMD, package line `pkg/next` 04fe217c2 | `drivers/apple-agx/render-admission/src/backend_platform_windows.c`: `AdmissionRetainedRepublishWarm`, `AdmissionFirmwareStopAscForRestart`, `AdmissionFirmwareRevalidateUat`, `AdmissionPlatformRuntimeRestart`, `AdmissionPlatformFwRestartDrillEscape`; `include/render_gpu_fault.h` (receipt v5) | 10.2, 10.4 of the design note |
| Shared layer | section 8 of the design note; unchanged since merge fe119f211 | 8.1 |
| Tool | `drivers/apple-agx/windows/icd/agx_fw_restart_drill.c` (blob 56e78789, identical on `pkg/next` and `gpu/memory-latency`) | one `ADMISSION_FW_RESTART_DRILL` escape per cycle, no D3D device of its own |
| Windows | none exercised: no TDR, no fence aborted, no DDI wiring (design note section 6, H1) | -- |

Layer ownership in this run: the KMD owns the ASC CPU, the RTKit session, the initdata graph and the
restart sequence; m1n1 owns the retained root, the context-0 mappings and GPUVA v5 and is expected to see
only UNMAP / VERIFY_ABSENT / QUERY_ARENA / MAP / QUERY; Mu/ACPI is not involved; power domains stay on.

## 2. U9 against the bench m1n1 (54c329a4), from source

1. A second AGX_RR_ACTIVATE on an Active root returns STATE and changes nothing:
   `hv_agx_retained_activate` refuses with `!c->Prepared || c->Active` (`hv_agx_retained_root.c:280-281`),
   and the platform writes the TTB slots, prepares firmware IO and re-initialises GPUVA v5 only under
   `if (!status)` (`hv_agx_retained_platform.c:366-401`). A second PREPARE returns STATE as well
   (`hv_agx_retained_root.c:246-247`). The lines are the same as in the 2026-11-09 verdict (design note 9.1).
2. The merged KMD does not send it. The warm publish sends one AGX_RR_QUERY_ARENA (command 8) and then the
   ordinary graph publish; the receipt field `RetainedCommandMask` records every retained command of the
   restart, so bits 1 (PREPARE), 2 (ACTIVATE) and 6 (CLOSE) must be clear.
3. One precondition that the 2026-11-09 verdict does not name: QUERY_ARENA returns OWNERSHIP if any leaf of
   the queried arena is still mapped (`hv_agx_retained_root.c:442-470`). The command arena is therefore
   only queryable again after every context-0 mapping of the old graph is gone. The KMD gets there through
   `AppleAgxContext0BrokerRetire` (UNMAP then VERIFY_ABSENT per leaf, called from `UnpublishUatRoots`
   inside the provider's stop) and the restart refuses to continue with a non-empty lease (stage
   StopProof). No other code sends AGX_RR_MAP. Read from source; the 2b host model answers QUERY_ARENA
   without modelling leaves (`tests/test_render_fw_restart.py:171`), so this precondition has no host test.
4. Taint check that H1 exercises for the first time: after every retained command m1n1 compares TTB slot 0
   with the root it published and sets Tainted on a difference (`hv_agx_retained_platform.c:457-463`). If
   the restarted firmware or the handoff replay rewrote slot 0, the first command after the boot returns
   TAINTED. No source says whether the firmware writes that slot; this is part of the 9.3 confound.

## 3. Artifacts

| Artifact | Identity | State |
|---|---|---|
| KMD package | the bench package of EXP2481: source `pkg/next` 04fe217c26f705efd8a0028cbf2a37556351af4e, `AppleAgxRenderAdmission.sys` sha256 e20e622ffb395252cca1da1ace7f91e3db8fc6c4ae2e4d0ba03b565445cca402 | MSVC-built, validated by EXP2481 (integration gate and perf gate PASS, drill value absent). The binary contains the UTF-16 value name `Wom1FwRestartDrillAllowed` |
| Drill tool | `agx_fw_restart_drill.exe`, arm64, sha256 3553140c0aada97c0b4761cbb77d4a19fe663f1efc09330e16f35400c4edc13d, built 2026-11-17 from source sha256 7e7cc97c2da6be5bd7304082686a8cd5d06d6af5bbe62bdd29fb32d3c8e6abde with the recipe of `build-tdrdrill.ps1` (clang-cl 20, MSVC 14.44.35207 headers and libraries, SDK 10.0.26100.0); MSVC `cl /W4 /WX /Zs` arm64 passes | built, never run. Builder directory `tdr-h1-fwrestart-04fe217c` under the builder root; Mac copy `.local/handoff/night-20261117/tdr-h1/` of the stage 2a worktree |
| Decoder | `tools/decode_wom1_gpu_fault.py` on `gpu/memory-latency` (v5 and v6 layouts) | host-tested (`tests/test_render_gpu_reset_receipt_v5.py`) |
| m1n1 + Mu | the bench pair of `.local/experiments/BENCH-M1N1.json` (m1n1 6a9c2435, Mu MUCPC001), unchanged | validated EXP2481/2491/2492 |
| Recovery | the visible recovery of the bench package (`recover.sh` of the launch directory, AT_PROXY variant after a guest reset); recovery m1n1 unchanged | known-good |

No new KMD package, no m1n1 or Mu change, no signer change.

## 4. Preregistration

**WHY THIS HYPOTHESIS:**
1. Every recovery design for an unresponsive firmware depends on U1 (does the iBoot-loaded image boot a
   second time after AP 0x10 / IOP 0x10 / RUN off / RUN on with the retained root Active and power on), and
   no experiment has restarted the GFX firmware within one boot (EXP589 was built and never run;
   EXP1241/1278/1296 refused by design).
2. Section 2 shows from the bench m1n1 source that the broker side of the warm path is closed: no command
   the restart sends changes the root epoch or GPUVA v5, so a failure cannot come from a refused ACTIVATE.
3. At idle with a healthy firmware no job, lease or stalled GPU is involved (U3, U4, U7 are out), so a
   failure means the image, the handoff or slot 0 does not survive a second boot this way.

**Single variable:** warm restarts issued by `agx_fw_restart_drill.exe` at an idle desktop. The device value
`Wom1FwRestartDrillAllowed = 1` only opens the escape; step A below shows it is inert before the first
restart.

**Known confound (design note 9.3), to be copied into BEFORE:** a failed boot alone does not separate
"the image does not boot twice" from "the firmware rejects a pre-populated slot 0". The m1n1 `retained op`
lines and the receipt stage narrow it; they do not always decide it.

**Boot:** one ordinary bench boot through the launcher (host log reader attached, not a recovery-booted
guest), EXP2481 package, the four standard device switches plus `Wom1FwRestartDrillAllowed=1`, quiet-guest
gate as usual. No Steam, no GravityMark before step D.

| Step | Action | Expected | Stop if |
|---|---|---|---|
| A | before any drill: decode `Wom1GpuReset`; CS bench warm run or the D3D12 smoke; note the count of `HV: GPUVA broker v5 init` lines in the host log | receipt absent or v6-sized with `Restarts 0`, `Succeeded 0`, `Refused 0`; smoke correct; exactly one init line | anything differs from EXP2481 behaviour: this boot is not a valid H1 baseline |
| B | `agx_fw_restart_drill.exe C:\Users\<user>\h1-drill-1.txt 1 2000 20` | tool: `escape 0x00000000 status 0x00000000 stage 11 restarts 1 succeeded 1`, `FW_RESTART_DRILL_DONE passed 1 of 1`. Receipt v5 part: `Stage` 11 (Complete), `StopKind` 1, `CpuControlAfterStop` bit 4 clear, flags cpu_control_read, isr_closed, isr_reopened, warm_publish, lifetime_fresh set and forced_after_boot clear, `RetainedCommandMask` with bits 1, 2, 6 clear and bit 8 set, `RetainedFlags` 7, `EpochAfter == EpochBefore`, `FirmwareCompletedMask` 0x1ff, `BootMs` under the boot deadline (3000 ms). Host log: `retained op=` lines only for ops 3, 4, 5, 7, 8, all `status=0`, `flags=7`; still exactly one `GPUVA broker v5 init` line; no m1n1 exception | any failure criterion below |
| C | D3D12 smoke in a new process; look at the desktop for 60 s (DWM composing, cursor moves) | correct pixels; first job of the new lifetime accepted (lifetime_fresh was set); no TDR event, no 0x116/0x141 | wrong pixels, a TDR, DWM restart |
| D | two more cycles: the tool with `2 2000 20`, then step C again | `Restarts 3`, `Succeeded 3`; same receipt and host-log pattern each cycle; `StopMs`/`BootMs` recorded for all three | as B and C |
| E | CS bench warm r2/r3 against the perf baseline (post-exp gate) | inside the band: a restarted firmware runs at the same speed | drop over 2 %: record, do not adopt |

`STATUS_DEVICE_BUSY` (payload status 0x80000011) is the tool's retry case (a DWM job was in flight) and is
not a failure; twenty refused attempts in a row are reported as "idle window not reachable", not as a
firmware verdict.

**Failure criteria:** receipt `Stage` below 11 or `Status` non-zero; no HELLO within the boot deadline;
handoff timeout; `CpuControlAfterStop` with RUN set; any `retained op` with a non-zero status, any TAINTED,
any op 1/2/6, a second `GPUVA broker v5 init`; `EpochAfter != EpochBefore`; any m1n1 exception; wrong
pixels or a TDR after the restart. One failure rejects the orderly warm path as built; the stage and the
host log say where: stop not acknowledged (stage 2, timeout with the CPU left running: the firmware does
not take the AP 0x10 / IOP 0x10 pair on GFX), boot (stage 9), broker (stage 9 with a TAINTED line).

**What a failure leaves behind:** a failed restart sets `SchedulerFaulted`, so the runtime takes no more
work (`AdmissionPlatformRuntimeRestart`, fail-closed branch). What dxgkrnl and DWM do with an engine that
takes no work is not known (U6): a TDR or a 0x116 some seconds after a failed restart is possible and is
then a consequence, not a second finding. SSH does not depend on the GPU; collect at once. A failed boot
ends with the CPU stopped by the forced stop (flag forced_after_boot); H1b is not run in the same boot.

**Recovery:** collect first (tool logs, `Wom1GpuReset` raw value, host log), then `recover.sh` of the launch
directory through the notifying waiter; AT_PROXY variant if the guest reset. A broker TAINTED state does
not survive the reboot (it is m1n1 RAM state). The drill value is a device switch of this boot's devnode
and goes with the experiment devnode in the rollback; nothing persistent is written.

**Estimated cost:** one launcher boot, about 15 minutes of bench time, no operator action (no panel look is
required: step C is checked by the smoke's pixels and the absence of a TDR event).

**Not in this run:** H1b (forced stop, U2: its own run after H1 passes; note section 8.5 on the firmware's
handoff lock byte), any TDR DDI wiring, any stall drill.

## 5. Open items that do not block H1

- The arena-empty precondition of section 2 item 3 has no host test (a KMD-side model would have to refuse
  QUERY_ARENA while a leaf is mapped).
- Design note 10.6 items are unchanged: whether a stopped ASC keeps messages in its outbox, the shared
  memory owner's lifetime words, the timestamp calibration.
- The EXP2481 `manifest.json` on disk no longer has the hash recorded in the ledger (the package was
  re-prepared for EXP2484); the bench owner re-records the manifest at launch as usual. The `.sys` hash
  matches the ledger.

## PORTABILITY

Nothing in this run is SoC-specific beyond what the layers already table: the ASC register offsets and
deadlines come from `j313_agx_g2.generated.h`, the firmware layout from the versioned initdata profile
(13.5), and the retained-root ABI is the same on every board the broker supports. A port to another SoC
reruns H1 unchanged; U1 is a per-firmware-version question, not a per-SoC one.
