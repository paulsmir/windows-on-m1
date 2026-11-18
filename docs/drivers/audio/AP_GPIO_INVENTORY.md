# J313 AP GPIO and nub GPIO: who uses which pin (input for P2 / R3)

Purpose: the deny-by-default AP GPIO filter (P2 R3: no guest path to SDZ, AP GPIO 181) needs the list of every pin a
guest component legitimately touches, and of the pins EL2 or the hardware owns. Paper work only: no hypervisor code
here; the m1n1 side belongs to the m1n1 line (existing design: integration `src/hv_apgpio_filter.h`, not linked).

Sources (2026-11-18):
- **ADT**: the live J313 ADT dump of EXP2417 (local, private; pin numbers only). Raw decode of every `function-*`
  property whose controller is `/arm-io/gpio` (AAPL,phandle 106, 212 pins, 7 IRQ groups, AIC 190-196) or
  `/arm-io/nub-gpio` (phandle 108, 23 pins, AIC 330-336), every `gpio-*` property, and every node whose
  `interrupt-parent` is one of the two controllers.
- **ACPI**: MUAUD004 DSDT (`.local/handoff/night-20261117/drv-audio-mu-muaud004/DSDTAnsDirectKbd-muaud004.dsl`) and
  its SSDTs (`J313WifiPci1Ssdt`, `J313AppleAgxAbiAdmissionSsdt`, disassembled with iasl), every `_CRS`/resource
  buffer decoded.
- **Guest drivers**: `drivers/*` on every driver line's branch (audio, apple-input, kbd-backlight, wireless,
  apple-bcm-bt, webcam, apple-typec, power, apple-extdisplay), searched for GPIO register access.
- **m1n1**: integration `.local/m1n1-wt-int` HEAD 81c450e2 (read-only).

## 1. What the guest can reach today

- **ACPI**: the only device whose resources cover a GPIO block is **AINP (APPL0001, AppleInput)**: the whole AP GPIO
  block `0x23c100000-0x23c1fffff` (1 MiB, all 212 pins and the IRQ registers at +0x800) and the nub GPIO block
  `0x23d1f0000-0x23d1f3fff`. No other DSDT/SSDT device (ANS0, KBDL, AUDI, COM0, XHC1, PCI0, RES0, PCI1/RP00, AGX0) has
  either block, and no table has a GpioIo/GpioInt resource or a GPIO controller device, so Windows itself loads no
  GPIO driver for these blocks. [source]
- **Stage 2**: the launcher passes the whole `/arm-io` range through (EXP2668 analysis), so the AP GPIO block is
  mapped to the guest regardless of ACPI. Any guest kernel code can write pin 181 today. This is the R3 gap.
  [source: proxyclient hv/__init__.py "Map MMIO ranges as HW by default"; standalone map_arm_io_ranges]

## 2. Pin table

Access: R = read config word, W = read-modify-write config word, IRQ = interrupt configuration/ack.
"Owner" is who should own the pin under the filter; "today" is who actually touches it now.

| Block | Pin | Function (ADT) | Today: who, access, when | Owner under the filter | Basis |
|---|---|---|---|---|---|
| AP | 195 | spi3/ipd `function-spi_en` (keyboard/trackpad SPI enable/reset) | **guest AppleInput**: R at PrepareHardware (AiGpioValidateReadOnly), W mode=output + data at start (AiGpioResetInputController: high, 5 ms, low, 5 ms, high, 50 ms boot wait) | guest, this config word only, mode/data bits only (filter design `guest_pin`) | source: apple-input `src/gpio.c`, `src/transport.c:585`; ADT; DSDT AINP `ap-gpio-pin 0xC3` |
| NUB | 13 | spi3/ipd interrupt (`interrupt-parent` nub, pin 13) | **guest AppleInput**: R/W config word (IRQ mode low, group 0, input enable) in enable/disable; W1C ack word `nub+0x800 + 0x40*0 + 4*(13>>5)` bit 13 | guest (nub block is not part of the AP filter) | source: apple-input `src/gpio.c`, `src/apple_input_hw.c`; DSDT AINP `nub-gpio-pin 0x0D` |
| AP | 181 | i2c1 left amp `function-reset` = **SDZ of both TAS5770 amps** (right amp has no own reset line) | **m1n1 EL2**: W low at hv_init (M0/A1 plan), W low in the PSCI reset/off hook | **EL2 only; never guest-writable** (P2 lease page is the only path to release) | source: m1n1 `hv_apple_audio.c`; ADT |
| AP | 182 | i2c1 left amp interrupt | nobody (amp IRQ unused) | EL2 or nobody; guest read-only at most | ADT; source: audio driver has no amp IRQ |
| AP | 183 | i2c3 codec interrupt (CS42L83) | nobody (AppleAudio polls the jack over I2C, 500 ms) | nobody now; a later interrupt-driven jack would need it (guest IRQ mode/ack only) | ADT; source: AppleAudio `headphone.c` poll timer |
| NUB | 11 | i2c3 codec `function-reset` | **m1n1 EL2**: W high in the A1 plan | EL2 (nub block, not part of the AP filter) | source: m1n1 `hv_apple_audio.c`; ADT |
| AP | 106 | i2c0/hpmBusManager interrupt (USB-PD port controllers) | m1n1 EL2 USB-PD (hv_usb_pc) owns the controllers; filter design reserves the pin for EL2 (`el2_pin`) | EL2 | source: m1n1 `hv_apgpio_filter.h`, `hv_usb_pc.c`; ADT |
| AP | 152 | apcie/pci-bridge0 `function-perst` (Wi-Fi/BT PCIe PERST#) | **m1n1 EL2**: pcie_wlan.c drives it during link bring-up (WIFI_PCIE_LINK) | EL2 | source: m1n1 `pcie_wlan.c:166-203`; ADT |
| AP | 150 | apcie/pci-bridge0 `function-clkreq` | nobody in our code (hardware/iBoot setting) | EL2 / untouched | ADT; source: no reference found |
| AP | 196 | wlan interrupt (`interrupt-parent` AP) | nobody: the guest Wi-Fi driver uses PCIe interrupts (INTx 695) | nobody now; guest IRQ mode/ack only if a host-wake is ever wired | ADT; source: wireless driver has no GPIO access |
| AP | 136 | bluetooth interrupt (`interrupt-parent` AP) | nobody: BT is a PCIe function of the same chip | nobody now | ADT; source: apple-bcm-bt has no GPIO access |
| AP | 104, 108 | spi2/mesa (Touch ID sensor) interrupt 104, `function-mesa_pwr` 108 | nobody (no Touch ID driver) | nobody now | ADT |
| AP | 49 | spi3 `function-spi_cs0` / ipd `function-enable_cs` (keyboard SPI chip select) | nobody as GPIO: AppleInput drives CS through the SPI controller (spi3 block, AINP MEM 0x23510c000) | hardware function / untouched | ADT; source: apple-input transport uses SPI registers [assumed: CS is the controller's, not a GPIO toggle] |
| AP | 45, 24 | spi1 / spi4 `function-spi_cs0` | nobody | untouched | ADT |
| AP | 72/73, 199/201, 188/192 | i2c3, i2c1, i2c0 SDA/SCL (`gpio-iic_*`) | nobody writes them; peripheral function as left by iBoot (AppleAudio's I2C3 works, EXP2705/2726, so 72/73 are in the I2C function) | untouched; **P1 (I2C1) must confirm 199/201 the same way**: A0 rev 6 reads both config words (read-only) and fails unless PERIPH [6:5] = 1; it also records the words of 181, 195, 106 and 152 for R3 | ADT; observation EXP2705/2726 for 72/73; 199/201 assumed until an A0 rev 6 run |
| AP | 146, 148, 160 | uart2 tx/rts, uart0 tx | m1n1 uses its own console UART; guest COM0 is the vUART (0x235200000, emulated) | untouched | ADT; DSDT COM0 |
| AP | 187 | apcie `function-debug_gpio`, wdt `function-panic_notify` | nobody in our code | untouched | ADT |
| AP | all others (of 212) | no ADT user found | nobody | denied (read-as-zero / write-ignored, counted) | ADT (absence) |

Not GPIO-controller pins (for completeness): acio0/acio1 `gpio-lstx` 39/41 are on the AOP GPIO controller (raw tag
"AOP"), not on AP; Wi-Fi/BT and display power switches go through SMC GPIO keys (m1n1 `dcp.c` smc_write_u32), not the AP
block; the camera "mbox-gpio" registers are inside the ISP block.

## 3. What the filter therefore needs

- **Guest view of the AP block = one config word**: pin 195 (offset 0x30c), aligned 32-bit, writes limited to
  mode/data with mode = output. This is exactly the existing `hv_apgpio_filter` design (`guest_pin` 195); no other
  guest component needs anything in the AP block, including the AP IRQ status/mask registers (+0x800...).
- **EL2-owned pins in the AP block**: 181 (SDZ), 106 (USB-PD IRQ), 152 (Wi-Fi PERST#). EL2 writes them with its own
  physical access, which the guest filter does not affect.
- **Everything else denied and counted**, including 181. Pins that a future guest driver may want (183 codec IRQ, 196
  wlan wake, 104/108 Touch ID) are each a reviewed allowlist addition with field limits, never a block-wide grant.
- **nub block**: AppleInput keeps pin 13 (config + IRQ ack) and EL2 keeps pin 11; the nub block holds no speaker
  line, so R3 does not need a nub filter. A nub filter would be a separate hardening item.
- **ACPI**: AINP may keep the 1 MiB AP range in `_CRS` (Windows needs a resource to map), but under the filter only
  offset 0x30c behaves as hardware. Shrinking the resource to one page around 0x30c would make a stray access fault
  instead of read-as-zero; that is a Mu + AppleInput change for their owners, not required for R3.

## 4. Cost of closing the gap (R3)

- Every AppleInput access to pin 195 becomes a stage-2 trap: a handful at start (3 writes + reads around the reset
  pulse), none in steady state (the keyboard IRQ is on the nub block). Negligible.
- The block must be unmapped from the passthrough and hooked: one hook mapping (one stage-2 record; launch-contract
  v2 budget question for the m1n1 line).
- Risk: a guest component we have not found would read zeros/lose writes. Mitigation already in the design: per-reason
  refusal counters, read at every bench restart; a counter boot before enabling the deny (P2 implementation list).
