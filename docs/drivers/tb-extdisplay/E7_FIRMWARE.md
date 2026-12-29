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

## 2. Bases

| | Commit | Why |
|---|---|---|
| m1n1 | `4e261f5a` | Carries the speaker guard. With the standing flags it should give the standing image 750619fa, with the guard flags 86cda775; both are checked by a build |
| Mu | `f9ebe47c` | The base named by the architect |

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
| Interrupt rows | audio owner, 2 rows | own owner, up to 5 rows; sum of all owners below 32 |
| AP GPIO block, 0x23C100000 | `APGPIO_FILTER` and `_DENY`: the guest gets pin 195 only | needs pin 106. **Not possible together**: a build error until the filter has a row for pin 106 |
| Lines | 963, 964 | 190 (pins, group 0), 469, 481, 857 |
| IPA 0x300020000 | guard page | not used (was the old mailbox) |
| ACPI names | `AUDI`, `RG0`-`RG3`, `PW0`-`PW3`, `RGMK`, `MARK`, `RGBS`, `PWBS`, `RSHP`, `RSSP` | `USB0`, `USB1`, `XOWN`, `XUR0`-`XUR7`, `XPRS`, `XPWR`, `XTPO`, and `DRST` in `AGX0` |
| Mu `.dsc` | `J313_AUDIO_*` lines | own block with one switch |
| Power words | I2C1, I2C3, SIO ADMA, MCA | `DISPEXT_*`, `ATC1_*`, I2C0. The parents `SIO` and `SIO_BUSIF` are shared; neither side switches them off |
| DART rows | the audio DART | `dart-usb1`, `dart-dcpext`, `dart-dispext0` |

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
