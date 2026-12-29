# E7: what the firmware supplies for the external monitor

Design, 2026-12-29. **No image is a candidate for the standing pair.** All switches are off by
default. Nothing here has run on hardware. Marks: [HW] measured on J313, [SRC] read in a source,
[OPEN] not known yet.

## 1. Who does what

| Layer | Job |
|---|---|
| m1n1 | Keeps the power domains on, routes the interrupt lines, leaves the port alone, and says so in one word (the **owner mark**) |
| Mu | Reads the mark. Builds the tables `APPT` and `APDP` and a small SSDT with data from the live device tree |
| ASL (DSDT) | Port device, the pipe rows of the GPU device, the reset method. All of it does nothing without that SSDT |
| Windows drivers | Everything else. They hold no address of their own |

**The owner mark** is a 32-bit read at offset 0xF10 of the emulated UART page (0x235200F10):
`0x5458ppPP`. Bit n of `PP`: USB-C port n belongs to Windows. Bit n of `pp`: pipe `dispext<n>`
does. An m1n1 without it answers 0, so a new Mu on an old m1n1 behaves as today.

Ports and pipes are separate, because they fail differently: a port that Windows owns has **no USB**
until our port driver runs.

### m1n1

Two build values, both empty by default: `EXT_DISPLAY_PIPES=<mask>` and `TYPEC_WINDOWS_PORTS=<mask>`.
Two images are planned: pipe only (mark 0x54580100) for the first start, pipe and port
(0x54580102) for the second.

`src/hv_ext_display.c` holds one table row per pipe and per port: which device-tree nodes, which of
their interrupts, which power domains. The line numbers come from the live tree. For each row it reads
everything first, then switches the domains on, then adds the lines. **A bit enters the mark only when
all of that succeeded**, so a failure leaves the owner of today.

For a port of Windows the hypervisor no longer:

* prepares the xHCI registers and the USB DARTs when Windows enables line 857;
* programs the USB DARTs at the first DMA pointer written to the xHCI (the trap on its first register page
  is a second place that did so);
* reads the port's registers for its trace.

The trap itself stays: it hides the 64-bit capability (M5 of E1).

Enabling line 857 is also the sign for "Windows runs", which slows the hypervisor's own clock down.
A port of Windows may never enable that line, because nothing may be plugged in. There the sign is the
line of the pins, which the port driver enables at every start.

**Refused by the build**, each with its reason:

| With | Not possible | Why |
|---|---|---|
| a pipe or a port | `HV_PMGR_PS_UNUSED`, `HV_LEVER_PS_AUTO_ALL` | they switch off or gate domains that Windows uses |
| a pipe or a port | `USB_TYPEC_OBSERVE`, `USB_TYPEC_PORT` | a second user of the bus or of the port |
| a port | `APGPIO_FILTER_DENY` | it hides pin 106 |
| any | a pipe or port without a table row; port 0 | port 0 carries the proxy |
| Mu `J313_EXT_DISPLAY` | `J313_AGX_DISPLAY_INSTANCES` | the older design with another owner of the same pipe |

### Mu

`J313_EXT_DISPLAY` (off). `J313AppleAgxAbiAdmission.asl.inc` is written by
`tools/generate_j313_agx_abi_admission.py` of the main repository, and that tool does not know the new
block (nor the older one of the display instances). Whoever runs it again must keep both. The tool gets
the block in the same change that moves the main repository to this Mu.

## 2. Bases

| | Commit | Why |
|---|---|---|
| m1n1 | `4e261f5a` | Carries the speaker guard, which does not disturb this work |
| Mu | `f9ebe47c` | The base named by the architect |

### Built offline, 2026-12-29

Nothing was started. **None of these images is a candidate for the standing pair.**

| Image | Source | Switches | SHA-256 | Result |
|---|---|---|---|---|
| m1n1 | `da162d21` | standing | 750619fa… | the standing image, bit for bit |
| m1n1 | `da162d21` | standing and speaker guard | 86cda775… | the speaker bench image, bit for bit |
| m1n1, start 1 | `da162d21` | and `EXT_DISPLAY_PIPES=1` | 2a0a27e56c68d9185b7287f0ebd4c1a33e60ecd6d8ddd2030e626f198e9f7b85 | mark 0x54580100 |
| m1n1, start 2 | `da162d21` | and `TYPEC_WINDOWS_PORTS=2` | 19e7de11768243079895792d726e622c447fa62b587e9164dc90f1f2e83482e6 | mark 0x54580102 |
| Mu | `84c93312` | standing | d911b738… | the standing Wi-Fi image, bit for bit |
| Mu | `84c93312` | and `J313_EXT_DISPLAY` | bc0105f152a4c91e15869c684496ae53c7ab297db5d0189145aa43bcf93a5638 | only the DSDT and the GPU table differ, and the new driver is in the image |

So the new code changes nothing while its switches are off. Host suite of m1n1: 160 pass, and the same 3 fail as
before this work (`asc_tx_gate_test`, `hv_autonomous_manifest_test`, `hv_bootstrap_manifest_test`).
19 planted faults in the m1n1 part were all found.

Scripts and logs: `.local/experiments/TBXE7-m1n1` and `.local/experiments/TBXE7-mu` (not in the repository).

Line numbers in the built images: 857 `XHC1`, 865 `AINP`, 887 and 889 `AGX0`, 960 `ANS0`. The new ones
(190, 469, 481) are not in the static tables, because Mu writes them at start. Nobody else uses them.

[OPEN] The new Mu driver was tested on the Mac with the recorded device tree and compiled for the machine. It has
not run in the firmware itself.

## 3. What the guest can reach

Recorded launch record of EXP2656 [HW]. It is not repeated for the new image; the first start reads the
record again.

| Address | Use | Mapping |
|---|---|---|
| 0x23B700378 | power word with the reset of the pipe's processor | passed on by EL2 word by word |
| 0x23D2BC430 to 43F | trim fuses of the PHY, 32-bit reads only [SRC, m1n1] | direct |
| 0x271304000, 0x27130C000, 0x271C00000 | the pipe's DARTs and processor | direct |
| 0x9FFEB4000 to 0x9FFEDC000 | iBoot's DART tables | direct |
| 0x9E1338000, 0x9E2338000 | data of the pipe's firmware | direct |
| 0x235010000, 0x23C100000, 0x5022xxxxx to 0x5030xxxxx | bus, pins, port 1 | direct; the first page of the xHCI registers is trapped |

## 4. Meeting places with the speaker set

| Place | Speakers | External monitor |
|---|---|---|
| UART page, 0x235200000 | offset 0xF00, in front of the switch in `handle_vuart` | offset 0xF10, own case in the read switch |
| HVC numbers | their own | none |
| Interrupt rows | audio owner, 2 rows | own owner, 3 rows for the pipe and 1 for the port (two DARTs share a line, so 3 are used); all owners together 22 of 32 |
| AP GPIO block, 0x23C100000 | `APGPIO_FILTER` and `_DENY`: the guest gets pin 195 only | needs pin 106. **Not possible together**: a build error until the filter has a row for pin 106 |
| Lines | 963, 964 | 190 (pins, group 0), 469, 481, 857. **627 (bus) is not needed**: the port driver polls it |
| IPA 0x300020000 | guard page | not used (was the old mailbox) |
| ACPI names | `AUDI`, `RG0`-`RG3`, `PW0`-`PW3`, `RGMK`, `MARK`, `RGBS`, `PWBS`, `RSHP`, `RSSP` | `USB0`, `USB1`, `XOWN`, `XUR0`-`XUR7`, `XPRS`, `XPWR`, `XTPO`, and `DRST` in `AGX0` |
| Mu `.dsc` | `J313_AUDIO_*` lines | own block with one switch |
| Power words | I2C1, I2C3, SIO ADMA, MCA | `DISPEXT_*`, `ATC1_*`, I2C0. The parents `SIO` and `SIO_BUSIF` are shared; neither side switches them off |
| DART rows | the audio DART | `dart-usb1`, `dart-dcpext`, `dart-dispext0` |

Test merges without a conflict (2026-12-29, nothing was merged): m1n1 `da162d21` with the speaker mark `a5d2ff89`;
Mu `84c93312` with `audio/spk-guard-untested` and with `audio/spk-mark-standing`. The merged trees were not built.

## 5. The reset method

`DRST(pipe)` in the GPU device follows E1_OWNERSHIP section 5. The address comes from the tree through
`XPWR`. It returns 1 only when both read-backs agree, and does nothing after the pulse but return.

[OPEN] That the read-back shows bit 31 during the pulse is not measured on this machine. If it does not,
the method answers 0 and the pipe stays off. That is safe, but there would be no picture.

## 6. Read in the first hardware run

* The no-write bit in the pipe's tables (D6), read back.
* How many messages the first reset pulse leaves in the mailbox.
* Whether `DexReleaseExpired` ever comes in another situation than the one of E4_DISPLAY point 9.
* The launch record: the routes and the mappings of section 3.
