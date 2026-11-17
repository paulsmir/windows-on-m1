# Audio line: what is still an assumption (2026-11-17, rev 2)

Everything in the audio line that is not backed by a primary source or by a measurement. Nothing in
the audio line has run on hardware. "Sheet" means the first sheet that settles the item
(BEFORE_TEXTS.md rev 16).

## Machine and m1n1 (A0, M0, A1)
| # | Assumption | Basis today | Settled by |
|---|---|---|---|
| A1 | Every audio MMIO base and size, AIC 626/630, the NCO reference (900 MHz), CS42L83 at I2C3 0x48 and `cirrus,ts-inv` on this machine equal the Asahi DT | Asahi t8103/j313 DT (source); MMIO, AIC 626/630 also checked against the EXP2426 ADT capture by the independent review | A0 rev 5 (MMIO and AIC are also re-checked by m1n1 at run time) |
| A1b | SDZ = AP GPIO 181 and codec reset = nub GPIO 11 | **backed** by this machine's ADT (EXP2417 dump: left amp and codec `function-reset`); m1n1 re-reads both at run time and refuses otherwise | A0 rev 5 re-confirms on the M0 machine |
| A1c | DART stream 2 belongs to ADMAC alone | **backed** by the EXP2417 dump (admac-sio `iommu-parent` 145 = dart-sio/mapper-admac reg [2]; sio -> mapper 0, aes -> mapper 1); m1n1 re-reads the mapper at run time (failure 7) | A0 rev 5 (also checks nobody else names that mapper) |
| A1d | The m1n1 SDZ hold keeps the speakers off while Windows runs | **NOT a guarantee**: on the bench the guest keeps raw access to the AP GPIO page (USB-D1/D11), so a guest driver could drive pin 181. Nothing installed in M0..M3 writes it (AppleInput writes only pin 195; AppleAudio has no speaker code). m1n1 re-asserts SDZ low at reset/off only | not settled by any sheet. Closing it: link m1n1's existing deny-by-default AP GPIO filter (`hv_apgpio_filter`, 9275073e, host-tested, not linked) with pin 181 off the allowlist; the cost is a guest-user inventory plus one counter boot (SPEAKER_STAGE3.md 4.5). Required before any speaker sheet (architect R3, 2026-11-17) |
| A1e | An audio power domain that fails to come up only costs its dependent actions | m1n1 skips every action whose block's domain failed (host-tested dependency table); not observed | A1 (failed_mask/skipped_mask) |
| A1f | A SoC watchdog expiry during the A1 plan returns the machine to the stage-1 `Running proxy` by itself, also with the boot CPU stuck in a stalled load | source: reboot() is `bl wdt_reboot; b .` (start.S), so the reset needs no CPU after the arm; bench: every orderly and crash reset is that same SoC watchdog reset and returned in 17-20 s (EXP2423-2425). **Not observed** with a CPU stalled on the fabric; EXP2420 (before RST-1) shows a reset path that did not complete | only if A1 stalls (no proxy 60 s after the USB loss -> operator) |
| A1g | The watchdog CTL / COUNT readback in the armed and disarmed lines shows the arm (CTL 0x4, count growing) | no local source documents the readback; the lines are evidence only and gate nothing (the gate is /arm-io/wdt resolving, the reg wdt_base comes from) | A1 log |
| A2 | The A1 power list (four domains) is complete and sufficient for MCA, ADMAC, SIO DART and I2C3 | inferred from DT `power-domains` | A0 (PS read) + A1 failed_mask |
| A3 | `clk_set_mca_muxes()` on the HV path sets the same muxes as kboot does for Linux | m1n1 source, but on another call path | A1 + H2 audible |
| A4 | The SIO DART is not locked at guest entry | m1n1 dart.c; lock state never observed. If locked, m1n1 leaves it as found and continues; AppleAudio refuses the device on CONFIG.LOCK | A1 bit 6 |
| A5 | t8103 SIO DART uses the first-generation (t8020) register/PTE layout | Asahi DT `compatible`, oracle against m1n1 dart.c | H2 (no DART fault) |
| A6 | Guest identity RAM 0x818000000-0xa00000000 and the alias backing excluded from it match the stage-2 map of the m1n1 that runs | config from the bench m1n1 source; not re-read for integration 628318e7 | H2 (no DART/SError) |
| A7 | GSIV 963/964 are free in the running vGIC and route table | registry (provisional row), route-table host test, MUAUD004 AML | A1 bits 14/15 + H0 resources |

## Codec and analog path (H1, H2, M1-M3)
| # | Assumption | Basis | Settled by |
|---|---|---|---|
| C1 | The PLL rows, ASP and MCA formats for the 64-BCLK link produce correct audio, with Windows 24-in-32 MSB-aligned samples mapped through sample_width 32 / pad 0 | CS42L42 datasheet rows via Asahi; our own format derivation | H2 audible, correct pitch |
| C2 | HP_CTL FULL_SCALE_VOL left at its reset value is the quieter or the safe setting | dB value not in the local sources | H2 level judgement (datasheet item) |
| C3 | Codec soft ramp (SFTRAMP reset 0xA4) plus our 3 dB / 2 ms ramp give no click | source for the registers, not for audibility | H2 operator |
| C4 | Tip-sense polarity and the two-bit decode report plug/unplug correctly | Asahi cs42l42 semantics | H1 |
| C5 | HSBIAS settling 250 ms and detect bound 500 ms | **NOT FROM SOURCE** (conservative; dt-bindings header absent) | M1 (works or HsDetResult timeout) |
| C6 | H-J2a: the sticky HSDET_AUTO_DONE latches while its interrupt is masked | hypothesis | M1 (HsDetResult 0xC00000B5 = rejected) |
| C7 | Headset bias survives a Dx cycle while capture stays prepared (no re-detection then) | plan_init/jack_init do not touch HSBIAS (source); Dx behaviour of the codec unknown | M2b (H3 cycle during capture) |
| C8 | Manual-detect fallback not needed for common headsets | no data | M1 |

## Windows / ACX / KMDF (H1-H3)
| # | Assumption | Basis | Settled by |
|---|---|---|---|
| W1 | ACX asks for exactly 2 RT packets of at most 256 KiB (anything else is refused) | ACX docs give the callback, not the count | H1/H2 (stream opens) |
| W2 | ACX restores streams after D0Entry through callbacks the model accepts in any power state | MS Learn: streams are "moved to their previous state"; which callbacks is undocumented | H3 |
| W3 | Whether ACX pauses or releases streams before D0Exit | undocumented; the model is safe for both | H3 (ModelEvents) |
| W4 | EvtDeviceD0EntryPostInterruptsEnabled runs on every D0 entry | not stated on its page | H1 (first entry), H3 (resume) |
| W5 | Modern Standby (S0 LPI, the only sleep state) sends AppleAudio to Dx | no S0-idle settings in the driver; probably **not** | H3 |
| W6 | ACX deletes streams at PASSIVE_LEVEL | undocumented; a deferred work item covers the other case | H2/H3 `CleanupDeferred` |
| W7 | FreeRtPackets vs cleanup order | undocumented; token makes both orders safe | not observable directly (host-tested) |
| W8 | AMID evaluation through IOCTL_ACPI_EVAL_METHOD works on a Name object | compile-checked only | H1 (device starts) |
| W9 | GetCapturePacket returning STATUS_DEVICE_NOT_READY before the first packet is tolerated | ACX header contract, not behaviour | M2 |
| W10 | No documented ACX per-stream error notification exists (a failed restore is only a receipt) | absence in the pages read | — |
| W11 | The driver runs clean under KMDF Verifier / Driver Verifier | never run | a verifier boot (not scheduled) |

## Glue and process
| # | Assumption | Basis | Settled by |
|---|---|---|---|
| P1 | The Windows glue follows the device model exactly | source-rule tests plus review, not execution | H1-H3 receipts (ModelState vs expectation) |
| P2 | A failed probe in D0Entry, which still attempts the rest of the bring-up before D0Entry fails, is harmless | reasoning | not scheduled |
| P3 | The ModelState byte layout is the same on ARM64 MSVC as on the host (all uint8_t) | host test pins the offsets; MSVC layout not checked | H1 (decoded receipt plausible) |
| P4 | Speaker protection parameters (D7) and SDZ ownership (D8), microphone AOP ownership (D5) | user decisions pending | — (no speaker or AOP sheet exists) |
