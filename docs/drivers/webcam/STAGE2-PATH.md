# Camera stage 2: protocol, frame path, driver model, start/stop

Status: offline, 2026-11-19, at main-line commit `5cd17f32`. It builds on STAGE2-PLAN.md, which says what to run and when. This file says what the code does and what is host-tested.

Labels: **OBS** = observed on hardware, **SRC** = from source, **HYP** = hypothesis.

## 1. Driver model: AVStream minidriver (decision unchanged)

The decision and its Microsoft citations are in DESIGN.md §3 and §3.1 (Microsoft Learn `stream/avstream-overview`, `stream/frame-server-custom-media-source`, `stream/dmft-design`, `stream/camera-privacy-controls`, read 2026-11-12 and 2026-11-17).

- An **AVStream (KS) minidriver** under ks.sys, with one filter and one video capture pin. It registers `KSCATEGORY_CAPTURE`, `KSCATEGORY_VIDEO` and `KSCATEGORY_VIDEO_CAMERA`.
- Microsoft calls this the "standard camera driver model" for MIPI cameras: the vendor implements its own AV Stream miniport. PnP and power come from the AVStream framework.
- Frame Server, Media Foundation and DirectShow consume the pin without user-mode glue. A Device MFT stays optional: its inputs must equal the KS pins, so it cannot replace them.
- **Rejected:**
  - a custom media source with a stub driver. DMA, the DART, interrupts and firmware IPC would still need a kernel driver, plus a private user↔kernel interface;
  - inbox UVC (not USB).
- **Format:** NV12 1280×720 first (the native ISP output, and Microsoft's recommended DMFT output). One fixed range, `AISP_FIXED_FORMAT`.

## 2. Firmware IPC (SRC Asahi `isp-fw.c`, `isp-ipc.c`, `isp-cmd.c` read for behaviour; core `aisp_*`)

**OBS EXP2740:** 7 channels after stage 1; the sensor answered `CH_INFO_GET` with version 0x248.

| Channel | Direction | Served by | Purpose |
|---|---|---|---|
| IO (commands) | host → fw | `AispHwSendCommand`, polled under `CommandLock` | every `CISP_CMD_*`. Acked by the slot; the firmware status word is not read (Asahi does not read it either) |
| BUF_H2T | host → fw | `SubmitBuffers` | buffer lists (`aisp_bufx_pack`): metadata pool always, frame pool only in STREAMING |
| BUF_T2H | fw → host | DPC `AispHwServiceRings` | returned buffers (`aisp_bufx_decode`), the `rendered` flag, reply |
| SHAREDMALLOC | fw → host | work item / command pass (`ServiceRingsPass`) | firmware heap requests: map new IOVA (`aisp_iova_alloc` + DART map) or acknowledge free |
| TERMINAL | fw → host | the same pass | firmware log lines, acknowledged |
| (two more) | — | — | listed by the channel table, not served (as Asahi) |

**Service model.** Core `aisp_svc` has one token for ring and map service, single-flight work, and a bounded drain with WEDGED/leak on timeout. `test_svc_model` explores every reachable state.

**Command order for a stream** (core `aisp_plan_session_start` + `aisp_plan_capture`, Asahi order; `test_commands`, `test_plan_invariants`):
1. Session: `PRINT_ENABLE`, `SET_ISP_PMU_BASE`, `SET_DSID_CLR_REQ_BASE`, the clock-scratch command, `START`.
2. Capture: `FLICKER_SENSOR_SET`, optional setfile load (`CH_SET_FILE_LOAD`), `LPDP_HS_RECEIVER_TUNING_SET` where the SoC has LPDP, `SBS_ENABLE`, `CAMERA_CONFIG_SELECT`, `BUFFER_RECYCLE_MODE_SET` (EMPTY_ONLY), `BUFFER_RECYCLE_START`, crop, `OUTPUT_CONFIG` (NV12, strides), `PREVIEW_STREAM_SET`, CNR, MBNR, AE (metering, stability, frame-rate max/min), `SIF_PIXEL_FORMAT_SET`, the temporal-filter and motion-history commands, buffer-pool configuration.
3. Buffers: metadata only.
4. **`CH_START`**, the only command admitted only with an acquired client (§5).
5. Buffers: frames.
6. Stop: `CH_STOP`, `BUFFER_RETURN` (`aisp_plan_capture_stop`), then `SUSPEND` and power down. **OBS EXP2740:** detection sends the same pair on a channel that was never started, and the firmware accepted it.

## 3. Frame path

```
sensor --MIPI--> ISP (firmware renders NV12 into a frame-pool buffer, DART-translated)
  -> BUF_T2H message --doorbell--> AIC 246 --m1n1 route--> vINTID 246
  -> AispIsr: ack mbox_irq_status, count, queue DPC
  -> AispDpc -> AispHwServiceRings: decode the returned list;
       metadata -> resubmittable
       frame    -> aisp_frame_disposition(stream, rendered):
                   DELIVER only in STREAMING and rendered -> copy into Staging[w], ReadyFrame = w
                   otherwise DROP (FramesDropped++), pixels never read
  -> KsPinAttemptProcessing -> pin Process -> AispCopyReadyFrame (again: STREAMING only)
  -> KS stream pointer -> Frame Server / MF / DirectShow client
```

- Pixels stay in the guest. The first stage-2 test client is `aisp-capture.exe`, writing a guest-local file.
- The staging copy decouples the KS buffer from the firmware buffer, so a buffer goes back to the firmware without waiting for the client.
- Host-tested: `test_buffers_and_frames`, `test_stream_exhaustive` and `test_privacy_gate_and_formats` (the disposition is exhaustive over states × rendered).

## 4. Start and stop: the indicator's meaning at each point

The LED wiring is **not known** (U7). The working hypothesis is that the firmware switches the sensor supply at `CH_START`/`CH_STOP`; m1n1 comments those commands "green light" and "no more green light". The middle column is what the hypothesis predicts; the right column is what each run checks.

| Point | Driver state / stream state | Sensor (HYP U7) | Indicator expected | Proven by |
|---|---|---|---|---|
| Device started, idle | firmware off, ISP domains off | off | dark | EXP2740 (stage 1) |
| Detection at start | firmware READY, no channel started | probed (`CH_INFO_GET`) | dark | **EXP2740: observed dark** |
| S1b | as detection + interrupts | as detection | dark | S1b run |
| Pin STOP→ACQUIRE | boot, session start, capture plan: **CONFIGURED** | configured, not streaming | dark | **S2a** (0.8.2.5 holds CONFIGURED for 2 s) |
| `CH_START` acked: **STREAMING** | frames delivered | streaming | **lit** | S2 (attended) |
| Pin → STOP, D3, surprise removal, failure | `CH_STOP`, `BUFFER_RETURN`, `SUSPEND`, ASC halt, domains off | off | dark | S2 |
| DART fault mid-stream | stream → **FAULT** (no delivery), then the same teardown at the next stop | off after teardown | dark after teardown | `test_stream_teardown`; hardware only if a fault occurs |

If S2a shows the indicator lit while CONFIGURED, the indicator follows sensor configuration, not `CH_START`. That is a privacy finding, and PRIVACY.md §4 decides what changes.

## 5. Host tests added tonight (RED → GREEN)

| Test | Contract | RED evidence |
|---|---|---|
| `test_dart_errors` (core) | the DART fault registers per generation (t8020/t6000 ERROR 0x40, ADDR 0x50/0x54; t8110 0x100, 0x170/0x174; FLAG bit 31); a clean instance is never written; a latched one is recorded once and cleared by write-back | did not compile on `4a140d2e` (no such fields) |
| `test_stream_teardown` (core) | CONFIGURED, STREAMING, STOPPING and FAULT need `CH_STOP` + `BUFFER_RETURN` + shutdown; the walk back to IDLE uses only accepted events; FAULT never delivers | did not compile on `23528973` (no such functions) |
| `test_ch_start_only_outside_s2a_and_isr_dpc_only_in_stage2` (contract, source level) | the single `CH_START` construction sits in the `#else` of `AISP_NO_CH_START`, and no other driver file builds one; the ISR queues its DPC only in stage 2 | failed on `c7046e1c`'s `hw.c` |
| `test_inf_driver_version_equals_versioninfo` (extended) | `FILEVERSION` and the INF `TimeStamp` both use `AISP_VARIANT` (diag + 2·irq + 4·nostart) | — |

Suites: protocol suite 1780 checks OK, contract suite 15 OK. Builder (WDK 26100, `/W4 /WX`, code analysis with C6262 at 4096 bytes):
- stage 0;
- stage 1;
- stage 1 diag irq;
- stage 2 diag;
- stage 2 diag nostart.

All five build clean.

## 6. What cannot be finished without hardware

See PRIVACY.md §6 and the measurement list in the morning report. In short:
- the interrupt delivery count (S1b);
- the firmware's SHAREDMALLOC pattern and the CONFIGURED behaviour (S2a);
- the frame cadence and the `rendered` flag;
- the stride the firmware actually writes;
- the indicator at each row of §4.
