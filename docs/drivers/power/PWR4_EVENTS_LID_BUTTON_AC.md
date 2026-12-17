# PWR4 — lid, power button and AC-online events (source-first note)

Status: design + host-tested decode/action helpers (2026-11-17). No hardware run, no SMC write.
The staged plan (B1 polled → B2 NTAP events → B3 IRQ wake) and the W1 (NTAP) write-up stay in
PWR2 §2. This note adds the source contracts, the AC-online path, the event → action
translation and the ACPI/Mu side.

## Sources inspected

- Asahi `drivers/input/misc/macsmc-input.c`, `drivers/power/supply/macsmc-power.c`,
  `drivers/platform/apple/macsmc.c`, all under GPL-2.0-only OR MIT, MIT option.
- m1n1 (bench 6a9c2435): `hv_*` AIC/vGIC routing, `smc.c`; the J313 path does not touch the
  SMC.
- Mu MUSMC001: the `J313AppleSmc.asl.inc` Device SMC0 (`_CRS` = mailbox + SRAM, no
  interrupt).
- WDK `poclass.h`: `GUID_DEVICE_LID`, `GUID_DEVICE_SYS_BUTTON`, `IOCTL_GET_SYS_BUTTON_CAPS`,
  `IOCTL_GET_SYS_BUTTON_EVENT` and the `SYS_BUTTON_*` bits.

## 1. ASAHI CONTRACT

| Item | Asahi behaviour (file) |
|---|---|
| Notifications on | `apple_smc_probe` writes `NTAP=1` after reading the key count. A devm action writes `NTAP=0` on unbind. `apple_smc_enter_atomic` (before shutdown/reboot) writes `NTAP=0`, "since no handler will be able to handle the notification" (macsmc.c) |
| Event transport | SMC NOTIFICATION message on endpoint 0x20, value [63:32] = event id; dispatched to a notifier chain |
| Power key | `0x7201 BB SS`: BB 0x01 power / 0x06 Touch ID key, SS = pressed; BB 0xfe held-short (ignored); BB 0x00 held-long (≈ 4 s before the SMC forces off). Input `KEY_POWER`. In `wakeup_mode` (system suspended) a press is a `pm_wakeup_dev_event` and the `KEY_POWER` report is suppressed, so resume does not immediately power down (macsmc-input.c) |
| Lid | `0x7203 LL ..`: LL ≠ 0 = closed → `SW_LID`. In `wakeup_mode`, opening the lid is a wake event |
| Initial state | `MSLD` (u8) gives the lid; `bHLD` (u32, bit 0) gives the power key. Each is read once at probe. Key presence decides the capability: no `MSLD` means no lid (desktops) |
| Supply | `(id & 0xffffff00) == 0x71010100` charger status, `0x7106xxxx` port charge state, `0x7113xxxx` connector insert/remove → `power_supply_changed` (battery + AC re-read). `0x71020000` → critical work. Asahi calls these ids "predicted" |
| AC online | `CHIS ≠ 0` ("fundamental"). `AC-n`/`AC-i` are absent on macOS 15.4+ firmware |
| Critical | probe reads BCF0 once "to enable critical shutdown notifications" (a read with a firmware side effect, still a read) |
| Wake | `device_init_wakeup(dev, true)`. The wake source is the SMC mailbox IRQ: s2idle only, no system suspend (cpuidle-apple.c, PWR5) |

## 2. M1N1 CONTRACT (bench 6a9c2435)

- `/arm-io` is passed through, so the SMC mailbox and SRAM are guest-visible (`_CRS`). m1n1
  never talks to the SMC on J313 (the dcp.c SMC use is desktop-only).
- The SMC mailbox IRQs (AIC 400–403, 403 = recv-not-empty, level) are **not** routed to the
  guest as a GSIV today. GSIV 962 is reserved, provisionally, for 403. Routing is m1n1's job:
  the AIC line goes to a vGIC SPI, level, with the same deassert-on-drain semantics. Without
  it, B1 (polling) is the only option.
- m1n1 has no lid or button handling and must not gain any (layer rule: the owner is Windows'
  SMC driver).

## 3. WINDOWS CONTRACT

| Event | Windows interface | AppleSmc implementation |
|---|---|---|
| Lid | a device exposing `GUID_DEVICE_LID`. `IOCTL_GET_SYS_BUTTON_CAPS` → `SYS_BUTTON_LID`. A pending `IOCTL_GET_SYS_BUTTON_EVENT` is completed with `SYS_BUTTON_LID_OPEN` or `LID_CLOSED`, plus `LID_CHANGED`; `LID_INITIAL` on the first report | `smc_lid_initial` / `smc_lid_event` produce the word; a repeat of the same state gives 0 (no completion). Host-tested |
| Power key | `GUID_DEVICE_SYS_BUTTON` with `SYS_BUTTON_POWER` (`+ SYS_BUTTON_WAKE` when it woke the system), **or** a VHF HID System Control collection (Generic Desktop 0x80 / usage 0x81) | `smc_power_button_event`: rising edge only; while sleeping → WAKE and no power action (Asahi `wakeup_mode`). Host-tested |
| AC online / supply change | no separate interface. `BATTERY_POWER_ON_LINE` in `BATTERY_STATUS`, then `BatteryClassStatusNotify` | supply events → immediate re-read → notify on change (PWR3 §3.4) |
| Critical battery | `BATTERY_CRITICAL` in `BATTERY_STATUS` → Windows' critical action | `0x71020000` → immediate re-read; the bit comes from BCF0, never from the event id |
| Wake from S0 low-power idle | a wake-capable interrupt (`ExclusiveAndWake`/`SharedAndWake` in the `_CRS` Interrupt descriptor) plus the device armed for wake (KMDF `WdfDeviceAssignS0IdleSettings`/`WdfDeviceAssignSxWakeSettings`; in S0ix the device stays able to interrupt) | stage B3 only |

Microsoft Learn ("Modern Standby wake sources", read 2026-11-17): "All Modern Standby PCs
must ensure the power button can always send a wake interrupt to the SoC", and lid switch types
"are treated similarly by Windows". So B3 (SMC IRQ wake) is a **requirement** for Modern
Standby, not an optional stage. The page names no ACPI ID and does not mention
`GUID_DEVICE_LID`. Whether the power manager accepts a non-ACPI lid (no `PNP0C0D`) is still a
**hypothesis**, and B1 is the falsifying test.

## 4. TRANSLATION — event → action (`smc_event_actions`, host-tested)

| Event id | Decoded kind | Action | Why |
|---|---|---|---|
| `0x7201 01 01` / `0x7201 06 01` | POWER_BUTTON pressed | `SMC_ACT_POWER_BUTTON` | complete the pending sys-button IRP once |
| `0x7201 01 00` | POWER_BUTTON released | none | Windows wants one press |
| `0x7201 fe ..` | HELD_SHORT | count only | Asahi ignores it |
| `0x7201 00 ..` | HELD_LONG | count only | the SMC forces power-off itself; starting a Windows shutdown would race it |
| `0x7203 LL ..` | LID | `SMC_ACT_LID` | tracker word, repeats suppressed |
| `0x710101xx`, `0x7106xxxx`, `0x7113xxxx` | SUPPLY_CHANGED | `SMC_ACT_BATTERY_REFRESH` | the id carries no state; CHIS/CHNC are re-read |
| `0x71020000` | BATTERY_CRITICAL | `SMC_ACT_BATTERY_REFRESH` | CRITICAL comes from BCF0 |
| anything else (`0x71020001`, `0x710102xx`, `0x7202…`) | UNKNOWN | count only | never acted on (Asahi: ids are "predicted") |

`test_event_actions` covers every row, including the near-miss ids.

AC online without events (B1, before W1): the existing 5 s battery poll re-reads CHIS, so an
unplug reaches Windows within 5 s. With B2 it is immediate. PWR-R3 measures the B1 latency.

## 5. ACPI / Mu side

| Stage | DSDT change (Mu, `J313AppleSmc.asl.inc` generated from `config/j313-smc.json`) | m1n1 change |
|---|---|---|
| B1 (today's MUSMC001) | none. SMC0 `_CRS` = mailbox RW + SRAM RO | none |
| B2 | none (events are read by polling the mailbox on the 100 ms tick) | none |
| B3 | add `Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake) {962}` to SMC0 `_CRS` (the generator already validates the SPI GSIV range) | route AIC 403 → vGIC SPI 962, level |
| never | `PNP0C0D` lid / `PNP0C0C` power button / `ACPI0003` AC adapter ACPI devices. They would bind Microsoft's ACPI drivers, which need `_LID`/`_PSR` AML and AML `Notify`, i.e. a second SMC master (PWR3 §1) | — |

The `_DSD` may later carry `lid-present`/`power-key-present`, taken from the ADT or from key
presence. Today the driver decides from `MSLD`/`bHLD` presence at start, as Asahi does.

## 6. Shutdown interaction (adds to W1)

If NTAP=1 is ever written (W1), the shutdown path must also write `NTAP=0` (Asahi
`apple_smc_enter_atomic`), at `EvtDeviceD0Exit` with `WdfPowerDeviceD3Final`. Otherwise a
notification can arrive after the driver stopped draining the mailbox. This is part of the W1
yes/no, not a separate write. Without W1 nothing is sent at shutdown (RUNSHEETS rev 2).

## 6b. B3 implementation (2026-11-17, round 3; built, not run — run sheet PWR-E1)

| Layer | What | Default |
|---|---|---|
| m1n1 `power/smc-irq-route` b251bc15 | `HV_SMC_IRQ_ROUTE=1`: live ADT `/arm-io/smc` `interrupts[3]` must be 403, then the level route 403 → vINTID 962 (existing mask-on-inject / unmask-at-EOI path); refused with a log line otherwise. No SMC access | off; flag-off image bit-identical to the bench `6a9c2435` |
| Mu MUSMCIRQ001 | SMC0 = generated `J313AppleSmcIrq.asl.inc` (`--variant irq`): + `Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake) { 962 }` under `J313_SMC_IRQ` | default DSDT = MUSMC001 |
| AppleSmc 0.1.0.7 (0.1.0.5, 0.1.0.6 superseded by the cross-review fixes; pre-command sweep acks RTKit requests, drops only stale SMC replies; ring never reset after AddDevice) | interrupt object only when `_CRS` has one (no parent attributes; handle forgotten at ReleaseHardware because KMDF deletes it there; the interrupt lock is used only between D0EntryPostInterruptsEnabled and D0ExitPreInterruptsDisabled, lock-free drain otherwise). ISR: drain the I2A FIFO into a 64-entry ring under the interrupt lock (the level line drops before the ISR returns) → DPC → passive work item: `smc_client_service`, event ring → `smc_event_actions`. The client's receive path pops the same ring (`smc_platform.recv`), so polled and interrupt modes share one queue (host-tested: `test_client_irq_mode`). Lid / power key: `MSLD`/`bHLD` reads per tick → `smc_buttons` (host-tested) → `GUID_DEVICE_LID` / `GUID_DEVICE_SYS_BUTTON` interfaces (reference strings `LID`/`PWRBTN`) with `IOCTL_GET_SYS_BUTTON_CAPS/EVENT` and manual wait queues | buttons only with device key `ButtonsEnabled=1` (INF does not set it) |

Not implemented yet: arming the device for wake (KMDF S0-idle/Sx wake settings) and the
`sleeping` input to `smc_buttons` (both belong to the PWR5 S0-idle step), and NTAP (W1).

## 7. WHAT IS STILL UNKNOWN

- The initial NTAP value as iBoot leaves it (PWR-R1 reads it).
- Whether Windows accepts `GUID_DEVICE_LID` from a non-ACPI device (B1 test).
- What the SMC does when its I2A FIFO fills because nobody drains it (no source; avoided by
  design).
- The meaning of the supply ids beyond Asahi's "predicted" labels (R3 logs them once events
  flow).
- Whether a level-triggered AIC 403 needs an explicit drain before it deasserts. Asahi drains
  in the IRQ handler; B3 needs a wake-latency measurement.

## PORTABILITY

- Event ids and key names are the SMC firmware's, shared across M1–M3 laptops in Asahi.
  Unknown ids are counted, so a new firmware adds rows to a table, not branches.
- Lid and power-key capability come from key presence (`MSLD`, `bHLD`). Desktops have a power
  key and no lid.
- The mailbox IRQ number is not in driver code: `_CRS` from `config/<machine>-smc.json`; the AIC
  line comes from the ADT `smc` node's interrupts (403 on t8103) for m1n1's route table.
