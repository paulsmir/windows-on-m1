# Camera privacy contract (AppleIsp, J313)

**Revision 2, 2026-11-19, at main-line commit `91f27976` (driver 0.10).**

- The first independent review was **FAIL**: `review-webcam-privacy-20261119.md` in the architect's notes. Its code findings P1–P8 are fixed (§12).
- This revision **needs a second independent review**. The S2 run (the first `CH_START`) stays blocked until that review's verdict is recorded in §13.

**The rule.**
- Microsoft Learn `stream/camera-privacy-controls` (read 2026-11-17, cited in DESIGN.md §3.1): "HLK requires that a visible indicator LED be ON when the ISP is capturing sensor data."
- The project rule is stricter: the camera must never capture without the hardware indicator.

**Evidence classes used below:**
- **OBS EXPnnnn** — observed on hardware in that run;
- **SRC** — read in source;
- **ENF** — enforced by this driver's code, with the test that pins it;
- **UNMEASURED** — expected, not yet observed;
- **HYP** — hypothesis.

## 1. The indicator: what is known

- **SRC (DESIGN.md §2.5).** The sensor's supplies, reset, I2C and MIPI receiver belong to the ISP firmware. Neither the Asahi driver nor the device tree has a host-side regulator, GPIO or LED for the camera. **No source read so far names a host-controllable indicator, and this driver has no code that drives one.**
- **SRC (comment only).** m1n1 labels `CH_START` "green light" and `CH_STOP` "no more green light".
- **OBS EXP2740.** Firmware booted; the sensor was queried (`CONFIG_GET`, `CH_INFO_GET`, then `CH_STOP` + `BUFFER_RETURN` on a channel that never started). Pavel observed the indicator **dark** from 18:14:50 to 18:16:00 local.
- **HYP (U7).** The firmware switches the sensor supply, and with it the indicator, at `CH_START`/`CH_STOP`.

So the guarantee has two halves:
- **(H)** the coupling of indicator and sensor, which only hardware can prove (§10);
- **(D)** driver invariants, which make the sensor channel run only in the state in which (H) is to be proven, and which let no pixel out otherwise (§3).

## 2. States: sensor and indicator

| State | Firmware | Sensor channel | Pixels can reach a client | Indicator | Evidence |
|---|---|---|---|---|---|
| Not started, D3, removed, after any failure | off (ASC halted, ISP domains off) | off | no | dark | **UNMEASURED**, except the detection row |
| `AispStart` detection (seconds, once per start) | running | queried, never started | no | dark | **OBS EXP2740** |
| S1a2 / S1b runs (detection + interrupt path) | running | as detection | no | dark | **UNMEASURED** (S1a2/S1b sheets) |
| Pin ACQUIRE, plan sent: CONFIGURED (also the S2a hold) | running | configured, not started | no: frame buffers are not posted | dark | **UNMEASURED** (S2a) |
| `CH_START` acked: STREAMING | running | streaming | **yes, only this row** | lit | **UNMEASURED** (S2) |
| Teardown: `CH_STOP` … power off | running → off | stopping → off | no | dark after `CH_STOP` | **UNMEASURED**; time to dark: HW-MEASUREMENTS B7 |
| DART fault while streaming | running until the fault teardown | streaming until `CH_STOP` | no (FAULT never delivers) | lit until teardown, then dark | **UNMEASURED** |
| Quiesce timed out (core WEDGED) | ASC **halted** (`CONTROL = 0`), memory leaked | off | no | dark | **UNMEASURED** |
| Guest bugcheck while streaming (§8) | keeps running until m1n1 resets the machine | may keep streaming into DMA pages | no client | lit until the reset (if H holds) | **UNMEASURED** |

## 3. Driver invariants

| # | Invariant | Where | Evidence |
|---|---|---|---|
| D1 | `CH_START` is sent only in CONFIGURED **and** with a client holding the pin. Any other attempt is refused, recorded, and never written to the ISP. | core `aisp_cmd_allowed` in `AispHwSendCommand` | **ENF** `test_privacy_gate_and_formats` (every state × client × opcode) |
| D2 | No pixel is read outside STREAMING, and none from a buffer the firmware did not mark rendered. | `aisp_frame_disposition` in the DPC; `aisp_stream_may_deliver` in `AispCopyReadyFrame` under the stream lock | **ENF** `test_stream_exhaustive`, `test_buffers_and_frames` |
| D3 | Frame buffers are posted only in STREAMING; CONFIGURED posts metadata only. | `SubmitBuffers` | code review (first review: TRUE) |
| D4 | Every power-up, start, stop and failure goes through the core session sequencer (`aisp_session.c`). A failure after power-on powers off. A failure after the service model entered RUN shuts down. Every failure after the firmware booted — including a frame-submit failure after the `CH_START` ack, on the start and on the resume path — sends `CH_STOP` + `BUFFER_RETURN`, scrubs and shuts down. Stop (pin stop, pin close, D3, PnP stop/remove, DART fault) does the same. | `AispHwPowerUpAndBoot`, `AispHwStartStream`, `AispHwStopStream` → `aisp_session_*` | **ENF** `test_session_sequencer` (failure at every step, both modes), `test_stream_teardown` |
| D5 | If the teardown cannot drain (WEDGED), the coprocessor is still halted (`CONTROL = 0`) and the frame pages are zeroed. | `AispHwShutdown` | **ENF** `test_svc_model`; source check `test_frame_copies_scrubbed_and_setfile_states` |
| D6 | A DART fault ends delivery at once (FAULT), then tears the channel down by itself at PASSIVE (`AispFaultWork` → D4). The acquisition is cleared, so there is no automatic restart, and the pin reports `STATUS_DEVICE_HARDWARE_ERROR`. **HYP:** how KS surfaces that status to the client is not yet observed. | ISR → DPC → work item | **ENF** `test_dart_errors`, `test_stream_teardown`, `test_session_sequencer` (stop) |
| D7 | No LED, GPIO, torch, power or debug command is built. There is no firmware-command, MMIO or DMA pass-through, and no private property set: the only user-mode interface is the KS pin. | `aisp_cmd.c` plans; `pin.c` dispatch | code review (first review: TRUE) |
| D8 | Whether a build can start the sensor channel is a **build flag**, and the safe value is the default. Stage 0/1 builds have no pin. A stage-2 build is `AISP_NO_CH_START` (cannot construct `CH_START`) unless built with `-NoStart 0`. Start-capable artifacts are marked in PACKAGES.json as blocked until the S2 review passes. | vcxproj, `build-offline.ps1`, `hw.c` `StreamChStart` | **ENF** `test_safe_build_is_the_default`, `test_ch_start_only_outside_s2a_and_isr_dpc_only_in_stage2`, `test_start_capable_artifacts_blocked_before_privacy_review` |
| D9 | The firmware boots only from the iBoot-loaded pages of this boot (ICFG segments), behind this boot's DAPF. | `ReadMachineContract`, `DapfProgram`, `aisp_dapf_check_machine` | **ENF** `test_dapf_idap`, `test_machine_contract` |
| D10 | The power window equals the use window: the ISP is powered only during detection, between pin ACQUIRE and STOP, and in the resume restart of §6. A fault has no exception (D6). | `AispSetPower`, pin state, D4 | code review + D4 tests |

**What the driver refuses** (fail closed, with a receipt):
- an unknown SoC or sensor;
- a machine contract that is not filled;
- a DAPF entry 0 different from ICFG text (`0x206`), or overlapping guest RAM;
- a parent power domain that is off;
- a DAPF read-back mismatch;
- a locked DART;
- `CH_START` outside D1;
- any frame outside D2;
- a second pin on the device (`STATUS_DEVICE_BUSY`, under StateLock, §11).

**Not a refusal: the setfile (§9).**

## 4. Where frames can exist, and for how long

| Place | Holds | Cleared | Evidence |
|---|---|---|---|
| Firmware DMA frame pages (4 × NV12, DART-mapped) | frames the firmware renders, STREAMING only (D3) | zeroed after the ASC halt at **every** shutdown, including WEDGED; freed after drain | **ENF** source check |
| `Staging[0..1]` (non-paged pool) | at most the 2 newest delivered frames, while STREAMING | zeroed in the sequencer's scrub at every teardown; `ReadyFrame = -1` at every stop | **ENF** `test_session_sequencer` (scrub before shutdown) + source check |
| KS stream buffers | delivered frames | owned by the client and KS, not by this driver | — |
| The client's process and files | whatever the client keeps | not the driver's. The S2 capture tool writes to one named guest folder (S2 sheet), deleted by the bench after the verdict and never put into tracked files | run-sheet rule |
| Crash dump of a bugcheck while streaming | may contain Staging and DMA pages | dumps of camera runs stay on the bench Mac (`.local`), are never tracked, and are deleted after analysis | run-sheet rule |
| m1n1 / host (§7) | can read all guest memory | — | trust boundary |

## 5. Identifiers and receipts

- The registry receipt (`Device Parameters`) holds counts, status codes and versions.
- **Sensor serial:** never written, nor a hash of it. Only `AispSensorSerialRead` (0/1) and `AispSensorSerialLength` are recorded. **ENF** `test_receipts_carry_no_identifiers`.
- Firmware physical addresses (`AispFwTextPhys`/`AispFwDataPhys`) and register snapshots: only in the diagnostic build (`AISP_DIAG`). **ENF**, same test.
- `AispSensorVersion` (0x248) identifies the sensor model, not the unit.

## 6. Resume

- If a client still holds the pin (`ClientAcquired`) when the system returns to D0, a work item restarts the stream **without a new user action**. KS does not replay STOP→ACQUIRE after resume.
- It re-checks everything under StateLock, uses the same `AispHwStartStream` (D4 on failure), and the D1 gate still applies.
- After a DART-fault teardown the acquisition is cleared, so there is no restart.
- **UNMEASURED:** the indicator across suspend and resume (S3, HW-MEASUREMENTS B9).

## 7. Hypervisor and host boundary

- On the bench, m1n1 runs at EL2, and the host reaches the machine over the USB proxy. Both can read and write all guest memory, including the frame pages and Staging. The driver cannot protect against EL2.
- On this machine the owner runs both sides.
- Pixels never travel to the host by this driver's design. No m1n1 feature for the camera maps, copies or logs frame memory: the S1b image adds interrupt routes only (`HV_STAGE2_OWNER_CAMERA_MAX 0`).

## 8. Bugcheck while streaming

- Windows stops; the ISP firmware does not. It keeps rendering into its DMA pages, and the sensor keeps streaming, until m1n1 resets the machine (bench: self-return about 17 s).
- If (H) holds, the indicator stays lit for that time. That is consistent with the rule, because the indicator shows the sensor is on.
- Frames in memory at that point can appear in the crash dump (§4).
- **UNMEASURED.**

## 9. Setfile (calibration)

- Optional: the user's own file from their macOS, in `%SystemRoot%\System32\drivers\AppleIsp\`.
- `AispSetfileState`:
  - 0 absent;
  - 1 loaded;
  - 2 present but malformed — refused by `aisp_setfile_check`; the read buffer is zeroed and the stream runs **uncalibrated**;
  - 3 read error.
- The setfile changes image tuning, not what is captured or when.
- **ENF** source check `test_frame_copies_scrubbed_and_setfile_states`.

## 10. OS access control, kill switch, Windows indicator

- **OS access control:** apps reach the camera through Frame Server / Media Foundation / DirectShow on the KS pin. Windows' camera privacy settings (per app, and for desktop apps) are enforced by the OS above the driver. The driver neither implements nor can bypass them. **Not verified tonight:** which settings apply to which client type.
- **Kill switch / shutter:** J313 has none. `KSPROPERTY_CAMERACONTROL_PRIVACY` is not exposed (DESIGN.md §3.1).
- **Windows "camera in use" indicator:** OS UI for Frame Server clients. It is not part of this contract.

## 11. Build matrix

| Build | Flags | Can start the sensor channel | Receipts | Bench now |
|---|---|---|---|---|
| Stage 0 | — | no (no MMIO) | contract only | yes |
| Stage 1 (+ diag, + irq) | `AppleIspStage=1` (`Diag`, `Irq`) | no (no pin) | + boot; diag: registers, physical addresses (stay on the bench Mac, never tracked) | yes, with the indicator watched. Indicator for 0.10.1.x: **not observed** (EXP2740 = 0.7.1.1 only) |
| Stage 2 **default** = S2a | `AppleIspStage=2`, NoStart=1 | **no**: `CH_START` is never constructed | + stream counters; diag as above | yes, with the indicator watched. Indicator for 0.10.2.x: **not observed** |
| Stage 2 start-capable | `AppleIspStage=2 -NoStart 0` | yes, through D1 only | as above | **no**: blocked until the second review passes (PACKAGES.json `bench`) |

**P8, pin creation.**
- KS serializes pin creation per filter **instance** (the filter control mutex; Microsoft Learn "Filter Control Mutex in AVStream", recalled, not re-read tonight).
- Every open of the filter interface creates a filter instance, so two pins of one device can be created concurrently. `PinCreate` therefore checks and sets `dev->Pin` under StateLock, with the same lock order as `PinSetDeviceState`.

## 12. First review: findings and fixes (`91f27976`)

| Finding | Fix | Test (RED first) |
|---|---|---|
| P1 start failure after the ack left STREAMING | core sequencer, D4 | `test_session_sequencer` |
| P2 svc-boot failure left the domains on | sequencer: power off | `test_session_sequencer` |
| P3 a fault waited for the client | `AispFaultWork` teardown, device error | D6 tests |
| P4 start-capable default | NoStart=1 default; registry `bench` status | `test_safe_build_is_the_default`, registry test |
| P5 serial and physical addresses in the receipt | serial read/length only; addresses diag-only | `test_receipts_carry_no_identifiers` |
| P6 frame residue | scrub Staging; zero DMA pages after the halt | `test_frame_copies_scrubbed_and_setfile_states` |
| P7 malformed setfile indistinguishable | `AispSetfileState` | same test |
| P8 unlocked pin check | StateLock | code review |

## 13. Second review

To be done by another line before S2.

**Checklist:**
- D1–D10 against `91f27976`;
- no path to `AispHwStartStream` or `aisp_cmd_ch_start` other than pin ACQUIRE and the resume work item;
- every function that can leave the ISP powered is covered by D4/D5;
- §4–§11.

Verdict: *(pending)*.
