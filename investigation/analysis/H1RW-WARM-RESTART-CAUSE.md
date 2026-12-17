# EXP3049 H1RW warm restart RESTART_FAILED: where it stopped and the named cause (GPU line, 2026-12-02, offline)

Evidence labels: R = read in source / receipt, M = measured, H = hypothesis. Sources:
- package source db748b7bd (the H1RW build);
- receipt file EXP3049-h1rw/evidence/tdrh1/kmd-receipts-drill.txt (sha256 c62e846f...);
- m1n1_windows src (rtkit.c, asc.c, hv_agx_retained_platform.c);
- the m1n1-asct tracer (hv_asc_trace.c, image 91cbc47e = 9bddd9aa + AGX_ASC_TRACE only);
- Asahi drivers/gpu/drm/asahi (regs.rs, gpu.rs).
The upstream Linux apple-rtkit / apple-nvme sources are not in the local reference tree; where they are cited, it is
from memory and labelled H.

## 1. Decode: the exact step (R)
| receipt field | value | meaning (source) |
|---|---|---|
| CYCLE stage | start-warm, Stage 9 | AdmissionFwRestartStageStartWarm (render_gpu_fault.h:266); stages up to IsrReopen passed |
| status | 0xc0000483 | STATUS_DEVICE_HARDWARE_ERROR, set when AppleAgxBackendRuntimeStartWarm fails (backend_platform_windows.c:10343-10364) |
| completed | 0x3 | POWERED, UAT_READY = APPLE_AGX_FIRMWARE_WARM_RETAINED (apple_agx_firmware.h:40-41): nothing of the boot completed |
| phase | 2 | AppleAgxFirmwareUatReady |
| last_result | 3 | AppleAgxFirmwareResultTimeout |
| boot_ms | 3002 | J313_AGX_G2_ASC_BOOT_TIMEOUT_MS = 3000 (j313_agx_g2.generated.h:116) |
| backend_start | 6 | the backend runtime's start result (failure) |
| Wom1ProviderBootFailurePhase | 1 | APPLE_AGX_PROVIDER_BOOT_CPU_HANDOFF with success 0: provider_boot_asc's Primitives.BootAsc returned FALSE (apple_agx_firmware_provider.c:104-107), before its own handoff, root publish and management bootstrap |
| Wom1RtkitBootResult | 3 | AppleAgxRtkitSessionResultTimeout |
| Wom1RtkitCpuReady | 0 | CpuReady is set only after AppleAgxAscWaitRunning succeeds (apple_agx_rtkit_session.c:131-135) |
| Wom1RtkitBootBegun / HelloSeen / ReceivedCount | 0 / 0 / 0 | the management bootstrap never began; no message received |
| provider | 0x7 | INITIALIZED, POWERED, UAT: the ASC bit was set and cleared again by the abort cleanup |
| inbox / outbox | 0x24401 / 0x2ff01 | both have EMPTY (bit 17) set and FULL clear (apple_agx_asc_transport.h:16-17): nothing sent, nothing received |
| cpu_control after | 0x0 | RUN clear: AppleAgxRtkitSessionForceRunOff cleared it after the timeout |
| HOSTLOG | no QUERY_ARENA | the warm root publish comes after BootAsc (provider_boot_asc, PublishUatRoots) and was never reached; it is a consequence, not a second cause |

The step where Stage 9 stopped is AppleAgxRtkitSessionStartCpuAndInitializeHandoff (apple_agx_rtkit_session.c:97-143):
1. AppleAgxAscSetRun(TRUE) succeeded. A failure there would be TransportFailed (5), not Timeout. So the CPU_CONTROL write
   WAS issued: a read-modify-write that sets bit 4.
2. AppleAgxAscWaitRunning polled CPU_STATUS (0x48) until the deadline. It needs RUNNING (bit 0) set and STOPPED (bit 1)
   clear (apple_agx_asc_transport.c:93-115). It timed out at 3002 ms.
3. The handoff and HELLO were never reached. No read-back of RUN after the write is recorded, and the CPU_STATUS value at
   the timeout is a local variable that is not stored. Those two words are what the discriminator below reads.

## 2. Cold start against warm start, step by step (R)
| step | cold (H1RW package, first boot) | m1n1 rtkit_boot (rtkit.c:725-760) | warm (H1RW) |
|---|---|---|---|
| power | PowerOn: PMGR gfx-asc via the m1n1 broker (hv_agx_power_platform.c:19) | - | not touched (by design) |
| UAT | CreateUat: PREPARE + ACTIVATE at the broker | - | RevalidateUat: retained root, no broker command |
| CPU start | SetRun(1) on a CPU that never ran (iBoot left the firmware loaded, not started) | asc_cpu_start (set RUN) | SetRun(1) on a CPU whose firmware ran, was quiesced (AP power 0x10, IOP power 0x10) and had RUN cleared |
| wake message | none: firmware boots from reset and sends HELLO itself | **IOP_PWR_STATE = INIT (0x220), sent unconditionally "to wake up a possibly sleeping IOP"** | **none** |
| gate | CPU_STATUS RUNNING && !STOPPED | none: waits for HELLO on the mailbox (1 s) | CPU_STATUS RUNNING && !STOPPED (timed out) |
| handoff | GfxHandoffInitialize (first time: Initialized = 0) | - | not reached; would return Ok at once (Initialized stays 1, see L1) |
| HELLO / endpoints / initdata | management bootstrap | HELLO, version, EP map | not reached |

- Asahi (R): the AGX firmware is started once (gpu.rs init: rtk.boot(), start_endpoint, MSG_INIT; regs.rs start_cpu sets
  CPU_CONTROL bit 4). It is never restarted in the same boot. Asahi has no AGX warm-restart reference and never reads
  CPU_STATUS 0x48.
- m1n1 (R): rtkit_sleep is IOP power SLEEP followed by asc_cpu_stop (clear RUN). The way back is rtkit_boot: set RUN,
  send the IOP power wake message, then wait for HELLO.
- Linux apple-rtkit (H, from memory, not in the tree): after a quiesce, `apple_rtkit_wake` sets the IOP power state
  (INIT / ON) and does not reset the coprocessor. A full re-boot after shutdown goes through `apple_rtkit_reinit` plus a
  hardware reset of the coprocessor in the device driver (apple-nvme asserts its reset line before setting RUN).

Differences, ranked by proximity to the failing step:
1. **No wake message after RUN on a quiesced IOP.**
   - Ours waits for CPU_STATUS RUNNING before sending anything.
   - m1n1's re-boot sends IOP_PWR_STATE INIT right after RUN and then waits on the mailbox.
2. The CPU_STATUS gate itself.
   - It is our own gate. Neither Asahi nor m1n1 uses it. It holds on a CPU booting from reset (the cold path passes it).
   - Whether bit 0 means "executing" (clear in WFI) is not known (H).
3. RUN write not reaching the hardware.
   - The standing HV does not trap gfx-asc writes; it only reads RUN as a broker precondition
     (hv_agx_retained_platform.c:78-80).
   - The guest's later reads see the hardware (RUN 0 after ForceRunOff).
   - So this is weak, but not excluded without a read-back.
4. A second boot needing a coprocessor reset or a reloaded image.
   - The firmware's data segments are dirty after the first run, and nobody has ever re-booted the AGX firmware in the
     same boot.
   - Possible (H), and it would make warm restart impossible without a PMGR / reset cycle.

Latent defect behind the first (R, not the current failure):
- **L1.** The warm path never re-arms the GFX handoff.
  - AppleAgxGfxHandoffInitialize returns Ok at once when s->Initialized is already 1 (apple_agx_gfx_handoff.c:72-75).
  - runtime->Handoff is bound once (backend_platform_windows.c:9348) and never reset, and AdmissionFirmwareRevalidateUat
    (:3959-3977) does not touch it. The header contract says RevalidateFirmwareUat "re-arms whatever a second ASC boot
    needs (handoff)" (apple_agx_firmware.h).
  - Once difference 1 is fixed, a firmware that booted again would skip the AP-magic / lock / flush-slot transition that
    Asahi's order requires before HELLO.

## 3. Named cause and the smallest discriminator
**Cause (H, ranked first):** the warm start replays the cold CPU-start protocol on a quiesced IOP.
- Cold protocol: set RUN, wait for CPU_STATUS RUNNING, then the handoff.
- A quiesced RTKit IOP does not re-boot from RUN. It waits, idle, for an IOP power-state request, which m1n1 sends at once
  ("wake up a possibly sleeping IOP"). Ours sends nothing and waits on CPU_STATUS.
- Fits the record: CpuReady 0, both mailboxes empty, Timeout at 3002 ms, no HELLO.

**Discriminator (reads only, no driver change):** one H1RW drill, same package db748b7bd, on m1n1-asct-on (91cbc47e).
- 91cbc47e is the standing 9bddd9aa plus AGX_ASC_TRACE and nothing else.
- Run it with `asctrace arm` before the drill.
- The window opens on the stop's AP-power message and closes 200 ms after the first RUN clear (hv_asc_trace.c). The warm
  start sets RUN about 35 ms after the window opens (stop 14 ms + rebuild 21 ms), so its write, the read-back and the first
  CPU_STATUS reads fall inside the window (512 events, overflow counted).

Registered readings, written before the run:

| reading | what the trace must show |
|---|---|
| write reached | a READBACK event of the warm RUN write with bit 4 = 1 (`reached` counts both the stop's clear and the start's set) |
| C1 (wake missing) | every CPU_STATUS read after the RUN set has bit 0 = 0 and bit 1 = 0; no POP. In addition, the CPU_STATUS read during the quiesce, while RUN was still 1, also has bit 0 = 0: the bit means "executing", and a quiesced firmware idles until woken |
| C3 (reset needed) | CPU_STATUS bit 1 (STOPPED) = 1 after the RUN set |
| C2 (write lost) | READBACK of the RUN set with bit 4 = 0 |

If C1: the fix is one package with one change group (StartWarm only):
- after SetRun, send IOP_PWR_STATE INIT (0x220) as m1n1 does;
- wait for the IOP power ack / HELLO instead of CPU_STATUS on the warm path;
- reset the handoff state (Initialized = 0) in RevalidateFirmwareUat, fixing L1.
- Its own preregistered drill follows.
Recovery for both runs: the H1RW kit's rollback (this run ended with no TDR, no bugcheck, devnode OK).

## 4. What a user would see if this path ran in a real TDR today (for the B25 row)
- Today it cannot run from a TDR. The warm restart is reachable only from the drill escape: AdmissionPlatformRuntimeRestartEx
  is called from the escape handler alone (backend_platform_windows.c:10581). The reset path waits for the firmware to end
  the job and never restarts it (scheduler_windows.c:630-642).
- If it were wired into DxgkDdiResetFromTimeout / RestartFromTimeout as it is now (H, from the drill outcome):
  - the restart fails after about 3 s with RUN off;
  - the GPU firmware is stopped for the rest of the boot (SchedulerFaulted, no render engine);
  - the KMD returns STATUS_DEVICE_HARDWARE_ERROR.
- What follows depends on dxgkrnl (H):
  - a failed reset is documented to end in a TDR-failure bugcheck (0x116 VIDEO_TDR_FAILURE);
  - in the drill dxgkrnl was not involved, the devnode stayed OK and DWM restarted onto an adapter with no working GPU.
- So the user sees one of two outcomes:
  - (a) on a real TDR, a black screen for a few seconds and then a 0x116 bugcheck;
  - (b) via the drill, the desktop stays: scanout is DCP, not the GPU firmware, but no new frame is ever rendered and
    applications fail at device creation or on the first submit.
- Neither is recovery. B25 should record "warm restart not yet functional: firmware dead until reboot".

## Note 2026-12-02T16:24Z (before EXP3052 / KIT-H1RWT runs; architect ruling; the registered readings above are not edited)
- C1 is decided by its first clause: after the RUN set, every CPU_STATUS read has bit 0 = 0 and bit 1 = 0, and there is no
  POP. The second clause ("bit 0 = 0 while quiesced with RUN still on") has no sample. Our stop path never reads 0x48 while
  RUN is on, and no read is added to it. The verdict tool reports that clause as NOT_SAMPLED.
- What C1 does not separate: difference 1 ("no wake message after RUN on a quiesced IOP") and difference 2 ("our CPU_STATUS
  gate is valid only on a CPU booting from reset") give the same trace. The C1 fix group covers both:
  - send IOP_PWR_STATE INIT after RUN;
  - wait for the power ack / HELLO instead of CPU_STATUS on the warm path;
  - re-arm the handoff (L1).
  So a C1 verdict justifies that group, not one of the two causes alone.
- The sealed kit's tool prints "ASCT_VERDICT C1" without this sentence; this note is the reading that applies.

## Correction 2026-12-02T16:45Z (after EXP3052; text above not edited)
- Latent defect L1 ("the warm path never re-arms the GFX handoff") is withdrawn. provider_revalidate_uat
  (apple_agx_firmware_provider.c, the provider's RevalidateFirmwareUat that wraps AdmissionFirmwareRevalidateUat) calls
  AppleAgxGfxHandoffRearm on provider->Handoff. That handle is &runtime->Handoff (backend_platform_windows.c:9546). The analysis
  read only the Windows primitive.
- EXP3052 (KIT-H1RWT): ASCT_VERDICT C1. write_reached True, 74 CPU_STATUS samples all 0x40, no POP. C2 and C3 are rejected.
- CPU_STATUS 0x40 by source: bit 6 is unnamed. m1n1 proxyclient hw/asc.py names RUNNING 0, STOPPED 1, IRQ_NOT_PEND 2 /
  FIQ_NOT_PEND 3 ("guess") and IDLE 5. By m1n1's is_running() (= not STOPPED) the CPU was running.
- Inbox control 0x24401 against 0x28801: both EMPTY, RPTR = WPTR. Only the ring position differs; it does not matter.
- The fix group (gpu/rtkit-warm-wake, design H1-WARM-WAKE-C1-FIX.md) therefore consists of the IOP power wake after RUN and no
  RUNNING wait on the warm path; the handoff re-arm already exists.

## 2026-12-02 correction: CPU_STATUS was 0x28, not 0x40 (affects the EXP3052 lines above; the verdict C1 is unchanged)
- The raw record (EXP3052 evidence/tdrh1/fulllog-drill.log, ASCT ev 14-87) reads `kind=2 off=0x48 val=0x28` in all 74
  samples after the RUN set.
- agx_asct_verdict.py printed the value set as a decimal Python list (`status_values=[40]`), which was read as 0x40. Bit 6 and
  "unnamed" were therefore never observed. The tool now prints hex, with a test on that real record.
- 0x28 = bit 3 + bit 5. By m1n1 proxyclient hw/asc.py: bit 5 IDLE; bit 3 FIQ_NOT_PEND ("guess"); RUNNING (0) and STOPPED (1)
  clear.
- Reading: after RUN, the IOP CPU sits IDLE (waiting) rather than reset or stopped. That is the expected state of a quiesced
  RTKit that waits for a message. C1 (wake missing) now fits better, and the C1 fix (wake message right after RUN, refuse only
  STOPPED) is unchanged.
- The second C1 clause (RUNNING bit 0 = 0 while quiesced) stays NOT_SAMPLED.
