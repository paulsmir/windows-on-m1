# Keyboard backlight + AppleInput — static audit (IRQL, locks, pageable code), 2026-11-17

## Tools available on the builder
- **Static Driver Verifier: not available.** Running the WDK's `sdv` target in the pinned WDK 10.0.26100.0
  prints: "Static Driver Verifier (SDV) is no longer included in the Windows Driver Kit and is no longer
  compatible with VS2022 and later". No SDV binaries are under `Windows Kits\10\tools`.
- **CodeQL: not installed.** It is not on PATH and not in `C:\codeql`, `Program Files`, the user profile or
  LocalAppData. The WDK ships only `tools\dvl` (Driver Verification Log), which consumes CodeQL results and
  does not run them.
- **Code Analysis (/analyze with DriverMinimumRules plus the WindowsPrefast/drivers plugins): runs on every
  build.**
  - AppleKbdBacklight: 0 warnings.
  - AppleInput had 6 long-standing warnings: C28172 ×5 and C6386 ×1. They are fixed in 09949850 (below), and
    both AppleInput builds now give 0 warnings.
  - Builder environment note: since 2026-11-17 the build's own INF verification step fails with "Unable to
    load DLL 'x86\InfVerif.dll'". On 2026-11-15 the same projects passed it. The .sys/.inf/.cat are still
    produced, and Inf2Cat itself works.
- Nothing was downloaded or installed. In place of SDV/CodeQL, this note is a manual audit of every
  callback path.

## AppleKbdBacklight (drivers/apple-kbd-backlight/windows)

One spin lock (`Context->Lock`, a WDFSPINLOCK) protects state and MMIO. There is no second lock, so lock
order cannot invert.

| Routine | Entered from | Max IRQL (why) | Locks | Paged? | IRQL-limited calls |
|---|---|---|---|---|---|
| `DriverEntry` | I/O manager | PASSIVE | — | INIT | WdfDriverCreate |
| `KbdblEvtDeviceAdd` | PnP | PASSIVE (EVT_WDF_DRIVER_DEVICE_ADD) | — | yes (`alloc_text PAGE` + `PAGED_CODE`) | WdfDeviceCreate, WdfDeviceOpenRegistryKey (PASSIVE) |
| `KbdblEvtPrepareHardware` | PnP | PASSIVE | — | yes | MmMapIoSpaceEx (≤ DISPATCH), registry via `KbdblLoadUserLevel` (PASSIVE), ACPI `KCFG` evaluation (PASSIVE, synchronous IOCTL to ACPI) |
| `KbdblEvtReleaseHardware` | PnP | PASSIVE | — | yes | MmUnmapIoSpace (≤ DISPATCH) |
| `KbdblEvaluatePsta` / `KbdblEvaluatePackage` (acpi.c) | D0Entry, PrepareHardware | PASSIVE | — | yes | synchronous IOCTL_ACPI_EVAL_METHOD, ExAllocatePool2(PAGED)/ExFreePoolWithTag |
| `KbdblEvtD0Entry` | power | PASSIVE (KMDF default: power-pageable device, no `WdfDeviceInitSetPowerNotPageable`) | Lock taken after the ACPI/PMGR work | no (takes the spin lock) | calls paged `KbdblEvaluatePsta` **before** taking the lock; `KbdblDriverPowerSet` (KeDelayExecutionThread, PASSIVE) without the lock |
| `KbdblEvtD0Exit` | power | PASSIVE | Lock only around stop and state | no | `KbdblDriverPowerSet` and `KbdblRecordFinalExit` (WdfRegistry*, ZwFlushKey: PASSIVE) after release |
| `KbdblEvtSelfManagedIoInit` | PnP | PASSIVE | — | no | PoRegisterPowerSettingCallback (PASSIVE), VhfCreate/VhfStart (PASSIVE) |
| `KbdblEvtSelfManagedIoCleanup` | PnP (removal) | PASSIVE | Lock around the power-reference decision | no | WdfTimerStop(wait = TRUE) (PASSIVE, not from the timer itself), PoUnregisterPowerSettingCallback, VhfDelete(wait = TRUE) |
| `KbdblEvtIoDeviceControl` | default queue, parallel, **not** power-managed | ≤ DISPATCH: the queue has no ExecutionLevel constraint, and AppleInput may send from its report path | Lock around state/MMIO read-back | no | WdfRequestRetrieve* (≤ DISPATCH), WdfWorkItemEnqueue (≤ DISPATCH), WdfTimerStart (≤ DISPATCH), WdfDeviceStopIdle(FALSE)/ResumeIdle (≤ DISPATCH) |
| `KbdblKeyboardActivity` | IOCTL | ≤ DISPATCH | Lock | no | WdfTimerStart, power reference |
| `KbdblEvtIdleTimer` | WDF timer (default: DPC) | DISPATCH | Lock | no | power reference (StopIdle(FALSE)/ResumeIdle ≤ DISPATCH) |
| `KbdblDisplayStateCallback` | Po power-setting callback | PASSIVE | Lock | no | power reference |
| `KbdblLampArrayGetFeature` / `SetFeature` | VHF async operation | ≤ DISPATCH (vhf.h) | Lock | no | VhfAsyncOperationComplete (≤ DISPATCH), power reference |
| `KbdblEvtPersistWork` | WDF work item | PASSIVE | Lock (copy only) | no | WdfDriverOpenParametersRegistryKey / WdfRegistryAssignULong (PASSIVE) |
| `KbdblApplyLocked` / `KbdblStopLocked` / `KbdblWritePlanLocked` | the callers above, with the lock held | DISPATCH | Lock held | no | MMIO only, and only when `in_d0 && !HardwareFault && OutputEnable` |
| `KbdblUpdatePowerReference` | IOCTL, timer, display callback, VHF, SelfManagedIoInit | ≤ DISPATCH | Lock for the decision only; framework calls are made outside it | no | WdfDeviceStopIdle(FALSE), WdfDeviceResumeIdle |

### Findings

1. **REAL, fixed (this commit): unbalanced `WdfDeviceResumeIdle` under a race.**
   - The old code set `HoldingPowerReference = TRUE` under the lock and called `WdfDeviceStopIdle` after
     releasing it.
   - A second caller on another CPU could then see "no light wanted", clear the flag and call
     `WdfDeviceResumeIdle` before the first caller's `StopIdle` ran.
   - Example: a VHF `SetFeature` at DISPATCH and an IOCTL or the display callback at the same moment.
   - The framework idle count then goes −1 → +0 instead of +1 → 0. That is the "ResumeIdle without
     StopIdle" error the KMDF verifier reports.
   - Fix: the decision moved into core `kbdbl_power_ref_decide`/`kbdbl_power_ref_acquired`.
     - No release is decided while an acquire is in flight.
     - The acquirer re-decides after its `StopIdle` returns, at most 8 passes.
     - A hardware fault still only blocks a new acquire, as before.
   - The cleanup path uses the same decision under the lock; before, it read the flag without the lock.
   - Regression test: `test_power_ref`.
   - Hardening after cross-review: `SelfManagedIoCleanup` sets `Removing` under the lock, and every later
     decision wants no light. An IOCTL that is still inside `StopIdle` at removal (the queue is not
     power-managed) therefore releases its own reference on the re-decide. Covered by the `test_power_ref`
     removal case and by the source test `test_removing_forces_no_light_wanted`. It covers the race order, StopIdle failure, fault and cleanup, plus
     every two-caller interleaving with the worst order. The framework count never goes negative and
     converges to the wanted state.
2. **NOT REAL: MMIO under the spin lock while the domain is gated.**
   - Every MMIO checks `in_d0` under the same lock.
   - D0Exit clears `in_d0` under the lock before the gate write, and D0Entry sets it after power-up.
   - So no CPU can touch the block while it is gated.
3. **NOT REAL: paged code at DISPATCH.**
   - The paged routines are DeviceAdd, PrepareHardware, ReleaseHardware and the two ACPI evaluators. They
     are reachable only from PnP and D0Entry callbacks, which run at PASSIVE on this power-pageable device.
   - D0Entry calls them before taking the lock.
4. **NOT REAL: registry access at raised IRQL.**
   - Level persistence goes through a work item.
   - The final-exit receipt is written from D0Exit (PASSIVE) after the lock is released.
5. **NOTE: `WdfDeviceStopIdle(FALSE)` from VHF callbacks** (DESIGN.md unknown 7). The WDK documents
   `WaitForD0 = FALSE` as callable at ≤ DISPATCH_LEVEL, and the VHF callbacks are ≤ DISPATCH. This was
   formerly listed as "to be confirmed by SDV"; SDV is not available, and the contract is satisfied as
   read.

## AppleInput (drivers/apple-input/windows)

How this section was produced:
- A separate read covered every callback path. I re-checked F2, F10 and the Code Analysis items against the
  source.
- The routine table for AppleInput (about 45 routines) is summarised below, not reproduced in full.

Facts from the source:
- **Execution model:**
  - The interrupt uses `PassiveHandling = TRUE` with `EvtInterruptWorkItem = AiTransportWorker` and has no
    DPC, so the whole receive path runs at PASSIVE. That path covers transport, SPI, capture record, the Fn
    filter, backlight sends and VHF submits.
  - The trackpad-init timer has `ExecutionLevel = Passive`.
  - The VHF GetFeature/SetFeature callbacks run at ≤ DISPATCH (vhf.h `EVT_VHF_ASYNC_OPERATION`). They take
    only the `FeatureLock` spin lock, around a struct copy and pure protocol calls.
  - Diagnostic/capture IOCTLs come through a default queue. Until 09949850 that queue had no ExecutionLevel
    set.
- **Locks:**
  - Nesting is only TransportLock → {CaptureLock, FrontendLock, passive interrupt lock, BacklightLock}.
  - FeatureLock (spin) is never nested.
  - No path takes TransportLock while holding another lock, so there is no lock-order inversion.
- **APIs:**
  - No `Zw*`, no `ExAllocatePool*`, no synchronous `WdfIoTargetSend*`, no `IoCallDriver`.
  - Registry access happens only in AddDevice (PASSIVE).
  - Backlight IOCTLs are sent asynchronously from the PASSIVE worker.

| # | Finding | Verdict | Action |
|---|---|---|---|
| F1 | `AiTrackpadCaptureRecord` takes a wait lock with a NULL timeout | NOT REAL: the only caller is the PASSIVE interrupt work item | — |
| F2 | capture IOCTLs (Arm/Read/Cancel/ReadDescriptor) take NULL-timeout wait locks, but the queue may dispatch at ≤ DISPATCH by contract | REAL as a contract gap (today's only sender is user mode, at PASSIVE) | **fixed 09949850**: the diagnostic queue has `ExecutionLevel = WdfExecutionLevelPassive`; test `test_diagnostic_queue_runs_at_passive` |
| F3 | `PAGED_CODE()` in 5 non-paged functions (Code Analysis C28172) | NOT REAL at run time (assertion only) | **fixed 09949850**: replaced with a PASSIVE comment; rule test `test_paged_code_only_in_paged_functions` covers both drivers |
| — | C6386 at the snapshot copy (`diagnostics.c`) | false positive: the size is chosen by `output_length` | **fixed 09949850**: explicit bound; test `test_snapshot_copy_is_bounded_by_the_output_length` |
| F4–F7, F9, F12–F15 | paged link start/stop, `WdfTimerStop(TRUE)` placement, FeatureLock, VHF IRQLs, async backlight send, registry, passive interrupt lock, `KeDelayExecutionThread` under a wait lock, BCrypt at PASSIVE | NOT REAL (contract cited for each one) | — |
| F8 | `VhfDelete(Wait = TRUE)` while TransportLock + FrontendLock are held, in D0ExitPreInterruptsDisabled | NOT a defect under the VhfDelete contract (any time, PASSIVE; AppleInput registers no EvtVhfCleanup and its VHF callbacks take neither lock, so there is no lock cycle; cross-review 2026-11-17). Sx with the keyboard published is not exercisable today | keep `Wait = TRUE`. `Wait = FALSE` is reserved per the VhfDelete documentation and must not be used. Falsifier: OPERATOR-SITTING part D once S0 low-power idle exists |
| F10 | the backlight request is created with `ParentObject = target`; a concurrent backlight removal deletes the target and its child request while the worker formats/sends it | **REAL** (narrow lifetime race) | **fixed 09949850**: the request is parented to the device, and the reference keeps the target handle valid; test `test_backlight_request_is_not_a_child_of_the_io_target` |
| F11 | link teardown (PnP unregister, work-item flush, BacklightLock, target close) ran in the WDFDEVICE `EvtCleanupCallback`, after the framework had cleaned up those child objects | **REAL** (cross-review 2026-11-17: KMDF cleans children up before the parent's cleanup callback) | **fixed**: registration in `EvtDeviceSelfManagedIoInit`, teardown in `EvtDeviceSelfManagedIoCleanup`, no device cleanup callback; a `BacklightLinkStopped` flag (under BacklightLock) stops a racing notification or open work item from publishing a new target; test `test_backlight_link_lives_between_self_managed_io_init_and_cleanup`. First introduced in ae9de816; the bench's working AppleInput (oem2, 857dde53) never contained it; it ran once, in the EXP2494 capture package (install, then removal) |
| F16 | unlocked diagnostics snapshot copies; `TransportQueue` reset in Stop without the interrupt lock | informational (a torn diagnostic snapshot only) | — |
