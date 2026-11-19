# Camera privacy contract (AppleIsp, J313)

Status: on paper, 2026-11-19, at main-line commit `5cd17f32`. **This contract gets its own review before any frame leaves the device**: the S2 run (the first `CH_START`) is blocked until the review's verdict is recorded at the end of this file.

The rule this serves (Microsoft Learn `stream/camera-privacy-controls`, cited in DESIGN.md §3.1): "HLK requires that a visible indicator LED be ON when the ISP is capturing sensor data." The project rule is stricter: the camera must never capture without the hardware indicator.

## 1. What is and is not known

- **SRC.** The sensor's supplies, reset, I2C and MIPI receiver belong to the ISP firmware. Neither Asahi nor the device tree has a host-side regulator, GPIO or LED for the camera (DESIGN.md §2.5).
- **SRC, comment only.** m1n1 labels `CH_START` "green light" and `CH_STOP` "no more green light".
- **OBS EXP2740.** With the firmware booted and the sensor queried (`CONFIG_GET`, `CH_INFO_GET`, then `CH_STOP` + `BUFFER_RETURN` on an unstarted channel), Pavel observed the indicator **dark**.
- **Not known (U7).** What drives the indicator. Hypothesis: the sensor supply that the firmware switches at `CH_START`/`CH_STOP`.

So the driver cannot itself light the indicator; nothing in the machine gives it a way to. The guarantee therefore has two halves:
- **(H)** the hardware/firmware coupling of indicator and sensor, which hardware must prove (§5);
- **(D)** driver invariants that keep the sensor from streaming outside the states in which that coupling was proven, and that never let a pixel out otherwise.

## 2. States in which the sensor can be powered or streaming

| Device / firmware | Stream state | Firmware running | Sensor channel | Pixels can reach a client | Indicator (H, to prove) |
|---|---|---|---|---|---|
| Not started, D3, removed, after any failure | — | no (ASC halted, ISP domains off) | off | no | dark |
| `AispStart` detection (seconds, once per start) | IDLE | yes | probed, never started | no | dark (**OBS EXP2740**) |
| Pin ACQUIRE, plan sent | CONFIGURED | yes | configured, not started | no: frame buffers are not even posted | dark (S2a to prove) |
| `CH_START` acked | STREAMING | yes | **streaming** | yes, only this row | **lit** (S2 to prove) |
| Pin STOP / D3 / failure, teardown running | STOPPING | yes until halt | stopping | no | dark after `CH_STOP` |
| DART fault | FAULT | yes until the next stop | possibly streaming | no (FAULT never delivers) | lit until teardown (H) |
| Quiesce timed out | (core WEDGED) | ASC **halted** (`CONTROL = 0`), memory leaked | off (no firmware) | no | dark |

**Who can enter STREAMING.** Only `PinSetDeviceState` STOP→ACQUIRE, from a KS client that opened the pin, and the resume work item, which re-checks the same client flag. Detection, power-up, S1b and S2a builds never build `CH_START` (§3).

## 3. Driver invariants (D), each with its enforcement

| # | Invariant | Where | Test |
|---|---|---|---|
| D1 | `CH_START` is sent only in CONFIGURED **and** with a client holding the pin. Any other attempt is refused, recorded, and never reaches the ISP. | core `aisp_cmd_allowed`, checked in `AispHwSendCommand` before the ring write | `test_privacy_gate_and_formats` (every state × client × opcode) |
| D2 | No pixel is read outside STREAMING, and none from a buffer the firmware did not mark rendered. | core `aisp_frame_disposition` in the DPC; `aisp_stream_may_deliver` again in `AispCopyReadyFrame` under the stream lock | `test_stream_exhaustive`, `test_buffers_and_frames` |
| D3 | Frame buffers are posted only in STREAMING; CONFIGURED posts metadata only. | `SubmitBuffers` | review (Windows code) |
| D4 | Every exit from CONFIGURED/STREAMING/STOPPING/FAULT sends `CH_STOP` + `BUFFER_RETURN`, `SUSPEND`, halts the ASC and powers the ISP-local domains off. The exits: pin stop, D3, PnP stop/remove, start failure, DART fault. | `AispHwStopStream` (core `aisp_stream_needs_teardown`) + `AispHwShutdown` | `test_stream_teardown`, `test_svc_model` |
| D5 | If teardown cannot complete (WEDGED), the coprocessor is still halted: `CONTROL = 0`, no firmware, no sensor. | `AispHwShutdown` | `test_svc_model` |
| D6 | A DART fault stops delivery immediately (FAULT) and leads to D4 at the next stop. | ISR → DPC; core `aisp_dart_service_errors` | `test_dart_errors`, `test_stream_teardown` |
| D7 | No LED, GPIO, torch, power or debug command is built. No firmware-command, MMIO or DMA pass-through exists towards user mode. The command set is the fixed plans plus `CH_START`. | `aisp_cmd.c` plans; no IOCTL beyond KS | review |
| D8 | Diagnostic and test builds cannot start the sensor channel: stage 0/1 builds have no pin, and the S2a build (`AISP_NO_CH_START`) never constructs `CH_START`. | compile-time | `test_ch_start_only_outside_s2a_and_isr_dpc_only_in_stage2` |
| D9 | The firmware boots only from the iBoot-loaded pages of this boot (ICFG segments), behind this boot's DAPF. No other code reaches the ISP. | `ReadMachineContract`, `DapfProgram`, `aisp_dapf_check_machine` | `test_dapf_idap`, `test_machine_contract` |
| D10 | The power window equals the use window: the ISP is powered only during detection and between pin ACQUIRE and STOP. D0 without a client leaves it off. | `AispSetPower`, pin state | review |

**Refusals** (the driver fails closed and writes a receipt):
- an unknown SoC or sensor;
- a machine contract that is not filled, or a DAPF entry 0 different from ICFG text (`0x206`) or overlapping guest RAM;
- a parent power domain that is off;
- a DAPF read-back mismatch;
- a locked DART;
- `CH_START` outside D1;
- a malformed setfile (streams uncalibrated);
- any frame outside D2.

## 4. If the hardware contradicts the hypothesis

| Observation | Meaning | Consequence |
|---|---|---|
| Lit in CONFIGURED (S2a) | the indicator follows sensor configuration, earlier than frames | Privacy holds (lit before frames). UX: lit during detection only if detection also configures. If it does (not so far: EXP2740 dark), move detection to the first pin open. |
| Lit during detection | the indicator follows ISP/firmware power | Privacy holds. UX: detection lights it at every start, so move detection to the first open. |
| **Dark while frames arrive (S2)** | the indicator does not cover capture | **Stop the camera line.** No release, no further stream run. Without a host-controllable indicator the driver cannot satisfy the rule. Investigate the firmware command set (macOS RE names `CISP_CMD_CH_POWER_CONTROL`), and decide with the owner. |
| Stays lit after stop | teardown incomplete, or the indicator is latched | Stop. Read the receipts (the teardown steps) before any further stream. |

## 5. Hardware proof required (H)

1. **S1b** (camera off): dark, as EXP2740. It proves nothing new about (H). It is attended until the observer control passes.
2. **S2a**: dark during CONFIGURED. This bounds when the sensor may power up.
3. **S2** (attended by rule): lit if and only if frames arrive; dark after stop; dark again after D3 and after a pin close. Pavel's eyes are the record. Once the observer control has passed, the phone series adds timestamps, and it must agree with him.
4. After S2, every stream run carries the observer verdict. "Observer invalid" means the run is not counted.

## 6. Measurements needed before the contract can be closed

- Indicator state at each row of §2 (S1b, S2a, S2).
- Whether the firmware sends any BUF_T2H frame message outside STREAMING. D2 drops it either way; this only measures whether it happens: `AispFramesDropped` in S2a must be 0.
- The time from `CH_STOP` ack to indicator dark (operator, or the phone series after its control).
- The behaviour on D3 while streaming and on surprise removal. These are S3 items; not before S2 has passed.

## 7. Review

To be done by another line before S2.

**Checklist:**
- D1–D10 against the code at the reviewed commit;
- that no other path reaches `AispHwStartStream` or `aisp_cmd_ch_start`;
- that every function which can leave the ISP powered is covered by D4/D5;
- the refusal list;
- §4.

Verdict: *(pending)*.
