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
| Asahi `drivers/media/platform/apple/isp/*` at `77cb8f24` (fetched 2026-11-12 with the user's permission into a scratch directory outside the repository; GPL-2.0, read for behaviour only, nothing copied; hashes in `ASAHI_ISP_SOURCES.sha256`) | the production contract this design now follows: boot args (`shared_base/size`, `platform_id`), coprocessor reset (busy registers 0x818/0x81c, 1 s WFI wait), boot order without the m1n1 GPIO7 re-write, command structure sizes and in/out directions, the capture configuration order (flicker, setfile, recycle mode, pools META + META_CAPTURE, 30/15 fps), buffer lists on BUF_H2T/BUF_T2H, TERMINAL acknowledgement, SUSPEND shutdown handshake, per-stream firmware boot, IMX248 setfile identity; no fabric/DART tunables in the driver |
| m1n1 `src/dapf.c`, `src/kboot.c` (`kboot_boot`) | on the Linux path m1n1 programs the dart-isp DAPF from ADT `filter-data-instance-0` (`dapf_init_all`) before the kernel; the HV/Windows path does not |
| macOS 15.7.8 kernelcache (local, strings only) | `AppleH13CamIn` exists; further commands (`CISP_CMD_POWER_DOWN`, `CISP_CMD_SUSPEND`, `CISP_CMD_CH_POWER_CONTROL`, ...) and a setfile path (`ISP_LoadSetfile_gated`, `SendSetfileToFirmware`) — RE, no claims beyond names |
| `config/j313-guest-layout.json`, `drivers/storage/appleans/common/ans_direct.h`, `investigation/ans/ANS_DMA_ADMISSION_CONTRACT.md` | guest DMA view: identity RAM `0x818000000..0xa00000000`, low window IPA `0x100000` backed at `0x8a0100000`; RAM-LOW below the m1n1 image mapped identity |
| Mu `Platform/MacBookAirMid2020Pkg/AcpiTables/*` (main checkout, read-only) | existing HIDs APPL0001 input, APPL0002 GPU; APPL0003 is AppleAns; no camera device; ADT parser `AppleDTLib` exists |
| SDK 10.0.26100 `ks.h`, `ksmedia.h` (local) | KS descriptors, `KSCATEGORY_CAPTURE/VIDEO/VIDEO_CAMERA`, `KS_DATARANGE_VIDEO`, `KSPROPERTY_CAMERACONTROL_PRIVACY` |
| Microsoft Learn: `stream/avstream-overview`, `stream/uvc-camera-implementation-guide`, `stream/camera-privacy-controls`, `stream/privacy-shutter-notification` (read 2026-11-12) | AVStream minidrivers under ks.sys; custom (non-UVC, MIPI) camera stacks with Device MFT as the user-mode extension; colour cameras register under `KSCATEGORY_VIDEO_CAMERA`; HLK requires a visible LED on while the ISP captures sensor data; shutter/kill-switch state is hardware-level |
| Microsoft Learn: `stream/dmft-design`, `stream/frame-server-custom-media-source`, `stream/camera-privacy-controls`, `stream/privacy-shutter-notification`, `stream/avstream-overview` (read again 2026-11-17) | decision record §3.1: AVStream is the standard model for MIPI cameras; DMFT is optional and bound to the KS pins; a custom media source still needs a stub driver package; NV12 is the recommended output; the LED rule; kill switch in ISP firmware |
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
| `drivers/webcam/protocol/` | portable C11 library: register map, messages, channel table, boot args, IOVA plan, allocator, SHAREDMALLOC, TERMINAL, buffer lists, command encoders (session start, capture configuration, stop, suspend, detection), sensor/config decoders, setfile check, boot handshake state machine, stream/privacy state machine, DART t8020 encoders, DMA translation, MMIO window resolver; host test with a firmware simulator (`tests/test_apple_isp_protocol.py`, 560+ checks) |
| `drivers/webcam/protocol/src/aisp_soc_tables.c`, `aisp_dart_tables.c`, `aisp_sensor_tables.c`, `aisp_fwabi.c` | the per-SoC, per-DART-generation and per-sensor tables and the OS-firmware-version module (the only code that names a SoC, DART generation or sensor; see §8) |
| `config/j313-isp.json`, `tools/generate_isp_contract.py` | per-machine table and the generator for every `config/*-isp.json` |
| `drivers/webcam/acpi/J313AppleIsp.asl.inc` | generated ACPI device `CAM0` / `APPL0004` with the `ICFG` machine contract (compiles with iasl; not yet included by Mu) |
| `drivers/webcam/windows/` | AVStream minidriver skeleton (stages 0/1/2), INF, vcxproj, build script — **never compiled** |
| `tests/test_apple_isp_contract.py` | config/ASL/header/guest-layout agreement, iasl compile, sentinel patch reference |

## 2. Hardware / Asahi contract

### 2.1 Blocks and addresses (SRC Asahi DT, m1n1; to be confirmed against the live ADT, U1)

| Block | Address | Notes |
| --- | --- | --- |
| ISP coprocessor (ASC + ISP fabric) | `0x22a000000`, 32 MiB | ASC control `+0x1400044`, status `+0x1400048`, revision `+0x1800000` |
| ISP mailbox / GPIO / doorbell | `0x22c104000` page | IRQ status `+0x2104000`, enable `+0x2104004`, GPIO0..7 `+0x2104170..18c`, sensor clock enables `+0x2104190..198`, doorbell `+0x21043f0`, ack `+0x21043fc` (offsets relative to ISP base) |
| power/unknown tunable regs | `+0x20e0080`, `+0x20f0020`, `+0x20f8020` | SRC m1n1 `proxyclient/m1n1/hw/isp.py:27-29` (`ISP_POWER_UNK_0..2`), written by `proxyclient/m1n1/fw/isp/isp_base.py:189-191` (values 0x1, 0x80000000, 0x80000000), **not** in `src/isp.c`. Asahi does not write them. The driver never writes them either: `aisp_apply_m1n1_tunables` has no caller; it is kept as a fallback. The `_CRS` pages exist only so the fallback could be enabled. |
| DPE | `+0x2504000`, `+0x2508000` | SRC m1n1 `proxyclient/m1n1/hw/isp.py:67-68` (`ISP_DPE_UNK_0/1`), written at power-off by `fw/isp/isp_base.py:284-285` (`0x2508000 <- 0x103`, `0x2504000 <- 0xc03`). The driver writes the same pair last in `aisp_power_off` (`t8103_off_writes`); Asahi does not. Both offsets lie inside the ISP's own `reg[0]`: the live ADT gives `0x22a000000 + 0x4000000`, recorded EXP2417/EXP2426. So the writes stay within the ISP block, after the ASC halt and with the local domains already off. |
| DART-ISP 0/1/2 | `0x22c0e8000`, `0x22c0f4000`, `0x22c0fc000` | t8020 format, one shared page table (TTBR mirrored), AIC 251 |
| DAPF | ADT `dart-isp` reg[5] | programmed from `filter-data-instance-0` by m1n1 `dapf_init` (Linux path today; Windows path to add, U6) |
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
- Boot (SRC Asahi `isp-fw.c`; agrees with m1n1 `initialize_firmware`
  except where noted): power the ISP domains, sensor clock 0 on, coprocessor
  reset (EDPRCR=2, four fabric words `0xff00ff`, six IRQ-mask words, wait for
  `+0x818` and `+0x81c` to read 0, wait up to 1 s for ASC WFI), clear
  GPIO0..7, IRQ enable 0, `CONTROL=0` then `0x10`, wait (1000×1 ms) for
  GPIO7=`0x8042006`; read channel count (7), boot-args offset, extra-heap
  size; map the extra heap, write the 0x180-byte boot args at
  `ipc + offset + 0x40` (IPC IOVA/size, `shared_base` = heap top,
  `shared_size = 0x10000000 − heap top`, extra IOVA/size, `platform_id` = 1 on
  J313, constants 0x40/1/3, `unk_iova1 = args + 0x174`), GPIO0/GPIO1 = boot
  args IOVA, GPIO7=`0xf7fbdff9` → GPIO7=`0x8042006`; channel table IOVA in
  GPIO0|GPIO1<<32; prime COMMAND rings with `arg0=1`; GPIO3=`0x8042006` →
  GPIO3=0; IRQ enable `0xf`. The m1n1 experiment's extra `GPIO7=0` after the
  run is dropped (it can erase an early answer).
- Command processor start: PRINT_ENABLE, SET_ISP_PMU_BASE `0x23b704000`,
  SET_DSID_CLR_REG_BASE2 (4 bases), PMP_CTRL_SET (clock/bandwidth scratch +
  doorbell), START.
- Shutdown: GPIO0=`0xf7fbdff9`, `CISP_CMD_SUSPEND`, wait GPIO0=`0x8042006`,
  IRQ enable 0, GPIO1=`0xfeedbabe`, `CONTROL=0`, ISP domains off. Asahi
  boots the firmware once at probe (sensor detection) and again for every
  stream on the same iBoot segments, so repeated boots are expected to work
  (U5 narrowed).
- IPC: rings of 64-byte messages (8×u64); `arg0` written last; ack = low bit
  of `arg0` (TERMINAL also `0x3`). Doorbell `1 << src`. Channels: TERMINAL
  (log, acknowledged), IO (commands), DEBUG, BUF_H2T, BUF_T2H, SHAREDMALLOC
  (firmware asks the host for memory; "free" is acknowledged but the memory
  stays mapped until shutdown), IO_T2H.
- Commands: `{u64 opcode << 32, fields}` at a scratch IOVA, IO message
  `{iova, insize = structure size, outsize = 0 (in) or size (in/out, out)}`,
  3 s timeout. Capture configuration in Asahi order: FLICKER_SENSOR_SET 0,
  [SET_FILE_LOAD], SBS_ENABLE, CAMERA_CONFIG_SELECT, BUFFER_RECYCLE_MODE_SET
  (EMPTY_ONLY), BUFFER_RECYCLE_START, CROP_SET, OUTPUT_CONFIG_SET (REC709,
  YUV 2-plane, 64-byte strides), PREVIEW_STREAM_SET, CNR_START, MBNR_ENABLE,
  AE_FD_SCENE_METERING_CONFIG_SET, AE_METERING_MODE_SET 3, AE_STABILITY 32,
  AE_STABILITY_TO_STABLE 20, SIF_PIXEL_FORMAT_SET, AE_FRAME_RATE_MAX 30 /
  MIN 15 fps, TEMPORAL_FILTER_START (arg 0 on J313), MOTION_HISTORY_START,
  TEMPORAL_FILTER_ENABLE, BUFFER_POOL_CONFIG_SET META and META_CAPTURE
  (16 buffers of 0x4640); then CH_START. Stop: CH_STOP, CH_BUFFER_RETURN.
  The values agree byte-for-byte with the m1n1 hexdumps where both exist.
- Buffers: a list `{u64 type=1, u64 count, entries of 0x40: 4 IOVAs, 4 plane
  flags 0x40000000, planes, pool, tag}` at the scratch IOVA, announced on
  BUF_H2T with `{iova, max(0x280, size), 0x30000000}` (1.5 s timeout); the
  host posts every metadata surface not held by the firmware plus every free
  NV12 frame (pool RENDERED=1). The firmware returns buffers with the same
  list format on BUF_T2H; `arg2 = 0x10000000` means rendered; the host
  acknowledges with `0x80000000` and re-posts.
- Sensor: IMX248 (Asahi DT; m1n1 CH_INFO_GET dump word 0x20 = `0x248`).
  Input 1296×736; presets 1280×720, 960×720, 960×540, 640×480, 640×360,
  320×180. Frame rate field: fps in 8.8 fixed point (`0x1e00` = 30 fps).
  Detection: CONFIG_GET (channel count, 24 MHz timestamp) and CH_INFO_GET
  (sensor version `0x248`, presets, module serial).
- Calibration/tuning: a "setfile" loaded into a 0x28000-byte data surface
  with `CISP_CMD_CH_SET_FILE_LOAD` (64-bit address form on 13.5+). For the
  IMX248 Asahi uses `isp_1820_01XX.dat` (big-endian magic `0x18200103`,
  0x442c bytes), extracted from the user's own macOS by the Asahi installer;
  it is optional ("not requisite but then we don't get calibration"). The
  macOS on-disk location is still to be identified (U11); the file is never
  downloaded or redistributed by this project. Per-module NVM/LSC data is
  read from the sensor by the firmware.

### 2.3 Asahi on M1 (driver read)

The Asahi driver probes by booting the firmware, detecting the sensor
(supports IMX248/IMX558/IMX364 only) and suspending again; it boots the
firmware again for every capture session. It takes the firmware heap and
segments from m1n1 reserved memory, relies on m1n1 for the DAPF, uses Linux's
DART driver for the three instances (one domain), powers `ps_isp_sys` via
runtime PM and the `isp_set*` domains in DT order, writes **no** fabric/DART
tunables, and offers NV12 at the DT presets with 30/15 fps AE limits. Known
limits: single channel, preset scaling only, fixed focus, setfile from the
first module revision for every IMX248.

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
- No DAPF programming for dart-isp (`dapf_init` runs only in `kboot_boot`).
  **Second m1n1 change:** call `dapf_init("/arm-io/dart-isp", 5)` on the
  Windows launch path, as for Linux. Whether the ISP firmware works without
  it is unknown (U6); stage 1 is the check.

### 2.5 Sensor power, reset and the LED (SRC Asahi driver read at `77cb8f24`, m1n1 `isp_base.py`; LED wiring HYPOTHESIS)

The host never drives the sensor directly. The sensor's supplies, reset line,
I2C/CCI configuration, MIPI receiver and per-module NVM read all belong to the
ISP firmware. Neither the Asahi driver nor its device tree has a regulator,
reset GPIO or I2C node for the sensor. The host-visible sequence is:

| Step | Owner | Action | Source |
| --- | --- | --- | --- |
| 1 | Mu `_PS0` | raise `ps_isp_sys` (parent `ps_rmx` must already be active; display shares it) | Asahi genpd + DT power-domains; `PSTA` check in the driver |
| 2 | driver | ISP-local domains `isp_set0..12` low→high, each polled to ACTUAL = TARGET | Asahi `isp-drv.c` runtime PM order, m1n1 PMGR writes |
| 3 | driver | `SENSOR_CLOCK_0_EN = 1` (`+0x2104190`); clocks 1/2 stay off (single sensor) | m1n1 `isp_base.py`, Asahi `isp-fw.c` |
| 4 | driver | ASC reset + boot handshake (§2.2); firmware probes the sensor | Asahi `isp-fw.c` |
| 5 | firmware | sensor power-up and identification answer CONFIG_GET / CH_INFO_GET (`0x248`) **without** CH_START | m1n1 trace, Asahi detection at probe |
| 6 | firmware | CH_START: sensor streams; CH_STOP: sensor stops | Asahi `isp-cam.c` |
| 7 | driver | SUSPEND handshake, ASC halt, `CONTROL=0`, ISP-local domains high→low with intermediate states, DPE writes | Asahi `isp-fw.c` power-off |
| 8 | Mu `_PS3` | lower `ps_isp_sys` | ACPI |

LED: Asahi drives no LED, and the frames reach V4L2 only after CH_START, so
on Linux the indicator follows the sensor stream without any host control.
The working hypothesis (U7) is that the green LED is wired to the sensor
supply that the firmware switches at CH_START/CH_STOP. That would make it a
hardware indicator, which is what the Microsoft LED rule asks for (§3.1).
Detection (step 5) is the falsifiable check: the LED must stay off through
CAM-E2, because detection powers the ISP but sends no CH_START. If it lights
at detection, the indicator follows ISP power rather than streaming. The
driver's privacy rule still holds (frames only in STREAMING), but CAM-E2
then records a privacy finding before any stream.

### 2.6 DART and memory layout (SRC `aisp_plan_*`, host-tested; values for the m1n1 reference segments)

One L1 table is shared by the three DART-ISP instances (t8020 format, 16 KiB
pages, TTBR mirrored). L2 tables are allocated on demand. The driver owns at
most 8 L2 tables = IOVA `[0, 0x10000000)`, which is exactly the firmware's
shared window `[heap top, 0x10000000)` plus the segments below it. The DART
VM is `0xa0000000`, but nothing above 256 MiB is mapped.

| IOVA region | 12.3/12.4 (heap top `0x1800000`) | 13.5 (heap top `0x1000000`) | Backing |
| --- | --- | --- | --- |
| firmware text | `0x0 + 0x9b4000` | same | iBoot RAM-LOW pages (segment-ranges), never written |
| firmware data | `0x9b4000 + 0x41c000` | same | iBoot RAM-LOW pages |
| firmware heap | `0xdd0000 + 0xa30000` | `0xdd0000 + 0x230000` | driver contiguous memory, zeroed |
| guard | 1 page | 1 page | unmapped |
| IPC (rings, channel table, boot args at `+0xef80`, command scratch at boot args + 0x1c0) | `0x1804000 + 0x1c000` | `0x1004000 + 0x1c000` | driver contiguous |
| extra heap (size from GPIO3 after stage 1, `0x2200000` in the trace) | `0x1824000 + extra` | `0x1024000 + extra` | driver contiguous |
| guard | 1 page | 1 page | unmapped |
| dynamic window (SHAREDMALLOC, metadata 16 × `0x4640`, NV12 frames, setfile surface) | `0x3a28000 .. 0x10000000` | `0x3228000 .. 0x10000000` | first-fit allocator, one guard page after every allocation |

Physical side: every driver page comes from
`MmAllocateContiguousMemorySpecifyCache` (cached; `_CCA=1`), and its guest
physical address is translated to a bus address with `aisp_dma_translate`.
That function accepts only guest RAM or the low identity window, so the DART
can never be pointed at another device's MMIO. Budget at 1280×720: 4 NV12
frames × 1.38 MB + 16 × 0x4640 metadata + 0x28000 setfile + firmware
SHAREDMALLOC requests (LOG 0x18000 and others, ~tens of MiB at most per the
m1n1 trace). This fits the ≥ 196 MiB dynamic window. A firmware request that
does not fit is answered with a failure, not a crash. Invariants (alignment,
disjointness, the boot args and command scratch inside IPC, the dynamic
window above everything, the guard pages) are host-tested over every
firmware heap top and a sweep of extra-heap sizes
(`test_plan_invariants`, `test_iova_allocator_property`).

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
- ACPI: `ACPI\APPL0004` (the same HID on every machine), `_CRS` with the
  MMIO windows in role order (coproc, DARTs, power states, further register
  pages) and two interrupts, `_CCA=1`, `_PLD` panel FRONT (camera
  orientation for the Camera app), `_PS0/_PS3` for the parent domain,
  `PSTA`, and one `ICFG` buffer: the versioned machine contract (SoC id,
  platform id, temporal filter, guest DMA view, iBoot firmware segments and
  OS firmware version, the last two patched by Mu).
- Privacy: HLK requires a visible LED on while the ISP captures sensor data
  (SPEC camera-privacy-controls). Windows shows its own "camera in use"
  indicator for Frame Server clients (behaviour, not a driver duty).
- Power: KS forwards D-IRPs to the minidriver `SetPower`; the design powers the
  ISP only while a pin is between ACQUIRE and STOP (camera-specific D-state
  guidance: UNCONFIRMED in the docs read).
- Packaging: Camera setup class, INF interfaces with the `GLOBAL` reference
  (`KSNAME_Filter`) and the KS proxy CLSID, pinned WDK 10.0.26100, own
  signer like AppleAns.

### 3.1 Decision record: AVStream minidriver (+ optional DMFT) — not a DMFT or custom media source alone

Microsoft sources read on 2026-11-17 (Learn pages, live). The overview and
shutter URLs from the first draft returned 404; the nearest pages are cited.

| Option | What Microsoft says | Fit |
| --- | --- | --- |
| AVStream (KS) minidriver | AVStream is the class driver; vendors write minidrivers under ks.sys (`stream/avstream-overview`). For MIPI cameras the vendor "needs to implement their own AV Stream miniport driver", the "standard camera driver model" (`stream/frame-server-custom-media-source`). PnP and power are "provided by the AV Stream framework" there. | **Chosen.** The ISP is a kernel-owned DMA engine with interrupts; KS gives Frame Server, DirectShow and MF without user-mode glue. |
| Device MFT on top | "A camera device can optionally supply a DMFT" (`stream/dmft-design`). It is a user-mode extension, its input streams must equal the KS pins, and it is fed by Devproxy (MF↔AVStream). | Optional later (format conversion, effects). It **cannot** replace the kernel pin. Not needed for NV12, because Microsoft recommends NV12 DMFT output anyway. |
| Custom media source + stub driver | A COM source hosted by Frame Server. The stub may be UMDF/KMDF/WDM and needs a certified package. It registers `KSCATEGORY_VIDEO_CAMERA` (+ VIDEO/CAPTURE for DirectShow) and `CustomCaptureSourceClsid` (`stream/frame-server-custom-media-source`). | Rejected for the ISP. DMA, the DART, interrupts and firmware IPC would still need a kernel driver, plus a private user↔kernel interface. That is two components where KS needs one. |
| Inbox UVC | Serves UVC (USB video class) devices. | Not applicable (no USB). |

Consequences for the driver:

- Interfaces: `KSCATEGORY_VIDEO_CAMERA`, `KSCATEGORY_VIDEO` and
  `KSCATEGORY_CAPTURE` (already in the INF).
- Format: NV12 first (the DMFT page recommends NV12, then YUY2; MJPEG/RGB are
  not recommended); YUY2 only if a legacy DirectShow client needs it.
- Privacy: "HLK requires that a visible indicator LED be ON when the ISP is
  capturing sensor data" (`stream/camera-privacy-controls`). A kill switch,
  if any, belongs in ISP firmware, not in a driver.
  `KSPROPERTY_CAMERACONTROL_PRIVACY` is Get-only and is needed only with a
  shutter or kill switch. J313 has neither, so the property is not exposed.
- Power: none of the pages read prescribes sensor-off-when-idle or KS
  `SetPower` behaviour. The privacy pages assume the ISP is in D3 when idle.
  The stream-scoped power design (§5) stays a project decision, and is
  labelled as such.
- Not settled by these pages: Windows Hello needs RGB+IR (J313 has no IR,
  so no Hello face); `FSSensorGroupID` and Camera Profile V2 INF details
  (U13); the Microsoft AVStream sample location (not linked from the pages
  read).

## 4. Translation

| Hardware fact | Windows realisation |
| --- | --- |
| iBoot-placed firmware segments (per-boot ADT values) | Mu reads `/arm-io/isp segment-ranges` and the system firmware version from the ADT and patches the seven sentinel fields of the `ICFG` buffer; the driver evaluates `ICFG` once with `IOCTL_ACPI_EVAL_METHOD` and refuses to start on any surviving sentinel, bad layout version or unported SoC (`aisp_machine_decode`, `aisp_soc_lookup`) |
| Parent PMGR domain shared with display | ACPI `_PS0/_PS3` toggle only `ps_isp_sys` and require `ps_rmx` active; driver checks `PSTA` before touching MMIO |
| ISP-local domains, ASC, DART translation | driver (`aisp_power_on`, `aisp_boot_firmware`, DART tables in its own contiguous memory) |
| DART address filter (DAPF) from ADT | m1n1 `dapf_init` before guest entry, as on the Linux path |
| DART takes bus addresses | Windows physical addresses are IPAs; `aisp_dma_translate` maps the low window and rejects anything outside guest RAM or the alias backing |
| Firmware heap/IPC/SHAREDMALLOC | `MmAllocateContiguousMemorySpecifyCache` (cached, `_CCA=1`), 16 KiB aligned, mapped at the IOVAs the plan computes |
| AIC 246/251 | m1n1 route → vINTID 246/251 → ACPI `Interrupt` → `IoConnectInterruptEx` (line based) |
| BUF_T2H returned list | DPC copies rendered NV12 frames into a staging buffer while STREAMING, marks buffers free, acknowledges; a PASSIVE work item services SHAREDMALLOC and re-posts buffers; `Process` fills the leading-edge stream pointer |
| KS states | STOP→ACQUIRE: power + boot + command processor + capture plan + metadata buffers + CH_START + frames; →STOP: CH_STOP, BUFFER_RETURN, SUSPEND handshake, ASC halt, power off |

### Ownership

| Concern | m1n1 | Mu / ACPI | Windows AppleIsp |
| --- | --- | --- | --- |
| Firmware image | preserve iBoot RAM-LOW (identity, never in guest RAM) | publish segment-ranges + firmware version (patch) | map in DART, never write |
| Initialization | none | `_PS0` parent domain | ISP domains, tunables, ASC reset, handshake |
| Runtime | — | — | IPC, commands, buffers |
| Interrupts | AIC 246/251 routes (new) | `Interrupt` resources | ISR/DPC |
| DAPF | `dapf_init` dart-isp on the Windows path (new) | — | never touches it |
| DMA | stage-2 identity maps (existing) | — | DART tables, IOVA plan, translation |
| Power | — | `_PS0/_PS3` `ps_isp_sys`, `PSTA` | ISP-local domains, stream-scoped power |
| Recovery | normal recovery profile (no ISP state carried) | remove device include → device gone | fail closed: halt ASC, power off, no frames |

### Differences between the layers

| Topic | Asahi | m1n1 | Mu (today) | Windows expectation |
| --- | --- | --- | --- | --- |
| Heap | reserved memory carved by m1n1 at top of RAM | carves only on kboot path | none | driver allocates from guest RAM |
| Firmware version | DT property from m1n1 | from ADT | none | ACPI integer patched by Mu |
| DART | Linux iommu driver, three instances; DAPF by m1n1 | Python mirrors TTBR + tunables + DAPF; C `dapf_init` on Linux path only | — | driver-owned tables, no tunables; DAPF by m1n1 (new on HV path) |
| IRQ | AIC direct | routed only if registered | — | GIC SPI via route |
| Power | genpd (isp_sys) + driver sequences set0..12 | Python writes raw `0xf` | — | `_PS0/_PS3` + driver |
| Privacy | no LED control in the driver; frames only via V4L2 streaming | none | — | HLK LED rule, no capture without indicator |
| Firmware restarts | boot at probe + per stream | single boot per experiment | — | boot per stream (follows Asahi) |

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
1a. **CH_START only for an acquired client (core gate).**
   `aisp_cmd_allowed` admits `CH_START` only in `CONFIGURED` and only while a
   KS client holds the pin (STOP→ACQUIRE sets the flag; STOP and pin close
   clear it). The Windows command path asks the core before anything reaches
   the ISP and records a refusal in the receipt. Detection and session-start
   plans are tested to contain no `CH_START`; the gate is tested over every
   state, client flag and opcode. Every frame returned by the firmware goes
   through `aisp_frame_disposition` (deliver only when rendered and in
   STREAMING). Because the gate lives in the portable core, a later OS or
   SoC port inherits it.
2. **No sensor power outside a pin run.** The ISP (firmware, sensor clock,
   ISP domains) is powered only between pin ACQUIRE and STOP; D3, pin close,
   stop, surprise removal and every failure path halt the ASC and power off.
3. **No LED-related control.** The driver sends only the commands of
   `aisp_plan_session_start`, `aisp_plan_capture`, `CH_START`,
   `aisp_plan_capture_stop`, SUSPEND and the two detection queries; none is a
   GPIO, LED, torch, or power-control command (the Asahi driver has none
   either), and the driver exposes no firmware-command or MMIO pass-through to
   user mode.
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
no AppleIsp package). BEFORE texts: `EXPERIMENTS_BEFORE.md`; filled run sheets with artifact hashes: `RUNSHEETS.md`.

| Stage | Change | Smallest falsifiable checkpoint | Recovery |
| --- | --- | --- | --- |
| **S0a** measure | none (read-only ADT dump at `Running proxy`) | live ADT `/arm-io/isp`, `/arm-io/dart-isp` equal `config/j313-isp.json`; segment-ranges and firmware version recorded | none needed |
| **S0b** describe | Mu: include `J313AppleIsp.asl.inc`, ADT patch of the `ICFG` sentinels; AppleIsp stage 0 | `ACPI\APPL0004` enumerates, driver Started, `ICFG` decoded and SoC table found, every SoC register covered by a `_CRS` window, **no MMIO** | previous Mu image; remove devnode/package |
| **S1** boots and answers | AppleIsp stage 1 (polling, no IRQ) | revision `0xb0090`; GPIO7 magic twice; 7-channel table in IPC range; GPIO3 cleared; command processor starts; CONFIG_GET 1 channel; CH_INFO_GET sensor `0x248`; SUSPEND handshake; **LED stays off** | package removal; on hang: guest watchdog + normal recovery |
| **S1a** DAPF (only if S1 fails with DART faults or silence) | m1n1 `dapf_init` dart-isp on the Windows path | S1 checkpoint passes | known-good m1n1 |
| **S1b** interrupts | m1n1 route AIC 246/251 (one variable) | vINTID 246 fires on doorbell replies during stage-1 boot | known-good m1n1 |
| **S2** one format streams | AppleIsp stage 2 | a capture app receives NV12 1280×720 frames ≥ 25 fps for 60 s; LED on iff streaming; stop → LED off, ISP domains off | package removal |
| **S3** formats/controls/power | presets 1–5, frame-rate range, D3/resume, privacy property, Device MFT if needed | each preset streams; second and tenth stream in one session work; S0ix/suspend not regressed | package removal |
| **S4** quality | setfile `isp_1820_01XX.dat` from the user's own macOS (U11) in `%SystemRoot%\System32\drivers\AppleIsp\`, AE/AWB parity | side-by-side with macOS | delete the file (driver streams uncalibrated) |

## 7. What is still unknown

| Id | Unknown | Resolves at |
| --- | --- | --- |
| U1 | live J313 ADT values (reg, interrupts, segment-ranges, DAPF reg[5], `filter-data-instance-0`) | S0a |
| U2 | ISP state left by iBoot (powered? running?) and that RAM-LOW firmware pages are DMA-reachable (no SART/TZ filter for ISP) | S0a/S1 |
| U3 | ~~boot-args `unk0/unk1`~~ resolved by Asahi: `shared_base` = heap top, `shared_size = 0x10000000 − heap top` (12.3 trace matches); remaining: the 13.5 heap top `0x1000000` comes from m1n1 `isp.c` and is unobserved on this machine | S1 |
| U4 | system firmware of this J313 (ADT fixtures say `V13_5`) | S0a |
| U5 | narrowed: Asahi re-boots the firmware on the same iBoot segments at every stream; unobserved here | S3 (tenth stream) |
| U6 | whether the dart-isp DAPF is already programmed by iBoot on the Windows path or needs m1n1 `dapf_init` (Linux path does it); fabric/DART tunables are not needed per Asahi | S1 / S1a |
| U7 | camera LED wiring. Hypothesis (§2.5): sensor supply switched by the firmware at CH_START; alternatives: follows ISP power, or a host GPIO (none in the Asahi DT) | CAM-E2 (must stay off at detection) / CAM-E4 (on only while streaming) |
| U8 | ~~DPC/work item not drained~~ fixed in `b143e08e`: every shutdown (stop, close, Dx, remove) quiesces (Halting, IRQ mask, ISR sync, DPC flush, work-item drain) before freeing DMA; DART L1/L2 pages are still kept for the device lifetime (by design) | — |
| U9 | ~~DataLength of 64-bit integers~~ avoided: the contract is one buffer (`ICFG`); only `PSTA` is an integer and fits in 32 bits | — |
| U10 | DART fault interrupt handling (line shared into the ISR) | S1b |
| U11 | macOS location of the IMX248 setfile (`isp_1820_01XX.dat` identity, magic and size known from Asahi) and which module revision this J313 has | user's own macOS (Asahi installer extraction logic not read) |
| U12 | ~~buffer-exchange size~~ resolved: message size is `max(0x280, list size)` | — |
| U13 | Camera class GUID / Frame Server registration details | builder (`devguid.h`) + S2 |
| U15 | dynamic IOVA window: whether the 13.5 firmware asks SHAREDMALLOC for more than the ≥ 196 MiB window (m1n1 12.3 trace: far less) | CAM-E2 receipt / CAM-E4 |
| U14 | ~~Asahi ISP driver source~~ read 2026-11-12 at `77cb8f24` | — |

## 8. Portability (M2, M3, M4, M5)

Requirement (operator, 2026-11-13): a later port to other Apple-silicon
machines must be as cheap as possible. The design separates what changes
along four independent axes, and the driver logic names none of them; a test
(`test_driver_logic_names_no_soc_or_machine`) rejects SoC names, machine
names, sensor names and known SoC addresses in any driver or protocol file
other than the tables.

| Axis | Where it lives | What a port adds |
| --- | --- | --- |
| Machine (J313, J413, J493, …) | `config/<machine>-isp.json` → generated `<MACHINE>AppleIsp.asl.inc` (`_CRS` windows by role, interrupts, `ICFG`: SoC id, platform id, temporal filter, guest DMA view; `_PS0/_PS3` parent domain offsets) | one JSON file from the machine's ADT; run the generator; Mu includes the file and patches `ICFG` from the ADT |
| SoC (t8103, t8112, t6000, t6020, t8122, …) | `aisp_soc_tables.c`: ISP revision, coproc-relative register layout (busy registers, ASC control, mailbox IRQ status/enable, GPIO, doorbell, ack), ISP power-state count/stride and power-off list, DART count/generation/stream, DART VM size, meta size, firmware handoff addresses (PMU, DSID bases/ranges/count, PMP clock/bandwidth), scl1/lpdp command variants, firmware heap top per OS firmware | one `struct aisp_soc` entry |
| DART generation | `aisp_dart_tables.c`: PTE/L1 address field, TTBR/TCR offsets and encoding, lock bit, stream enable, TLB invalidate (three generations from m1n1 `dart.c`) | nothing unless a new generation appears |
| Sensor (IMX248, IMX558, IMX364, …) | `aisp_sensor_tables.c`: sensor id, presets, setfile name/magic/size | one `struct aisp_sensor` entry; the user's own setfile |
| OS firmware (12.3 … 14.7, …) | `aisp_fwabi.c`: heap top lookup, 32/64-bit setfile command; boot-args layout version is fixed at v1 (unchanged from 12.3 to 14.7 in Asahi) | an enum value and the SoC heap top for it |

Hardware is reached through two small interfaces: `struct aisp_ops`
(coproc-relative 32-bit MMIO, power-state window MMIO, IOVA memory, map,
barrier, stall) and the `_CRS` role order. The Windows glue resolves every
register through the declared windows and refuses to start when a register
of the SoC table is not covered (`AispHwCheckWindows`), so a new machine with
a missing page fails at StartDevice, not with a bus fault. Formats are built
from the detected sensor's presets when the device starts, so the KS filter
needs no change per machine.

Known data for later ports, from the Asahi driver (not verified, not in the
tables yet): t8112/t6020 move the mailbox and GPIO block (m1n1 `isp.py`
`*_T8112` offsets); t6031 moves the IRQ enable to `+0x08`; t8112, t6020,
t8122 and t6031 use one DSID base (`SET_DSID_CLR_REG_BASE`, supported by the
table field `dsid_count = 1`); t6020/t8122 need `scl1` and `lpdp`; meta sizes
are 0x4840 (t8112 generation) and 0x4a40 (t6031); m1n1 `isp.c` gives
revisions 0xb3091 (t6000), 0xc1090 (t8112), 0xc3091 (t6020) and their heap
tops. Each port still needs its own S0a–S2 hardware checkpoints.

Sensor power and the LED are firmware-owned on every Apple ISP generation
the Asahi driver supports (§2.5). A port therefore adds no power-sequencing
code for the sensor, only the SoC's ISP domain list (already a table field)
and a sensor table entry. The IOVA plan takes the heap top from the
OS-firmware table and the DART VM size from the SoC table. The dynamic
window ends at the firmware's 256 MiB shared limit on every SoC, so the L2
budget (`AISP_MAX_L2`) needs no per-SoC change unless a firmware moves that
limit (a host test would then fail on the boot-args rule).

## 9. Effort estimate (honest)

Offline work done here: ~1 day. Remaining, assuming bench time is granted and
the m1n1 Python sequence transfers to 13.5 firmware:

| Item | Offline | Bench sessions |
| --- | --- | --- |
| Mu: include + ADT patcher (C, `AppleDTLib`) + `_PS0` review | 2–3 days | 1 (S0b) |
| S0a ADT capture and contract correction | 0.5 day | 1 |
| S1 boot/answer + sensor detection, U6 | 2–4 days | 1–4 |
| m1n1 IRQ route + DAPF on the Windows path | 1–2 days | 1–2 |
| S2 first stream (KS/Frame Server integration, LED verdict) | 1–3 weeks | 3–8 |
| S3 formats, restart, power, privacy property | 2–3 weeks | 4–8 |
| S4 image quality (setfile RE, AE/AWB) | 3–6 weeks | open |

Usable camera (S2+S3): **about 5–8 weeks** of focused work. macOS-like image
quality (S4): **another 1–1.5 months**, with the highest uncertainty.
Main schedule risks: U6 (DAPF), U2 (firmware pages not reachable), U7 (LED
host-driven). Reading the Asahi driver removed the boot-args and buffer
format risks and lowers S1/S2 by roughly a week.
