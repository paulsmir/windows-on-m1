# Windows 11 on the M1 MacBook Air — with its own Apple GPU driver

Native Windows 11 ARM64 on the 2020 M1 MacBook Air (`j313`, Apple T8103): no virtual machine,
Windows runs from the internal SSD with all eight CPU cores, the built-in keyboard and trackpad,
USB, and an **Apple GPU driver written for Windows from scratch**.

> **Experimental.** This project exposes the internal SSD to experimental firmware and a custom
> NVMe bridge, and the GPU driver is development-grade. A wrong `diskpart` command can destroy
> macOS, Recovery, or the Asahi boot environment. Keep a complete backup and read the whole
> installation guide first. Only the 2020 M1 MacBook Air (`j313`) is supported.

## Where it stands (December 2026)

| Area | State |
|---|---|
| Boot | Windows 11 ARM64 boots from the internal Apple SSD through Project Mu firmware and a small m1n1-based hypervisor |
| CPU | all 8 cores (4 Firestorm performance + 4 Icestorm efficiency), with Windows efficiency classes |
| Storage | **native Apple SSD driver (AppleAns)**: 3.4 GB/s read, 2.4 GB/s write, 94k random 4K IOPS; the hypervisor NVMe bridge remains as emergency recovery |
| Keyboard and trackpad | USB, built-in keyboard and Precision Touchpad through the own SPI-HID driver **AppleInput** (standing build AI-068bbbfa), Fn+F5/F6 included |
| Keyboard backlight | own driver, standing build **BL-dee0c2e0**: the level persists, Fn keys work in both directions |
| Power and battery | own SMC driver **AppleSmc 0.1.0.23** (standing): battery shown in Windows, sensors, core parking setting; sleep is S0 Low Power Idle only (S1–S3 off); lid close and sleep are not validated yet |
| Display | internal panel through Apple's display coprocessor (DCP) |
| **GPU** | own WDDM driver, standing package **30.0.3086.0**: **Direct3D 12 at feature level 12_1**, Direct3D 11, OpenGL 2.1 (also for x86 apps under emulation), desktop composition (DWM) on the GPU |
| Wi-Fi | own WiFiCx driver for the Broadcom BCM4378, **AppleBcmWlan 0.1.72.0**, with automatic regulatory country (802.11d / the access point's country element), validated in EXP3164; WPA3 and roaming are not in the standing product |
| Bluetooth | own driver on the same chip, **AppleBcmBt 0.0.20.0** (standing): radio, Bluetooth LE mouse pairing, reconnect after a restart; Bluetooth audio is not validated |
| Audio | **in progress** (branch only): wired headphone playback, jack detection and the microphone work on a separate firmware image; the built-in speakers still produce **distorted** sound |
| USB-C / Thunderbolt | diagnostics only; an external display works only from m1n1, not yet from Windows (branch only) |
| Webcam | **in progress** (branch only): the ISP firmware boots and the sensor is detected, no image yet |
| Benchmarks | GravityMark D3D12 1280x720: **9,287 / 9,264** with driver 30.0.3086.0 vs about **10,100** under macOS Metal on the same machine (**about 92 %**); 3DMark Night Raid completes; Counter-Strike 1.6 (OpenGL, x86) about 47 FPS in its timedemo |
| Standalone | basic system boots standalone; the GPU, Wi-Fi and native-SSD profile is ported to a standalone m1n1 image but **not yet run on hardware** ([details](docs/STANDALONE_BOOT.md)) |

### Standing GPU driver 30.0.3086.0 (December 2026)

Validated on the J313 in experiment EXP3201: test suite 119/0, GravityMark gate run 9,287 / 9,264
(macOS + Metal on the same machine: about 10,100), performance gate **+3.18 %**. The 3083–3086 updates
fixed:

- a Portal 2 crash in the 32-bit user-mode driver;
- scene-quota refusals, including MSAA 4x (per-process private scene limit);
- a bugcheck when the driver is removed while an application still holds the GPU;
- registry writes on DWM's present thread (overlay receipts now come from a worker);
- slow application launch (launch is now faster).

Known issues:

- Portal 2 started with `-fullscreen` (exclusive fullscreen) still loses the device (CPU-pool
  leaf-absent path); started normally it ran with no device removal (42,453 presents in EXP3201).
- The taskbar redraws late after switching virtual desktops. A fix is in progress (shader variant
  cache, branch `gpu/variant-cache`), not yet tested on hardware.
- The remaining gap to macOS is mostly shader code quality; two compiler levers are prepared on
  branch `gpu/cf-lever`, not yet tested on hardware.

### GPU performance (December 2026)

GravityMark, Direct3D 12, 1280x720, 100,000 asteroids, temporal anti-aliasing off, compared with
macOS + Metal **on the same MacBook Air**:

| Measurement | Windows (this driver) | macOS + Metal | Ratio |
|---|---|---|---|
| December 2026, driver 30.0.3086.0 (EXP3201) | **9,287 / 9,264** | about 10,100 (EXP2831/EXP3005/EXP3106/EXP3161: 10,096–10,140) | **about 92 %** |
| November 2026 (EXP2961, 2026-11-26) | 8,843 | about 10,100 | — |

#### History: early November 2026

GravityMark 1.89, Direct3D 12, 100,000 asteroids, temporal anti-aliasing off, windowed, compared
with macOS 15 + Metal on the same MacBook Air (early-November driver):

| Resolution | Windows (this driver) | macOS + Metal | Ratio |
|---|---|---|---|
| 1920x1080 | **5,396** (32.3 FPS) | 7,814 (46.8 FPS) | 69 % |
| 1280x720 | **6,769** (40.5 FPS) | 9,946 (59.5 FPS, near the 60 Hz cap) | 68 % |

![GravityMark Direct3D 12, 1920x1080, 100,000 asteroids: score 5,396 on Windows 11 on an M1 MacBook Air (early November 2026)](documentation/images/gravitymark-d3d12-fhd-5396.jpg)

![GravityMark 1920x1080 score by day, approaching the macOS reference (early November 2026)](documentation/images/gravitymark-fhd-progress.svg)

One month before that the same driver needed about 30 seconds to redraw the desktop. The gains came
from measuring the whole frame and removing waits between GPU jobs: giving compute work its own
firmware queue, keeping GPU address spaces resident, and compiler fixes.

### OpenGL: Counter-Strike 1.6

Counter-Strike 1.6 is a 32-bit x86 game; it runs under Windows' x86 emulation and draws through our
x86 OpenGL driver (Mesa, OpenGL 2.1) on the Apple GPU. In a fixed recorded-demo benchmark
(`timedemo`) it went from 40.5 FPS on its first measured run to about 47 FPS a few days later
(3,771 frames, mid-October 2026); live play on a server measured 37–42 FPS (median).

### Native SSD (AppleAns)

Windows now drives the internal Apple SSD (ANS NVMe controller) itself, through our own storage
driver `AppleAns`, instead of the NVMe bridge in the hypervisor. The hypervisor hands the controller
over at boot (ANS-DIRECT) and no longer touches any disk operation afterwards. AppleAns is installed
as a standard boot driver with its own permanent test certificate, like the keyboard and touchpad
drivers, and the same Windows installation still boots through the bridge for recovery.

| Measurement | Result |
|---|---|
| Sequential read | **3.4 GB/s** (CrystalDiskMark 2.5–3 GB/s) |
| Sequential write | **2.4 GB/s** |
| Random 4K | **94k IOPS** |

<details>
<summary>Early-November 1280x720 result</summary>

![GravityMark Direct3D 12, 1280x720, 100,000 asteroids: score 6,769](documentation/images/gravitymark-d3d12-hd-6769.jpg)

</details>

## How it works

```
  Windows 11 ARM64
    ├─ D3D12 / D3D11 user-mode driver  — Mesa's Asahi compiler + DXIL→NIR translation
    ├─ WDDM kernel-mode driver         — talks to the Apple GPU firmware (RTKit) directly
    └─ ACPI-described platform         — CPUs, timers, interrupts, PCIe, USB, NVMe
  Project Mu UEFI firmware (Apple Silicon fork)
  m1n1-based EL2 hypervisor             — GICv3 emulation, NVMe bridge, GPU page-table broker
  Apple M1 (T8103)
```

- **Interrupts:** Windows requires an ARM GIC; Apple uses its own AIC, so the hypervisor emulates a
  GICv3 (routing, timers, inter-processor interrupts).
- **GPU memory:** Windows manages GPU memory in 4 KB pages, the Apple GPU uses 16 KB pages; the
  hypervisor keeps both page-table views consistent.
- **GPU work submission:** the kernel driver builds Apple firmware work queues the way Asahi Linux
  does; render and compute run on separate firmware queues.
- **Shaders:** DXIL from Windows applications is translated to NIR and compiled with Mesa's AGX
  backend, plus Windows-specific passes.

Every hardware run is recorded with its hypothesis, package hashes, and result in the investigation
ledgers on the development branches.

## Next steps

**Main goal: the same GPU performance as macOS on the same machine** (now about 92 %).
Per-dispatch timing (EXP3180) shows that the remaining gap is mostly in two compute shaders (the
C0 and C2 groups, each about 1.5x Apple's time, together 59 % of the compute gap). A binary
transplant test (EXP3187) puts about 70 % of the top kernel's gap in the code our shader compiler
generates and about 30 % in the rest of the stack. Two compiler levers measured on that kernel
(−0.07 ms and −0.06 ms) are on branch `gpu/cf-lever`, not yet tested in a full performance pair.
A shader variant cache for the late taskbar redraw after desktop switches is on branch
`gpu/variant-cache`, not yet tested.

Then the rest of the laptop:

- **External display** from Windows (USB-C / Thunderbolt; works from m1n1 only so far).
- **Sound:** fix the distorted built-in speakers and bring the audio firmware image to the standing
  profile.
- **Built-in camera:** first image.
- **Sleep and lid:** validate lid close and sleep (S0 Low Power Idle).
- **GPU without the second Mac:** run the standalone image (M3 replay, then the first cold boot;
  see [Standalone boot](docs/STANDALONE_BOOT.md)).
- More applications and games, then installable packages.

## Two operating modes

1. **Standalone mode:** iBoot loads an Asahi-provisioned boot entry, m1n1 starts the embedded Mu
   firmware, and Mu starts Windows from the internal SSD. No second computer is involved.
2. **Assisted development mode:** another Mac chainloads matching m1n1 and Mu builds over USB and
   captures UART, hypervisor logs, framebuffer updates, telemetry, and kernel-debug traffic. This
   mode can test firmware and driver changes without rewriting the Air ESP. The GPU driver currently
   runs in this mode.

## Documentation

- [Standalone installation](documentation/INSTALL.md)
- [Standalone boot with the GPU-era profile (experimental)](docs/STANDALONE_BOOT.md)
- [macOS installer design (offline, not yet run on hardware)](docs/installer/DESIGN.md)
- [Build and packaging](documentation/BUILD.md)
- [Standalone and assisted operation](documentation/RUN.md)
- [Launch profiles](documentation/CONFIGURATION.md)
- [Architecture](documentation/ARCHITECTURE.md)
- [GPU bring-up](documentation/AGX_BRINGUP.md)
- [Platform roadmap and milestone gates](documentation/ROADMAP.md)
- [Current stability checkpoint and iteration workflow](documentation/PLATFORM_STABILITY.md)
- [Validated J313 eight-core and native-input checkpoint](documentation/STABLE_8CORE_INPUT.md)
- [Validated J313 four-efficiency-core baseline](documentation/STABLE_4E_BASELINE.md)
- [Built-in Apple keyboard and Precision Touchpad](documentation/APPLE_INPUT.md)
- [Debugging and KD tools](documentation/DEBUGGING.md)
- [Known limitations](documentation/LIMITATIONS.md)
- [Engineering history](documentation/DEVELOPMENT_HISTORY.md)
- [Historical artifact provenance](documentation/history/ARTIFACT_PROVENANCE.md)
- [Changelog](CHANGELOG.md)

## Repository layout

- `m1n1_windows/` — pinned hypervisor fork submodule at **57541fa9**, the source of the standing
  m1n1 image (23e826a5, EXP3065/EXP3066). Self-boot work is on branches of
  [paulsmir/m1n1_windows](https://github.com/paulsmir/m1n1_windows): `standalone/standing-port`
  (standalone profile, M1/M2), `standalone/working-profile` (its predecessor) and
  `hv/vgic-psci-robust` (vGIC/PSCI hardening); see [Standalone boot](docs/STANDALONE_BOOT.md).
- `mu/` — pinned Apple Silicon Project Mu fork submodule.
- `drivers/` — Windows drivers. On `main` (standing versions):
  - Apple GPU (AppleAgx 30.0.3086.0);
  - Wi-Fi (AppleBcmWlan 0.1.72.0) and Bluetooth (AppleBcmBt 0.0.20.0);
  - native SSD (AppleAns 0.4.8.9);
  - keyboard and trackpad (AppleInput AI-068bbbfa) and keyboard backlight (BL-dee0c2e0);
  - power, battery and sensors (AppleSmc 0.1.0.23).

  Work in progress stays on branches:
  - `claude/driver-audio-63dee2`, `audio/receipts-exp2770` — audio (headphones work, speakers
    distorted; needs a firmware image that is not standing);
  - `claude/driver-usb-0460ed` — USB-C port observer;
  - `claude/driver-webcam-8e1efe` — webcam (ISP boots, no image yet);
  - `claude/driver-tb-extdisplay-3a73cc`, `tbx/kmd-second-target` — Thunderbolt and external display;
  - `gpu/cf-lever`, `gpu/variant-cache` — GPU compiler levers and shader variant cache;
  - `driver-power/head-8e2e0ba2d`, `claude/driver-bluetooth-6b4bd6`, `ans/align16-guard` — newer
    power, Bluetooth (0.0.21–0.0.23) and SSD changes without a hardware result.
- `scripts/` — build, ESP-install, standalone, and assisted-mode entry points.
- `tools/` — layout, packaging, and analysis tools.
- `config/j313-guest-layout.json` — canonical guest physical-memory contract.
- `run_uefi.py` — assisted guest launcher used for development.
- `tools/kd/` — Windows serial kernel-debug utilities.
- `extra/` — framebuffer, UART, and diagnostic helpers.

## Release truthfulness

Documentation distinguishes three states:

- **validated:** observed on the development J313;
- **implemented:** present in source and host-tested, awaiting the relevant hardware run;
- **planned:** not yet implemented.

Benchmark numbers above are single best runs on one machine with the experimental driver, measured
with identical GravityMark settings on Windows and macOS; run-to-run spread is about 1.5–2 %.

## Upstream projects

This work builds on [Asahi Linux](https://asahilinux.org/),
[m1n1](https://github.com/AsahiLinux/m1n1), [Mesa](https://mesa3d.org/),
[Project Mu](https://github.com/microsoft/mu), and the Apple Silicon Windows work from
[NT-for-ASi](https://github.com/NT-for-ASi). The active source forks are
[paulsmir/m1n1_windows](https://github.com/paulsmir/m1n1_windows) and
[paulsmir/apple_silicon_platforms_mu](https://github.com/paulsmir/apple_silicon_platforms_mu).
See the submodule histories and licenses for their respective copyrights and terms.

Developed with substantial help from AI coding assistants.
