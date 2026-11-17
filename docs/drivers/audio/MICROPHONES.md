# J313 built-in microphones (AOP) — note-level design (2026-11-17)

Status: design note only. Nothing implemented, nothing run. The AOP core
protocol source (`drivers/soc/apple/aop.rs` and its RTKit/EPIC helpers) is not
in the local reference set; it is listed as a wanted download. The headset
microphone of the jack (CS42L83 ADC) is a separate, simpler path (section 5).

## 1. Sources inspected
- Asahi `sound/soc/apple/aop_audio.rs` (GPL-2.0-only OR MIT; read, nothing copied),
  `t8103.dtsi` (aop, aop_mbox, aop_dart, aop_admac, aop_audio), `t8103-j313.dts`
  (`&aop_audio { apple,chassis-name = "J313"; apple,machine-kind = "MacBook Air"; }`),
  asahi-audio `firs/j313/mic.json` (user-space gain/mix only).
- m1n1 `proxyclient/experiments/aop_audio.py` (MIT; behaviour reference).
- Not inspected (missing): Asahi `aop.rs` (AOP boot, RTKit endpoints, EPIC transport).

## 2. HARDWARE / ASAHI CONTRACT
- The three PDM microphones are not on the MCA/CS42L83 path; they are behind the
  **AOP** (Always-On Processor), an RTKit coprocessor at `0x24ac00000`
  (+ `0x24a400000` region), mailbox `aop_mbox` (AIC 285–288), its own DART
  `aop_dart` (AIC 300) and its own ADMAC `aop_admac` (`0x24a980000`, 16 channels,
  interrupt output 2 = AIC 321, DART stream 7).
- AOP firmware is iBoot-loaded RTKit. The Linux AOP driver boots/attaches RTKit and
  exposes EPIC services; `aop_audio` talks to the audio service with
  *wrapped calls* (subtype 0x20): ATTACH_DEVICE (0xc3000002) for `pdm0`,
  `hpai` (and `lilb` on some machines), SET_PROP (0xc3000005) for the LPAI channel
  config (3 channels enabled/supported), PDM config, decimator config (120-tap
  coefficients, decimation ratios 15/5/2; a high-frequency variant 10/5/3 with
  1023 taps on newer SoCs), and power state transitions on `hpai`
  (`idle` -> `pw1 ` -> `pwrd`, property 202, with an incrementing cookie).
- Stream: 48 kHz only, exactly 3 channels, period 256 B .. 16 KiB, >= 2 periods,
  DMA from `aop_admac` channel 1. Data is raw (per-mic); asahi-audio applies gain
  (and optionally beamforming) in user space.

## 3. WINDOWS CONTRACT (proposed)
- A separate driver stack, not AppleAudio: `ACPI\\APPL00xx` for the AOP (HID to be
  claimed in the shared registry when implemented), KMDF + ACX capture circuit
  "Microphone Array", one sink pin with 48 kHz / 3 ch / 16- or 32-bit, the
  microphone-array geometry property (positions from macOS/Asahi data — open),
  RT packet stream identical in shape to the headphone render path.
- Gain / beamforming: an APO in capture (MFX) — quality only, no safety role.
- The AOP also serves other functions (ambient light `als`, lid angle `las`),
  so the AOP owner must expose a service interface rather than be audio-only.

## 4. OWNERSHIP OPTIONS (decision D5)
| Option | m1n1 | Windows | Pros / cons |
|---|---|---|---|
| A: Windows owns AOP | maps AOP MMIO, mailbox IRQs, AOP DART MMIO | AOP bus driver: RTKit boot/attach, EPIC, AOP DART tables, child devices (audio, als, las) | ordinary-driver model (matches AppleAns/AppleAudio); most code in Windows |
| B: m1n1 owns AOP RTKit | boots AOP, proxies EPIC calls through a broker | thin capture driver | m1n1 already has RTKit/AFK machinery (AGX/DCP); adds a broker ABI and EL2 logic in a data path |
Recommendation: **A**, consistent with the 2026-11-07 rule (no EL2 brokers in data
paths) and with the DART model accepted for audio; needs `aop.rs` to design the
RTKit/EPIC client and the AOP firmware-version table (versioned module).

## 5. Headset microphone (jack) — can come first

Status 2026-11-17: deterministic plans exist and are host-tested —
`AaMcaPlanRxConfigure/Arm/Run/Stop` (RXB, NO_DATA_FEEDBACK, RX port = BE port,
DMA adapter B; RX port value 4 for port 2 matches m1n1 `audio_capture.py`) and
`Cs42l83PlanCaptureConfigure/PowerUp/PowerDown` (ASP TX 0x4f, ADC + ASP DAO
power, TX enable, SDOUT1/2) and, since 2026-11-17, headset type
detection `Cs42l83PlanHsTypeDetectStart/Finish`, `Cs42l83PlanHsBiasOff`,
`Cs42l83HsTypeDecode` (cs42l42_init/process_hs_type_detect, polled: HSBIAS
2.7 V, HSDET automatic, poll sticky HSDET_AUTO_DONE; CTIA/OMTP = mic present).
J313 DT sets no `cirrus,*` bias overrides, so the binding defaults apply
(ramp rate SLOW, thresholds 15/8/4/1 used only for buttons).
Still missing before a capture sheet:
- U-J2a: the RAMP_SLOW settling time (`hs_bias_ramp_time`, named constant in the
  absent dt-bindings header) and the auto-detect timeout -> machine-table
  parameters; the plan refuses 0, there is no code default.
- H-J2a hypothesis: the sticky HSDET_AUTO_DONE latches while its interrupt is
  masked (the driver polls); first headset checkpoint confirms or rejects.
- manual-detect fallback for HEADPHONE/INVALID results (cs42l42_manual_hs_type_detect);
  without it such plugs are treated as no-mic (fail-closed, headphones still play).
- ACX capture circuit and the ADMAC RX channel path in the driver.
CS42L83 ADC -> MCA port 2 -> FE cluster 0 RXB -> ADMAC channel 3 (machine table
`headphone.admac_rx_channel`). Needs: codec capture plan (ASP TX, ADC power,
headset type detection = U-J2), MCA RX plan (RXB conf incl. NO_DATA_FEEDBACK,
`RX_SERDES_PORT` = portmask), ACX capture circuit with the jack. No new firmware.

## 6. PORTABILITY
Machine/SoC-specific: AOP MMIO/IRQs, AOP DART stream, aop_admac channel, mic count
and geometry, decimator coefficient set (two variants already exist), EPIC device
names (`lilb` present only on some machines), AOP firmware version -> layout table.
All of these go into the machine table / a versioned AOP-layout module; the capture
circuit and RT stream code are machine-independent.

## 7. WHAT IS STILL UNKNOWN
U9 AOP firmware state at guest entry (running? who booted it?); U10 the AOP/EPIC
transport (needs `aop.rs`); U11 AOP DART lock state and stream use under the HV;
mic geometry for the Windows array descriptor; whether the decimator coefficients
are firmware-version dependent on 15.x macOS-installed firmware.

## 8. Hardware checkpoints (later, after the headphone sheets)
C0 read-only AOP inventory (ADT + mailbox state) — C1 headset mic capture —
C2 AOP attach + power-up via the chosen owner — C3 3-channel capture levels.
No sheet exists yet.
