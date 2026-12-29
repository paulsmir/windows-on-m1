# E7: what the firmware supplies for the external monitor

Design, 2026-12-29. **No image is a candidate for the standing pair.** All switches are off by
default. Nothing here has run on hardware. Marks: [HW] measured on J313, [SRC] read in a source,
[OPEN] not known yet.

## 1. Who does what

| Layer | Job |
|---|---|
| m1n1 | Keeps the power domains on, routes the interrupt lines, leaves the port alone, and says so in one word (the **owner mark**) |
| Mu | Reads the mark. Builds the tables `APPT` and `APDP` and a small SSDT with data from the live device tree |
| ASL (DSDT) | Port device, the pipe rows of the GPU device, the reset method. All of it does nothing without that SSDT. Whose the port is, it asks m1n1 itself |
| Windows drivers | Everything else. They hold no address of their own |

**The owner mark** is a 32-bit read at offset 0xF10 of the emulated UART page (0x235200F10):
`0x5458ppPP`. Bit n of `PP`: USB-C port n belongs to Windows. Bit n of `pp`: pipe `dispext<n>`
does. An m1n1 without it answers 0, so a new Mu on an old m1n1 behaves as today.

Ports and pipes are separate, because they fail differently: a port that Windows owns has **no USB**
until our port driver runs.

### m1n1

Two build values, both empty by default: `EXT_DISPLAY_PIPES=<mask>` and `TYPEC_WINDOWS_PORTS=<mask>`.
The steps on the machine, with their gates and the way back, are in E7_FIRST_CHECK.md: start 1 with a pipe
(mark 0x54580100) and every Windows switch off, then the same images with only `ExtDisplay` = 1, then pipe and port
(0x54580102).

`src/hv_ext_display.c` holds one table row per pipe and per port: which device-tree nodes, which of
their interrupts, which power domains. The line numbers come from the live tree. For each row it reads
everything first, then switches the domains on, then adds the lines. **A bit enters the mark only when
all of that succeeded**, so a failure leaves the owner of today.

**Quiet check of a pipe.** Before its bit enters the mark, m1n1 reads: the pipe's processor is stopped, its mailbox is
empty, neither DART holds an error, and the lines of the pipe are low. If one of these is not so, the pipe gets no routes
and no bit, and the log says which one it was. Otherwise a line that is already up would call the GPU driver's interrupt
routine for ever, also with every switch of ours off, and take the panel with it.

For a port of Windows the hypervisor no longer:

* prepares the xHCI registers and the USB DARTs when Windows enables line 857;
* programs the USB DARTs at the first DMA pointer written to the xHCI (the trap on its first register page
  is a second place that did so);
* reads the port's registers for its trace.

The trap itself stays: it hides the 64-bit capability (M5 of E1).

Enabling line 857 is also the sign for "Windows runs". A port of Windows may never enable that line, because
nothing may be plugged in. There the sign is the line of the pins, which the port driver enables at every start.
The sign has no effect on time today: the hypervisor's clock ticks at 5000 Hz before and after it
(`hv_tick_policy.c`). An earlier version of this page said that it slows down; that was wrong.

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
`tools/generate_j313_agx_abi_admission.py` of the main repository. The tool knows the new block; `--mu TREE` names the
Mu tree to write into or to compare with.

**What is published.** All tables; or, if a pipe is not as expected, only those of the port, because the port carries the
network and must not depend on a monitor; or none. The driver behind `APDP` checks the table once more. If it refuses it,
it hides the pipe's rows by their place and the panel starts as always (E4_DISPLAY.md, point 5).

**Two owners of one port cannot happen.** `XHC1._STA` asks m1n1 for the mark itself (0x235200F10), not a table. Whatever
the firmware could not build, a port that m1n1 has given away is not offered to the driver that relies on m1n1's set-up.
One pair stays unsafe, the standing Mu with a port-owning m1n1, because that Mu does not know the mark. So the kit
names **both** hashes and refuses any other pair.

## 2. Bases

| | Commit | Why |
|---|---|---|
| m1n1 | `4e261f5a` | Carries the speaker guard, which does not disturb this work |
| Mu | `f9ebe47c` | The base named by the architect |

### Built offline, 2026-12-29

Nothing was started. **None of these images is a candidate for the standing pair.**

| Image | Source | Switches | SHA-256 | Result |
|---|---|---|---|---|
| m1n1 | `c7d25c8f` | standing | 750619fa… | the standing image, bit for bit |
| m1n1 | `c7d25c8f` | standing and speaker guard | 86cda775… | the speaker bench image, bit for bit |
| m1n1 M1, starts 1 and 2 | `c7d25c8f` | and `EXT_DISPLAY_PIPES=1` | b3b5ea22fdd8b61015823501a855e4b8c6587522182c0937fb26d67ba0ef75d0 | mark 0x54580100 |
| m1n1 M2, start 3 | `c7d25c8f` | and `TYPEC_WINDOWS_PORTS=2` | d8973013df3f674df21ead2a816e9adf9653c5a7098d435e4a2202a4981fcf20 | mark 0x54580102 |
| m1n1, speaker guard **and** pipe | `c7d25c8f` | guard switches and `EXT_DISPLAY_PIPES=1` | c45a2ff5b86b1b45cde29ed7074ea8b0041bdbb4965b1dfd4951e68bc27452b0 | compiles. Only a build check: it is in none of the starts |
| Mu | `84c93312` | standing | d911b738… | the standing Wi-Fi image, bit for bit |
| Mu | `84c93312` | and `J313_EXT_DISPLAY` | bc0105f152a4c91e15869c684496ae53c7ab297db5d0189145aa43bcf93a5638 | only the DSDT and the GPU table differ, and the new driver is in the image |
| Mu | `28f85ce2` | both | not built yet | the reviewed state (section 1, Mu); the two rows above are the state before |

So the new code changes nothing while its switches are off. Host suite of m1n1: 160 pass, and the same 3 fail as
before this work (`asc_tx_gate_test`, `hv_autonomous_manifest_test`, `hv_bootstrap_manifest_test`). That was at `da162d21`;
at `c7d25c8f` only the five `hv` tests of this work were run, and they pass.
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
| Both switches in one image | built together for the first time on 2026-12-29 (section 2), never started | the same; not used in the starts of E7_FIRST_CHECK.md |
| Lines | 963, 964 | 190 (pins, group 0), 469, 481, 857. **627 (bus) is not needed**: the port driver polls it |
| IPA 0x300020000 | guard page | not used (was the old mailbox) |
| ACPI names | `AUDI`, `RG0`-`RG3`, `PW0`-`PW3`, `RGMK`, `MARK`, `RGBS`, `PWBS`, `RSHP`, `RSSP` | `USB0`, `USB1`, `XMKR`, `XMRK`, `XUR0`-`XUR7`, `XPRS`, `XPWR`, `XTPO`, and `DRST` in `AGX0` |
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

## 6. What keeps the devices out of Windows' memory

Stage 2 does not limit what a device reads or writes. The DARTs do, and they are filled by our drivers. So these checks
are the only border, for Windows' memory and for that of Apple's firmware.

| Check | Where | Test |
|---|---|---|
| Register areas, DART tables and firmware segments of a pipe do not touch the memory that lies elsewhere for a device; no two overlap; a register area given to the pipe's firmware never holds a DART | `dcp_table.c` `CheckAreas`, `CheckFirmware` | `dcp_table_test.c`, one damaged table per rule |
| The same areas do not touch **any** memory that Windows uses, from Windows' own list | `display_ext_windows.c` `ApartFromWindows` (new, 2026-12-29) | `display_ext_on_test.c`, "wrong rows" 16 to 22 |
| Pictures are mapped only from the driver's own segment; two independent sources must agree where it lies | `FindSegment` | "wrong rows" 11 |
| Pictures are mapped without the write bit | `dcp_dart.c`, chip row | `dcp_hw_test.c` `TestReadOnlyRange` |
| Our own mappings stay outside the addresses of the firmware's image | `dcp_backend.c` `ConfigOk`, `CheckFirmware` | `dcp_hw_test.c` `TestConfig` |
| Only tables between `TableStart` and `TableEnd`, or our own, are followed; after a reset everything that is not the firmware's own image is removed | `dcp_dart.c` | `TestResetCleansUp`, `TestResetRefuses`, `TestTablesRandomly` |
| The USB controller of the port gets addresses only for memory in Windows' list | `own_port.c` `AddMemory`, `AtcBackendAddMemory` | `atc_backend_test.c` |

They protect against a wrong table and a wrong address. They do **not** protect against the pipe's own firmware, which
can use everything its DARTs show it: its own segments, its log and heap, and the pictures to read.

## 7. Where the values come from

| Value | Source |
|---|---|
| Tuning groups, fuse trims, register indices of the PHY | our m1n1 commit `f3f7e67f`, `src/atc_tunables.c` and `src/atcphy_adt.c`. That commit is not in this base, so the source files name it |
| Fuse order; 0x2aa4[18:17] and 0x0a04 written twice | the same lists: tunings first, then trims in list order. Two entries name the same field and the last one stays. Ours are identical, the double entries included |
| Input of the port's crossbar | read from the live tree since 2026-12-29: `dp-switch-ufp-endpoint` << 1 + `dp-switch-ufp-port` of `dcpext`, both 0 on J313 [HW, ADT]; formula as `src/tbx_dpxbar.c`. If the two nodes do not name the same switch, nothing is published |
| Sizes 0x4c000 (`core`) and 0x8000 (`lpdptx`) | Asahi `t8103.dtsi`, node `atcphy1` |
| xHCI window 0xC000 | xHCI registers end at 0x7fff, the core's own begin at 0xc100 (`usb_dwc3_regs.h`, Linux `core.h`). Two devices cannot share a page, so the window ends at the page border between them |
| Pin group 0 | our choice. The tree gives seven group lines, 190 to 196 [HW, ADT]. If a pin of somebody else already uses the group (`AtcPinGroupFree`), the driver leaves the pin alone and asks the port controller by the clock instead |
| Bit 31 read back during the reset | [OPEN], section 5. If wrong: `DRST` answers 0, the pipe stays off, the receipt says `ResetStep` 1 |

## 8. Read in the first hardware run

* The no-write bit in the pipe's tables (D6), read back.
* How many messages the first reset pulse leaves in the mailbox.
* Whether `DexReleaseExpired` ever comes in another situation than the one of E4_DISPLAY point 9.
* The launch record: the routes and the mappings of section 3.
