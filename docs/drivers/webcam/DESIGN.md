# J313 built-in camera under Windows — design

Status 2026-11-12: **offline design and implementation only. Nothing in this
document has run on the J313, the Windows guest, the m1n1 proxy or the
builder.** Hardware testing of new drivers waits for the GPU gate (GPU result
within 5 % of macOS, announced by the "Gravity Mark разница macOS" architect
session).

Evidence labels (AGENTS.md order): **OBS** reproducible hardware observation,
**SRC** current source, **SPEC** official documentation, **RE** macOS binary
reference, **HYP** explicitly unproven hypothesis.

## 0. Sources inspected

| Source | What it establishes |
| --- | --- |
| m1n1 `proxyclient/m1n1/hw/isp.py` (MIT) | ISP register map (ASC control/status, GPIO mailbox, IRQ, doorbell, power-cycle, DPE) |
| m1n1 `proxyclient/m1n1/fw/isp/{__init__,isp_base,isp_chan,isp_cmd,isp_opcodes,isp_vid}.py` (MIT) | complete working host driver: power order, tunables, 3-stage firmware handshake, 7 IPC rings, boot-args layout, SHAREDMALLOC, buffer exchange, 60+ opcodes with traced payloads, NV12 frame format, the 1280x720 stream sequence |
| m1n1 `src/isp.c`, `src/kboot.c` (`isp_init`, `dt_reserve_asc_firmware`, `dt_set_isp_fwdata`) | ISP revision register 0x1800000 = `0xb0090` on t8103; firmware heap top per system firmware (12.3/12.4: `0x1800000`, 13.5: `0x1000000`); iBoot-loaded firmware lives at ADT `segment-ranges`; Linux gets the heap as reserved memory |
| m1n1 `src/dart.c`, `src/pmgr.c` | t8020 DART PTE/TTBR/TCR/TLB-invalidate format; PMGR TARGET[3:0]/ACTUAL[7:4], 10 ms poll |
| m1n1 `src/hv_irq_routes.c`, `src/hv_vgic.c`; `proxyclient/m1n1/hv/__init__.py` | guest receives an AIC line only through a registered route (`aic_set_mask` on vGIC enable); all `/arm-io` MMIO ranges are mapped pass-through; PMGR hooks only for UART/ATC |
| Asahi `arch/arm64/boot/dts/apple/t8103.dtsi`, `t8103-pmgr.dtsi`, `t8103-j313.dts`, `isp-common.dtsi`, `isp-imx248.dtsi` (local reference tree) | ISP `@0x22a000000` (+mbox/gpio/mbox2), AIC 246; three DARTs `0x22c0e8000/0f4000/0fc000`, AIC 251; power domains `ps_isp_sys` (pmgr+0x400, parent `ps_rmx` +0x350 shared with display) and `ps_isp_set0..12` (+0x4000..0x4060); `apple,dart-vm-size = 0xa0000000`; J313 sensor IMX248 with six presets, temporal filter off |
| Asahi `drivers/media/platform/apple/isp/*` | **not read**: the local reference is a blob-less partial clone and reading it needs a fetch (download). Asked as an open decision. The m1n1 Python driver covers the same protocol. |
| macOS 15.7.8 kernelcache (local, strings only) | `AppleH13CamIn` exists; further commands (`CISP_CMD_POWER_DOWN`, `CISP_CMD_SUSPEND`, `CISP_CMD_CH_POWER_CONTROL`, ...) and a setfile path (`ISP_LoadSetfile_gated`, `SendSetfileToFirmware`) — RE, no claims beyond names |
| `config/j313-guest-layout.json`, `drivers/storage/appleans/common/ans_direct.h`, `investigation/ans/ANS_DMA_ADMISSION_CONTRACT.md` | guest DMA view: identity RAM `0x818000000..0xa00000000`, low window IPA `0x100000` backed at `0x8a0100000`; RAM-LOW below the m1n1 image mapped identity |
| Mu `Platform/MacBookAirMid2020Pkg/AcpiTables/*` (main checkout, read-only) | existing HIDs APPL0001 input, APPL0002 GPU; APPL0003 is AppleAns; no camera device; ADT parser `AppleDTLib` exists |
| SDK 10.0.26100 `ks.h`, `ksmedia.h` (local) | KS descriptors, `KSCATEGORY_CAPTURE/VIDEO/VIDEO_CAMERA`, `KS_DATARANGE_VIDEO`, `KSPROPERTY_CAMERACONTROL_PRIVACY` |
| Microsoft Learn: `stream/avstream-overview`, `stream/uvc-camera-implementation-guide`, `stream/camera-privacy-controls`, `stream/privacy-shutter-notification` (read 2026-11-12) | AVStream minidrivers under ks.sys; custom (non-UVC, MIPI) camera stacks with Device MFT as the user-mode extension; colour cameras register under `KSCATEGORY_VIDEO_CAMERA`; HLK requires a visible LED on while the ISP captures sensor data; shutter/kill-switch state is hardware-level |
| Apple Platform Security, "Mac on-screen camera indicator light" (read 2026-11-12) | the hardware-interlocked indicator statement found there is scoped to a different product; **no Apple statement found for the J313 LED** |

Missing primary input: a live J313 ADT dump of `/arm-io/isp`, `/arm-io/dart-isp`
(the fixtures in `tests/fixtures/` cover AGX and input only).

## 1. Inventory (what exists, what is missing)

Exists: nothing camera-specific in this repository (tree search, `git log --all
--grep camera/isp`, Mu ACPI, m1n1 HV path). README lists the camera as a
next step; `documentation/LIMITATIONS.md` lists it as missing. m1n1 contains
the ISP heap carve-out for Linux (kboot path only) and the Python driver.

Missing before this change: hardware contract, Windows driver, ACPI device,
m1n1 interrupt route, Mu boot-time values, power ownership, privacy design.

Added by this change (offline):

| Path | Content |
| --- | --- |
| `drivers/webcam/protocol/` | portable C11 library: register map, messages, channel table, boot args, IOVA plan, allocator, SHAREDMALLOC, buffer exchange, frame decode, 28 command encoders (start/stop plans), boot handshake state machine, stream/privacy state machine, DART t8020 encoders, DMA translation, MMIO window resolver; host test with a firmware simulator (`tests/test_apple_isp_protocol.py`, 500+ checks) |
| `config/j313-isp.json`, `tools/generate_j313_isp_contract.py` | single source for ACPI + Windows constants |
| `drivers/webcam/acpi/J313AppleIsp.asl.inc` | generated ACPI device `CAM0` / `APPL0004` (compiles with iasl; not yet included by Mu) |
| `drivers/webcam/windows/` | AVStream minidriver skeleton (stages 0/1/2), INF, vcxproj, build script — **never compiled** |
| `tests/test_apple_isp_contract.py` | config/ASL/header/guest-layout agreement, iasl compile, sentinel patch reference |

## 2. Hardware / Asahi contract

### 2.1 Blocks and addresses (SRC Asahi DT, m1n1; to be confirmed against the live ADT, U1)

| Block | Address | Notes |
| --- | --- | --- |
| ISP coprocessor (ASC + ISP fabric) | `0x22a000000`, 32 MiB | ASC control `+0x1400044`, status `+0x1400048`, revision `+0x1800000` |
| ISP mailbox / GPIO / doorbell | `0x22c104000` page | IRQ status `+0x2104000`, enable `+0x2104004`, GPIO0..7 `+0x2104170..18c`, sensor clock enables `+0x2104190..198`, doorbell `+0x21043f0`, ack `+0x21043fc` (offsets relative to ISP base) |
| power/unknown tunable regs | `+0x20e0080`, `+0x20f0020`, `+0x20f8020` | written once at power-on |
| DPE | `+0x2504000`, `+0x2508000` | written at power-off |
| DART-ISP 0/1/2 | `0x22c0e8000`, `0x22c0f4000`, `0x22c0fc000` | t8020 format, one shared page table (TTBR mirrored), AIC 251 |
| DAPF | ADT `dart-isp` reg[5] | address and `filter-data-instance-0` only in the ADT (U6) |
| ISP-local power states | PMGR `0x23b704000..0x23b704060` | 13 domains, raised low→high, lowered high→low with intermediate states |
| Parent power | PMGR `+0x400` `ps_isp_sys`, parent `+0x350` `ps_rmx` | `ps_rmx` also feeds the display front ends |
| IRQ | AIC 246 (ISP), AIC 251 (DART) | level |

### 2.2 Firmware

- The ISP firmware is **not a file the driver loads**. iBoot places its text
  and data segments in RAM and describes them in ADT `/arm-io/isp`
  `segment-ranges` (phys, iova, remap, size) (SRC m1n1 kboot/isp.c). The
  firmware only needs a heap behind the data segment (top depends on the
  system firmware: 13.5 → `0x1000000`) and the IPC/extra-heap regions it asks
  for at boot. No firmware download and no redistribution is involved.
- Boot (SRC m1n1 `initialize_firmware`): power ISP domains, fabric tunables,
  ASC reset (EDPRCR, PMGR words, power-cycle regs), check ASC in WFI, map
  text/data/heap in the DART, enable sensor clock 0, clear GPIO0..7, ASC run
  (`CONTROL=0x10`), write GPIO7=0 → firmware answers GPIO7=`0x8042006` and
  reports channel count (7), boot-args offset, extra-heap size; host maps IPC
  (`0x1c000`) and extra heap, writes the 0x180-byte boot args, GPIO0=boot-args
  IOVA, GPIO7=`0xf7fbdff9` → GPIO7=`0x8042006` and GPIO0=channel-table IOVA;
  host parses 7 descriptors, primes host-to-target rings with `arg0=1`, writes
  GPIO3=`0x8042006` → firmware clears GPIO3. IRQ enable `0xf`.
- IPC: rings of 64-byte messages (8×u64). Ack = low bit of `arg0`. Doorbell
  `1 << src`. Channels: TERMINAL (log), IO (commands), DEBUG, BUF_H2T (host
  posts buffers), BUF_T2H (frames back), SHAREDMALLOC (firmware asks the host
  for memory), IO_T2H.
- Commands: `{u32 0, u32 opcode, fields}` written at a scratch IOVA, IO
  message `{iova, insize, outsize}`. The m1n1 stream sequence (24 commands)
  is encoded and tested byte-for-byte against the m1n1 hexdumps.
- Frames: NV12, luma `w*h`, CbCr `w*h/2`; pools 0 (metadata 0x4640), 1
  (NV12), 2 (0x4240, unknown purpose), batch 2. Frame-done message flag
  `0x10000000`; host acknowledges with `0x80000000` and m1n1's working loop
  re-posts both pools after every returned frame (the driver does the same
  from a work item).
- Sensor: IMX248 (Asahi DT; m1n1 CH_INFO_GET dump word 0x20 = `0x248`).
  Input 1296×736; presets 1280×720, 960×720, 960×540, 640×480, 640×360,
  320×180. Frame rate field: fps in 8.8 fixed point (`0x1e00` = 30 fps,
  macOS default per m1n1 note).
- Calibration/tuning: macOS loads a "setfile" (RE: `ISP_LoadSetfile_gated`,
  `CISP_CMD_CH_SET_FILE_LOAD`); the m1n1 sequence streams without it
  (image quality, not function, depends on it). Where macOS keeps it on disk
  is **unknown** (U11). Per-module NVM/LSC data is read from the sensor by the
  firmware (`CISP_CMD_CH_SENSOR_NVM_GET`, `...PERMODULE_LSC_*`).

### 2.3 Asahi on M1 (what is known without its driver source)

From the DT: ISP enabled on J313 with IMX248 presets, temporal filter off, heap
from m1n1 reserved memory, firmware version passed by m1n1
(`apple,firmware-version/-compat`). The driver source was not read (see §0).
Known limits to verify once read: no setfile-quality parity, preset scaling
only, no autofocus (fixed-focus sensor).

### 2.4 What m1n1 leaves configured on the Windows path (SRC)

- `isp_init`/heap carve-out run only in `kboot_prepare_dt` (Linux). The HV
  path does not touch the ISP: firmware segments stay where iBoot put them,
  ISP powered down (iBoot state, U2).
- All `/arm-io` MMIO is mapped pass-through at stage 2; RAM-LOW (below the
  m1n1 image) is mapped identity, so the firmware segments are DMA-reachable
  by physical address.
- No IRQ route for AIC 246/251: the vGIC unmasks AIC lines only for registered
  routes. **The stage 2 stream needs an m1n1 change** (route
  `246→246`, `251→251`, level). Stage 1 works without interrupts (polling).

## 3. Windows contract (SPEC)

- Model: **AVStream minidriver** under ks.sys (KS filter with one video
  capture pin), registered under `KSCATEGORY_CAPTURE`, `KSCATEGORY_VIDEO` and
  `KSCATEGORY_VIDEO_CAMERA` (colour camera). This is the "custom camera driver
  stack" Microsoft describes for MIPI/SoC cameras; the inbox UVC driver does
  not apply (not USB). Frame Server / Media Foundation consume the pin; a
  Device MFT is the optional user-mode extension and is **not** needed for
  the first stream. KMDF is not used: KS owns the device object (same choice
  as Microsoft's AVStream samples).
- Format: NV12 (`biCompression 'NV12'`, 12 bpp), the native ISP output and
  the format Media Foundation converts to; one fixed range first
  (1280×720@30), more ranges in stage 3. (YUY2/MJPEG requirements:
  UNCONFIRMED in the docs read.)
- ACPI: `ACPI\APPL0004`, `_CRS` with the 11 MMIO windows and two
  interrupts, `_CCA=1`, `_PLD` panel FRONT (camera orientation for the
  Camera app), `_PS0/_PS3` for the parent domain, boot values as named
  integers patched by Mu, `_DSD` informational properties.
- Privacy: HLK requires a visible LED on while the ISP captures sensor data
  (SPEC camera-privacy-controls). Windows shows its own "camera in use"
  indicator for Frame Server clients (behaviour, not a driver duty).
- Power: KS forwards D-IRPs to the minidriver `SetPower`; the design powers the
  ISP only while a pin is between ACQUIRE and STOP (camera-specific D-state
  guidance: UNCONFIRMED in the docs read).
- Packaging: Camera setup class, INF interfaces with the `GLOBAL` reference
  (`KSNAME_Filter`) and the KS proxy CLSID, pinned WDK 10.0.26100, own
  signer like AppleAns.

## 4. Translation

| Hardware fact | Windows realisation |
| --- | --- |
| iBoot-placed firmware segments (per-boot ADT values) | Mu reads `/arm-io/isp segment-ranges` and the system firmware version from the ADT and patches seven ACPI integers (`FTXP FTXI FTXS FDTP FDTI FDTS OSFW`); the driver evaluates them with `IOCTL_ACPI_EVAL_METHOD` and refuses to start on any surviving sentinel (`aisp_boot_values_parse`) |
| Parent PMGR domain shared with display | ACPI `_PS0/_PS3` toggle only `ps_isp_sys` and require `ps_rmx` active; driver checks `PSTA` before touching MMIO |
| ISP-local domains, ASC, DART | driver (`aisp_power_on`, `aisp_boot_firmware`, DART tables in its own contiguous memory) |
| DART takes bus addresses | Windows physical addresses are IPAs; `aisp_dma_translate` maps the low window and rejects anything outside guest RAM or the alias backing |
| Firmware heap/IPC/SHAREDMALLOC | `MmAllocateContiguousMemorySpecifyCache` (cached, `_CCA=1`), 16 KiB aligned, mapped at the IOVAs the plan computes |
| AIC 246/251 | m1n1 route → vINTID 246/251 → ACPI `Interrupt` → `IoConnectInterruptEx` (line based) |
| T2H frame message | DPC copies the NV12 frame into a staging buffer **before** returning the buffer, then `KsPinAttemptProcessing`; `Process` fills the leading-edge stream pointer |
| KS states | STOP→ACQUIRE: power + boot + stream start plan + CH_START; →STOP: CH_STOP, firmware stop, ASC halt, power off |

### Ownership

| Concern | m1n1 | Mu / ACPI | Windows AppleIsp |
| --- | --- | --- | --- |
| Firmware image | preserve iBoot RAM-LOW (identity, never in guest RAM) | publish segment-ranges + firmware version (patch) | map in DART, never write |
| Initialization | none | `_PS0` parent domain | ISP domains, tunables, ASC reset, handshake |
| Runtime | — | — | IPC, commands, buffers |
| Interrupts | AIC 246/251 routes (new) | `Interrupt` resources | ISR/DPC |
| DMA | stage-2 identity maps (existing) | — | DART tables, IOVA plan, translation |
| Power | — | `_PS0/_PS3` `ps_isp_sys`, `PSTA` | ISP-local domains, stream-scoped power |
| Recovery | normal recovery profile (no ISP state carried) | remove device include → device gone | fail closed: halt ASC, power off, no frames |

### Differences between the layers

| Topic | Asahi | m1n1 | Mu (today) | Windows expectation |
| --- | --- | --- | --- | --- |
| Heap | reserved memory carved by m1n1 at top of RAM | carves only on kboot path | none | driver allocates from guest RAM |
| Firmware version | DT property from m1n1 | from ADT | none | ACPI integer patched by Mu |
| DART | Linux iommu driver, three instances | Python mirrors TTBR + tunables + DAPF | — | driver-owned tables; tunables/DAPF open (U6) |
| IRQ | AIC direct | routed only if registered | — | GIC SPI via route |
| Power | genpd (isp_sys) + driver sequences set0..12 | Python writes raw `0xf` | — | `_PS0/_PS3` + driver |
| Privacy | (not read) | none | — | HLK LED rule, no capture without indicator |

## 5. Privacy (how the indicator is guaranteed)

Facts: the J313 LED wiring is **unknown** (U7). m1n1 marks `CH_START` "green
light" and `CH_STOP` "no more green light" (SRC comment, weak OBS). The Apple
statement on hardware interlock read today concerns a different product.

Guarantees implemented by design, independent of the wiring:

1. **No pixels outside STREAMING.** `aisp_stream_may_deliver` is true only in
   `STREAMING`, entered only after the firmware acknowledged `CH_START` — the
   command that starts the sensor channel. Frame messages in any other state
   are returned to the firmware without reading the buffers (DPC and
   `AispCopyReadyFrame` both check under the stream lock). Unit-tested.
2. **No sensor power outside a pin run.** The ISP (firmware, sensor clock,
   ISP domains) is powered only between pin ACQUIRE and STOP; D3, pin close,
   stop, surprise removal and every failure path halt the ASC and power off.
3. **No LED-related control.** The driver sends only the 28 commands listed
   in `aisp_plan_stream_start/stop` + `CH_START`; none is a GPIO, LED,
   torch, or power-control command, and the driver exposes no
   firmware-command or MMIO pass-through to user mode.
4. **Hardware checkpoint (stage 2, mandatory):** the operator verifies LED
   on iff frames arrive, LED off after stop, and LED off throughout stage 1
   (firmware booted, sensor channel never started). Any frame with the LED
   off is a stop criterion and blocks the driver.

If stage 2 shows the LED is firmware-driven (lit by `CH_START` inside the ISP
firmware), the guarantee is the same one macOS relies on (Apple ISP firmware)
plus points 1–3. If it turns out host-driven (an AP GPIO), the driver must be
extended to drive it in the same lock as point 1 before release — tracked as
the stage-2 verdict.

## 6. Staged plan

Every stage: preregistered `investigation/EXPERIMENTS.md` entry, single
variable, hash-recorded artifacts, known-good recovery (current Mu/m1n1 and
no AppleIsp package). BEFORE texts: `EXPERIMENTS_BEFORE.md`.

| Stage | Change | Smallest falsifiable checkpoint | Recovery |
| --- | --- | --- | --- |
| **S0a** measure | none (read-only ADT dump at `Running proxy`) | live ADT `/arm-io/isp`, `/arm-io/dart-isp` equal `config/j313-isp.json`; segment-ranges and firmware version recorded | none needed |
| **S0b** describe | Mu: include `J313AppleIsp.asl.inc`, ADT patch of 7 integers; AppleIsp stage 0 | `ACPI\APPL0004` enumerates, driver Started, boot values parsed, **no MMIO** | previous Mu image; remove devnode/package |
| **S1** boots and answers | AppleIsp stage 1 (polling, no IRQ) | revision `0xb0090`; GPIO7 magic twice; 7-channel table in IPC range; GPIO3 cleared; clean shutdown; **LED stays off** | package removal; on hang: guest watchdog + normal recovery |
| **S1b** interrupts | m1n1 route AIC 246/251 (one variable) | vINTID 246 fires on doorbell replies during stage-1 boot | known-good m1n1 |
| **S2** one format streams | AppleIsp stage 2 | a capture app receives NV12 1280×720 frames ≥ 25 fps for 60 s; LED on iff streaming; stop → LED off, ISP domains off | package removal |
| **S3** formats/controls/power | presets 1–5, frame-rate range, restart (U5), D3/resume, privacy property, Device MFT if needed | each preset streams; second stream in one session works; S0ix/suspend not regressed | package removal |
| **S4** quality | setfile load from the user's own macOS (U11), AE/AWB parity | side-by-side with macOS | package removal |

## 7. What is still unknown

| Id | Unknown | Resolves at |
| --- | --- | --- |
| U1 | live J313 ADT values (reg, interrupts, segment-ranges, DAPF reg[5], `filter-data-instance-0`) | S0a |
| U2 | ISP state left by iBoot (powered? running?) and that RAM-LOW firmware pages are DMA-reachable (no SART/TZ filter for ISP) | S0a/S1 |
| U3 | boot-args `unk0` meaning (equals heap top in the only, 12.3, trace) and the 13.5 IOVA layout | S1 (stage-2 handshake succeeds or not) |
| U4 | system firmware of this J313 (ADT fixtures say `V13_5`) | S0a |
| U5 | whether the iBoot data segment survives an ASC restart; until measured a second boot per Windows session is refused | S3 |
| U6 | whether DART tunables and DAPF programming are required (m1n1 writes them; driver does not yet) | S1 (DART faults or not) |
| U7 | camera LED wiring (sensor rail, ISP firmware GPIO, or AP GPIO) | S1 (must stay off) / S2 |
| U8 | teardown on remove: DART L1/L2 pages are kept for the device lifetime and a queued repost work item / DPC is not drained yet (must be fixed before stage 2) | implementation |
| U9 | `IOCTL_ACPI_EVAL_METHOD` DataLength for 64-bit integers | S0b |
| U10 | DART fault interrupt handling (line shared into the ISR) | S1b |
| U11 | setfile/tuning location on macOS and its format | RE task + user's own macOS |
| U12 | buffer-exchange size field `0x280` vs 0x290 bytes written for 10 entries | S2 |
| U13 | Camera class GUID / Frame Server registration details | builder (`devguid.h`) + S2 |
| U14 | Asahi ISP driver source (sequencing, restart, power) — not read, needs a download | user decision |

## 8. Effort estimate (honest)

Offline work done here: ~1 day. Remaining, assuming bench time is granted and
the m1n1 Python sequence transfers to 13.5 firmware:

| Item | Offline | Bench sessions |
| --- | --- | --- |
| Mu: include + ADT patcher (C, `AppleDTLib`) + `_PS0` review | 2–3 days | 1 (S0b) |
| S0a ADT capture and contract correction | 0.5 day | 1 |
| S1 boot/answer, fix U3/U6 | 2–5 days | 2–5 |
| m1n1 IRQ route | 1 day | 1–2 |
| S2 first stream (KS/Frame Server integration, LED verdict) | 1–3 weeks | 3–8 |
| S3 formats, restart, power, privacy property | 2–3 weeks | 4–8 |
| S4 image quality (setfile RE, AE/AWB) | 3–6 weeks | open |

Usable camera (S2+S3): **about 5–8 weeks** of focused work. macOS-like image
quality (S4): **another 1–1.5 months**, with the highest uncertainty.
Main schedule risks: U3/U6 (firmware never answers stage 2), U2 (firmware
pages not reachable), U7 (LED host-driven).
