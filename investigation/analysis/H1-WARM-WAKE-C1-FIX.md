# H1 warm restart: the C1 fix group (wake a quiesced IOP after RUN) - design (GPU line, 2026-12-02, offline)

Branch gpu/rtkit-warm-wake from db748b7bd. db748b7bd is the H1RD / H1RW package source: the STANDING 3022 lineage a7548c18a
plus the RTKit stop fixes and the drill receipt / refusal / read-entry. This is one package on its own, built when the builder
returns, and not folded into B23F.
Evidence labels: R = read in source, M = measured on hardware, H = hypothesis.

## Sources inspected
- Hardware:
  - EXP3049 H1RW drill receipts (kmd-receipts-drill.txt c62e846f...);
  - EXP3052 KIT-H1RWT trace (evidence/tdrh1/asct-record.txt, ASCT_VERDICT C1);
  - analysis H1RW-WARM-RESTART-CAUSE.md (ab36a91ec, dated note 4b9f368e0).
- Ours:
  - apple_agx_rtkit_session.c (StartCpuAndInitializeHandoff, CompleteManagementBootstrap, StopForRestart);
  - apple_agx_rtkit_boot.c (BootBegin sends IOP power 0x220, then HELLO / EPMAP / power acks);
  - apple_agx_asc_transport.c (WaitRunning, CPU_STATUS bits);
  - apple_agx_firmware.c (StartWarm, BootFromUatReady);
  - apple_agx_firmware_provider.c (provider_boot_asc, provider_revalidate_uat);
  - apple_agx_gfx_handoff.c (Initialize / Rearm);
  - backend_platform_windows.c (AdmissionFirmwareBootAsc, AdmissionPlatformRuntimeRestartOwned).
- m1n1:
  - src/rtkit.c: rtkit_boot (asc_cpu_start, then IOP_PWR_STATE INIT, then HELLO) and rtkit_sleep (SLEEP, then asc_cpu_stop);
  - src/asc.c: CPU_CONTROL 0x44, RUN = bit 4;
  - proxyclient/m1n1/hw/asc.py:
    - R_CPU_STATUS: RUNNING 0, STOPPED 1, IRQ_NOT_PEND 2 and FIQ_NOT_PEND 3 (both marked "guess"), IDLE 5;
    - is_running() = not STOPPED;
    - R_MBOX_CTRL: ENABLE 0, WPTR 11:8, RPTR 15:12, FULL 16, EMPTY 17, OVERFLOW 18, FIFOCNT 23:20.
- Asahi: drivers/gpu/drm/asahi.
  - gpu.rs init calls rtk.boot() once; regs.rs start_cpu sets CPU_CONTROL |= RUN.
  - The AGX firmware is never restarted in one boot, and CPU_STATUS is never read.
- Mu: not involved. The warm path touches no power state, firmware image or ACPI.
- Windows: no WDK interface change. The drill escape is the only caller; the TDR path is unchanged.

## Observed hardware contract (M)
- EXP3052, after the orderly warm stop (AP power 0x10, IOP power 0x10, RUN off and proven off by read-back):
  - the warm start's RUN write reached CPU_CONTROL (read-back bit 4 = 1);
  - CPU_STATUS then read 0x40 in all 74 samples, with RUNNING and STOPPED clear;
  - no message came from the firmware for 3 s (pops 0, outbox EMPTY);
  - the inbox was EMPTY: we sent nothing, because the cold protocol's RUNNING wait comes first.
- CPU_STATUS 0x40:
  - bit 6 is not named in any source we have (m1n1 asc.py names bits 0, 1, 2, 3, 5);
  - by m1n1's model the CPU counts as running, since STOPPED is clear;
  - our cold gate also requires RUNNING (bit 0), which this CPU never shows.
- Inbox control 0x24401 (EXP3049) against 0x28801 (EXP3052):
  - both have EMPTY set and FULL clear, with RPTR = WPTR (4 / 4 and 8 / 8);
  - the difference is only the ring position (how many AP messages passed since the pointers last wrapped);
  - it does not matter.

## Owning layer
- The KMD's shared RTKit session owns the warm start: CPU start, IOP power wake, management bootstrap.
- m1n1 is unchanged: it does not trap gfx-asc writes and reads RUN only as a broker precondition.
- The GFX handoff re-arm (latent item L1 of the analysis) is ALREADY implemented:
  - provider_revalidate_uat calls AppleAgxGfxHandoffRearm on the provider's handoff, which is &runtime->Handoff
    (backend_platform_windows.c:9546);
  - the analysis' L1 statement was wrong: it read only the Windows RevalidateUat primitive and missed the provider wrapper. A
    dated correction is appended to the analysis;
  - the fix keeps that re-arm and runs the handoff after the wake.

## Change (one group, three edits, cold path unchanged)
1. apple_agx_rtkit_session.c: new AppleAgxRtkitSessionStartCpuWarm.
   - Accepted only from StopComplete, with RUN proven off.
   - Steps:
     - set RUN;
     - one CPU_STATUS read, refused (RUN cleared again) if STOPPED is set; the value goes to WarmCpuStatus for the receipt;
     - the boot machine's first message, IOP_PWR_STATE INIT 0x220 as in m1n1 rtkit_boot, sent at once;
     - CPU ready;
     - GFX handoff initialize, as the cold path.
   - No RUNNING wait.
   - The per-start reset is factored out into AppleAgxRtkitSessionResetForStart and used by both starts.
2. CompleteManagementBootstrap:
   - when the boot machine has already begun (warm), it continues from AwaitingHello and does not send 0x220 again;
   - a begun machine in any other phase is refused;
   - the cold path always arrives with Begun clear, so it is unchanged.
3. backend_platform_windows.c AdmissionFirmwareBootAsc:
   - while FwRestartActive is set (only inside AdmissionPlatformRuntimeRestartOwned) it calls the warm start, otherwise the
     cold one;
   - receipt Wom1RtkitWarmCpuStatus added.

## Differences between the references and us
- m1n1 waits for HELLO right after the wake. We run the handoff and the root publish (provider_boot_asc) between the wake and
  the HELLO read.
  - A HELLO sent meanwhile waits in the outbox FIFO, which the bootstrap reads next.
  - If the woken firmware needs the handoff before HELLO, as a cold boot does, the order still holds: the handoff completes
    before we read HELLO. If it needs nothing, the HELLO is simply queued.
- Asahi has no counterpart (no restart).
- What C1 does not separate (dated note): "no wake message" and "CPU_STATUS gate valid only from reset" give the same trace.
  This group removes both.

## Tests (host, shared/tests/apple_agx_rtkit_session_test.c; RED -> GREEN shown by mutation)
- TestColdStartAfterOrderlyStopTimesOutOnAQuiescedIop: the EXP3049 / EXP3052 failure.
  - Cold primitive with CPU_STATUS 0x40: Timeout, nothing sent, RUN cleared.
- TestWarmStartWakesAQuiescedIopWithoutRunningWait:
  - stop in order, CPU_STATUS 0x40, warm start Ok;
  - RUN set, exactly one 0x220 on endpoint 0, WarmCpuStatus 0x40;
  - the bootstrap completes from HELLO, with 0x220 sent once in total and AP power on last.
- TestWarmStartRefusesAStoppedCpuAndAColdSession:
  - a session never stopped is refused before any register write;
  - STOPPED after RUN is refused, nothing sent, RUN cleared.
- Mutations:
  - re-sending 0x220 in the bootstrap fails "sent once";
  - dropping the STOPPED check fails the refusal assertion.
- The existing session tests (cold boot, stop, force-stop, crashlog) pass unchanged.
- Related suites pass: render platform stage, windows package, gfx handoff, backend runtime, firmware provider, TDR drill /
  reset quiesce, fw-restart drill receipt.

## Smallest falsifiable checkpoint (drill kit skeleton KIT-H1WW)
- One H1 drill cycle as EXP3052 with this package. Against EXP3052 the only variable is the package: the trace image
  m1n1-asct-91cbc47e and 'asctrace arm' stay, so the wake is observed.
- PASS:
  - H1W_VERDICT PASS (stop proven, restart complete);
  - the smoke in fresh processes PASS;
  - the trace shows the RUN set, then an INBOX write of 0x0060000000000220 on endpoint 0, then POPs.
- Expected readings if the wake works:
  - a HELLO pop;
  - Wom1RtkitHelloSeen 1;
  - the completed mask past ASC_RUNNING.
- FAIL readings:
  - no POP after the 0x220 within 3 s: the wake is not the answer, and the reset-needed class remains;
  - STOPPED at the single read: refused by design, no message sent.
- Recovery: as KIT-H1RWT (receipts, switch removal, candidate removal, cold standing boot on 9bddd9aa).

## 2026-12-02 correction: the EXP3052 CPU_STATUS value is 0x28, not 0x40
- The raw trace (ASCT ev 14-87) reads `val=0x28`. agx_asct_verdict.py printed the set in decimal ([40]), which was read as
  0x40, so the "bit 6, unnamed" lines above never held.
- 0x28 = IDLE (bit 5, m1n1 asc.py) + bit 3 (FIQ_NOT_PEND, "guess"); RUNNING and STOPPED clear: a quiesced RTKit CPU waiting.
- The change is unaffected: it refuses only STOPPED and sends the wake without a RUNNING wait. The host tests now use 0x28.
