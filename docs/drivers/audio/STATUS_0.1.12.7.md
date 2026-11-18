# AppleAudio 0.1.12.7: what is proven, what is not (2026-11-18)

Package `drv-audio-pkg-26e83fcc` (audio/h2-stream 26e83fcc4; claude/driver-audio-63dee2 8e0ef7973), sys
06f95093d977ffc003bf5a830e3472366f559cd8581a0afcc84e8d204334ca49. Hardware: m1n1 audplat-fnset 3ed910f0 + Mu MUAUD004,
J313, wired 4-pole headset.

## Proven once on hardware

| Function | Experiment | Evidence |
|---|---|---|
| Driver start: add path, circuits, I2C3 + CTL_EN, CS42L83 DEVID, codec init/mute/jack init, endpoints | EXP2705, EXP2726 (0.1.12.4/0.1.12.5; unchanged in 0.1.12.7) | D0STEP 499, DEVID 0x0042a83a, endpoints present |
| Render, exclusive event-driven (2 packets, 3840 B) | EXP2742 run A, EXP2743 | all stream steps 0, v963 223 / 2 s, admacErrors 0 |
| Render, exclusive timer-driven (1 packet, 4096 B, chunk 2048) | EXP2743 run B | all steps 0, completedAtPause 419 in ~2 s |
| Render through the shared engine (1 packet, 20480 B, chunk 10240) at 48 kHz / 32-bit / 24 valid | EXP2743 tone | PREPARE/RUN 0, v963 ~37/s, 10.2 s; Pavel: tone heard, even, moderate level |
| Codec output path at Run | EXP2742/2743 | PWR_CTL1 0x96, HP unmuted, mixer -20 dB both channels, PLL locked |
| Jack plug / unplug of the headset (tip sense, 500 ms poll) | EXP2744 | 0x8 -> 0x1 -> 0x8 within seconds, JackRcpt changes +1 each, pollErrors 0 |
| Headset capture through the shared engine (1 packet, 20480 B) | EXP2745 | all steps 0, admacErrors 0; quiet peak -65.5 / RMS -90.0 dBFS; taps/speech peak -41.1 / RMS -72.4 dBFS |

## Not tested yet (each needs its own sheet)

- other sample rates and formats: 44.1 kHz (the odd-frame "whole buffer twice" chunk), 16-bit, mono;
- long playback (minutes to hours: counters, drift, ADMAC errors) and long capture;
- start/stop repeated, and start/stop under CPU/IO load;
- pause/resume within a stream, and render + capture together (full duplex, M3);
- plug and unplug during playback/capture; plug of plain 3-pole headphones (HsMic 0 path); OMTP headsets;
- Modern Standby / D-state cycles with and without a stream (H3);
- device disable/enable and driver reinstall while the endpoint is in use;
- the click question at stream start/stop (not answered in EXP2743);
- event-driven shared-engine path (the engine chooses timer-driven; no lever known).

## Headset microphone level (EXP2745: tap -41 dBFS peak)

Gain stages on the CS42L83 headset-mic path (Linux `include/sound/cs42l42.h`, `sound/soc/codecs/cs42l42.c`, which
`cs42l83-i2c.c` reuses unchanged except MCLK_CTL's default):
- HSBIAS (headset bias): our headset detection leaves it on at 2.7 V when a microphone is detected (HsMic 1 in
  EXP2739/2744); Linux's detect path does the same (its init text says 2.7 V; that part was read as a summary only);
- ADC digital volume `ADC_VOLUME` (0x1D03): -97..+12 dB in 1 dB steps, reset default 0x00 = 0 dB;
- ADC digital boost `ADC_CTL` bit 0 (`ADC_DIG_BOOST`, "ADC Boost Switch"): reset default off (boost amount not in the
  driver source; the datasheet value is the reference);
- HPF on (1.86 Hz) / wind filter off (`ADC_WNF_HPF_CTL` 0x71 reset default).
**Linux and Asahi program none of these for the headset mic**: no write to ADC_CTL/ADC_VOLUME at probe, detection or
capture start, no setting in macaudio.c, and no UCM profile for Apple. 0.1.12.7 does the same (reset defaults). So
-41 dBFS peak for a tap and speech near a headset mic is what the Linux defaults give; it does not point at a
missing bias (the path responds +24 dB over quiet). Levels for users are a product decision: expose an ACX volume
element on the capture circuit mapped to ADC_VOLUME (and optionally a "Microphone Boost" mapped to ADC_DIG_BOOST),
so Windows' level slider works, instead of a fixed driver gain. 0.1.12.9 adds the Rx codec snapshot at Run, which
records ADC_CTL / ADC_VOLUME / HS_BIAS and friends on the next capture run.

## Next packages

- **0.1.12.9 (prepared, compile-checked, not packaged):** 0.1.12.7 + Rx codec snapshot + `ForceJackPlugged`
  (diagnostic, default 0, for unattended regression). DiagRtCached (0.1.12.8) is removed: never run, not needed.
- Then: capture volume element (ADC_VOLUME), the untested list above, one sheet each.
