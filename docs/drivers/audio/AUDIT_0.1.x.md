# AppleAudio pre-bench audit (2026-11-17, round 3)

Trigger: the ADMAC descriptor-length defect reached a "hardware-ready" package
(0.1.2.0). This audit covers 0.1.4.0 (324e214f) and records the fixes that
became 0.1.6.0 (commits 72cefb50b, eaad56163). Offline only: source, the ACX
1.1 headers in the pinned WDK (km/acx/km/1.1), the local cirrus cs42l42
sources and host tests. Line numbers refer to eaad56163.

## Verdict
Four real defects in 0.1.4.0. All are fixed, each with a regression test. 0.1.2.0,
0.1.3.0, 0.1.4.0 and 0.1.5.0 must not be installed. The run sheets use 0.1.6.0
(drv-audio-pkg-eaad5616).

| # | Defect in 0.1.4.0 | Effect on the bench | Fix | Regression test |
|---|---|---|---|---|
| F1 | Nothing ever cleared `Muted` (no ACX volume/mute element exists), so the mixer stayed at 0x3f (mute) | H2 silent; the failure would have been blamed on MCA/NCO/ADMAC | The mixer leaves mute only through a ramp in render Run; the level is capped by the machine table `hp_max_db` | `test_mixer_leaves_mute_only_by_ramp_in_render_run`, `TestHearingSafety` |
| F2 | `AaAdmacStart` reset `CompletedPackets` on every Run | after Pause→Run, ACX packet numbers and positions jumped back to 0 and the DMA restarted at ring slot 0 | The counter resets only in Prepare; Run pushes from `CompletedPackets % 2` | `test_packet_sequence_and_dpc_race`, `TestStreamDerivations` |
| F3 | Run set `Running` before pushing the descriptors, outside StreamLock | a DPC could push into a half-written 4-word descriptor FIFO entry (narrow window) | Channel setup and both pushes run under StreamLock, with `Running = success`; Pause clears `Running` first | same |
| F4 | Probe relied on the codec reset default for the mixer | after a warm reboot with no codec reset, a stale mixer level could remain (HP was still muted) | Probe writes mixer mute after `plan_init` | probe-order assertion |
| (r2) | DMA length = 16 KiB-rounded buffer | fixed in 0.1.3.0 | — | `test_dma_length_is_the_acx_packet_size` |

## 1. Lengths, periods, positions, descriptor counts

| Quantity | Source of truth | Used at | Value (48 kHz) | Test |
|---|---|---|---|---|
| Frame bytes | `AA_HP_CHANNELS` × `AA_HP_CONTAINER_BYTES` (apple_audio_hw.h) | ACX format nBlockAlign/SampleSize/nAvgBytesPerSec (circuit.c:110-116), packet validation (circuit.c:340), position (468), capture QPC (487) | 8 | `TestStreamDerivations` (link channels × sample_width/8 = 8) |
| MCA sample width / channels | same constants | `AaMachineHeadphoneLink` | 32 bit, 2 | same |
| ADMAC bus width / frame | same constants | admac.c:46 → `AaAdmacPlanChannelSetup` | BUS_WIDTH 0x12 | same (BUS_WIDTH value) |
| Codec ASP slot size | `AA_HP_CONTAINER_BYTES` | link `plan_configure` (headphone.c:134), `plan_capture_format` | width code 3 | same |
| Packet size | ACX `PacketSize` (EvtAcxStreamAllocateRtPackets) | `S->PacketBytes` (circuit.c:342); ADMAC descriptor length (admac.c:27); positions | ACX choice, e.g. 3840 | `TestRtRing` (validity: whole frames, 4-byte multiple, ≤ slot) |
| Allocation size | `AaDmaAllocate`: PacketSize rounded up to a 16 KiB DART page (dart.c:84) | MDL / RtPacketBuffer only (circuit.c:361); never the DMA length | 16384 | dma-length regression test |
| Packets per stream | `AA_RT_RING_PACKETS` = 2 | ACX PacketCount check (circuit.c:340), ring index | 2 | `TestRtRing` |
| IOVA slot | `AaRtSlotBytes(window)` = window/4 | dart.c:85,106 (render 0..1, capture 2..3) | 256 KiB | `TestRtRing` (no overlap) |
| Descriptors in flight | 2 pushed at Run (admac.c:53,61); 1 re-push per completion (admac.c:114-122) | — | ≤ 2 | F2 test (`AaRtPacketIndex` continuation) |
| Packet number to ACX | `CompletedPackets` (monotonic; reset in Prepare, headphone.c:203) | NotifyPacketComplete(n-1), GetCurrentPacket, LastCapturePacket = n-1 | — | `TestRtRing`, F2 test |
| Position (frames) | completed × PacketBytes / frame bytes | GetPresentationPosition (circuit.c:468) | 100 packets = 48000 | `TestRtRing` |
| Capture packet start QPC | completion QPC − rounded(frames × f_qpc / rate) | GetCapturePacket (circuit.c:487) | 10 ms back | `TestRtRing` (48 k / 44.1 k, no underflow) |
| HW FIFO | `AaAdmacFifoBytes(word)` = 0x30 × word | FIFOCTL (plan) and GetHwLatency (circuit.c:425) | 192 B | `TestStreamDerivations` |
| SRAM carveout | block 0 of TX_SRAM or RX_SRAM, chosen by channel parity | admac.c (parity checked against the direction) | 2048 B | ADMAC plan tests (r1) |

## 2. Headphone volume / gain / mute (hearing safety)

Gain stages from DMA to the jack, with every writer:

| Stage | Register (CS42L83 = cs42l42 map) | Reset / initial | Writers (only these) |
|---|---|---|---|
| Windows endpoint volume | software in the audio engine (no ACX volume element exists) | user | — |
| Codec mixer A/B | MIXER_CHA_VOL 0x2301 / CHB 0x2303; code = attenuation in dB, 0x3f = mute (cs42l42 `mixer_tlv` -63 dB step 1 with the mute flag; reset 0x3F, cs42l42.c:115,117) | 0x3f | (a) probe: mute after `plan_init`; (b) link up: mute **before** `plan_unmute` (headphone.c:136); (c) render joining a capture-only link: mute (119); (d) render Run: ramp mute → target (234); (e) render Pause: mute first (248); (f) render leaving a capture-held link: mute (164). All go through `plan_mixer_ramp`; the source test forbids any other `mixer_reg(` call. |
| HP analog mute | HP_CTL 0x2001 bits 3:2 (ANA_A/BMUTE; reset 0x0D = muted) | muted | `plan_init` (mute), `plan_unmute` (unmute, last op, after the PLL lock), `plan_mute` (link down), `plan_hp_mute` (capture-only link: muted; render join: unmuted with the mixer at mute) |
| HP full-scale | HP_CTL bit 1 (FULL_SCALE_VOL), reset 0 | untouched (no writer; the field's dB value is not in the local sources: datasheet item) | none |
| Codec digital soft ramp | SFTRAMP_RATE 0x100A, reset 0xA4 | untouched (slower than Asahi's 0xA1: longer fade) | none |
| Speakers | — | SDZ low (m1n1), no speaker circuit | none |

Proof that the first tone (H2) starts muted and ramps:
1. Before the first Run the mixer is 0x3f by (a) and (b). (b) runs before `plan_unmute`, the only op that clears HP_CTL mute.
2. Render Run order (headphone.c:211-238): TX arm → ADMAC start → TX SERDES enable → `MixerRamp(-63 → target, 3 dB, 2 ms)`. Data flows before any gain, so the jack never sees a stale buffer at level.
3. Target = `AaHpTargetDb(VolumeDbX100 = -2000, hp_max_db = -20)` = -20 dB. There is no path above the ceiling (no volume element; positive requests clamp to the ceiling; `TestHearingSafety`).
4. The ramp is monotone, at most 3 dB per step, ends exactly at -20 dB and fits one plan (15 steps, about 30 ms). Refused instead of truncated: a ceiling above 0 dB, step 0, or too many steps.
5. H2 level at the DAC: tone -20 dBFS + mixer -20 dB = **-40 dBFS**, before the Windows volume. Pause and Release mute first.

## 3. IRQL and locking

| Context | IRQL (ACX 1.1 / WDF headers) | Locks taken | Touches |
|---|---|---|---|
| ISR `AaAdmacIsr` | DIRQL | none | reads/acks CHAN_INTSTATUS of both channels (Machine, Mem, AdmacChannel are set in PrepareHardware, before the interrupt connects) |
| DPC `AaAdmacDpc` | DISPATCH | StreamLock (spin) | report drain, descriptor re-push, `AcxRtStreamNotifyPacketComplete` (`_IRQL_requires_max_(DISPATCH_LEVEL)`) |
| Stream Prepare/Release (`EVT_ACX_STREAM_PREPARE/RELEASE_HARDWARE`) | PASSIVE (`_IRQL_requires_max_(PASSIVE_LEVEL)`) | LinkLock (wait) → I2cLock (wait) | codec I2C, MCA plans, link refcount |
| Stream Run/Pause | PASSIVE | I2cLock (codec ramp/mute); StreamLock around `AaAdmacStart` (MMIO plans only, no delays) and the `Running` flag | MCA/ADMAC/codec |
| GetCurrentPacket / GetPresentationPosition / GetCapturePacket / SetRenderPacket | PASSIVE | StreamLock (snapshot) | counters only |
| AllocateRtPackets / FreeRtPackets | PASSIVE | none (DART L2 writes plus an invalidate plan; one stream per direction; separate slots) | DART tables |
| Jack timer `AaJackPollTimer` | PASSIVE (`ExecutionLevel = WdfExecutionLevelPassive`) | I2cLock, then LinkLock → I2cLock | tip sense, headset detection (delays use KeDelayExecutionThread) |
| Jack presence callbacks | PASSIVE | none (reads two BOOLEANs) | — |
| D0Entry / D0Exit / ReleaseHardware | PASSIVE | as Prepare/Release (Quiesce); the timer is stopped with wait before Quiesce | everything |

Lock order is always LinkLock → I2cLock; StreamLock is innermost and never held across I2C. Two circuits can call back concurrently. The
two directions write disjoint MCA SERDES/ADMAC registers. The shared codec and link
state is serialized by LinkLock (Prepare/Release/detection) and by per-op I2cLock.
Residual risk (documented, not a defect): headset detection on plug rewrites
DAC_CTL2 (pulldown/clamp/HPF) while a render stream may be running. Asahi does
the same on plug.

## 4. Failure paths: what stays powered or unmuted

| Failure point | State left | Safe? |
|---|---|---|
| Probe: DEVID mismatch / I2C error | codec untouched, or after `plan_init`: global power on, blocks off, HP muted, mixer muted (F4); device fails start | yes |
| Probe: jack-init plan fails | as above; the device fails start | yes |
| Headset detection error / timeout | HSBIAS grounded (`plan_hs_bias_off`), HsMic 0, receipt written; playback unaffected | yes |
| LinkAcquire (first user) fails at any step | `LinkDown`: HP mute, back to the oscillator, PLL off, playback blocks off, FE clocks/NCO/port off; mixer muted from step (b) | yes |
| LinkAcquire (render joins capture) fails | mixer muted (first op); HP may stay muted or unmuted, either way silent | yes |
| Capture Prepare fails after LinkAcquire | ADC/ASP TX powered down, `LinkRelease` (link down when last) | yes |
| Run fails (arm / ADMAC / SERDES / ramp) | `StreamPause`: mixer mute, Running false, SERDES off, ADMAC stopped; still prepared, so ACX Release tears down the link | yes (silent) |
| AllocateRtPackets fails midway | buffers unmapped and freed; the DART stream stays enabled with empty tables until D0Exit/ReleaseHardware (`AaDartShutdown`) | yes (translation on, nothing mapped) |
| I2C failure during LinkDown / mute | best effort; the codec may stay clocked. Mixer mute is the first write of every stop path. If even that fails, the last level is ≤ the ceiling | bounded |
| D0Exit / ReleaseHardware / surprise removal | Quiesce (capture then render: pause → mute → release → link down), DART stream off, MMIO unmapped | yes |

## Host-test coverage added in this round
`TestHearingSafety` (mute code, ceiling clamp, ramp monotonic/bounded/exact,
refusals), `TestStreamDerivations` (frame constants across link/ADMAC/codec,
FIFO, resume packet index, descriptor length), Windows source rules F1-F4.
Audio suites: 27 tests OK.

## Addendum: cross-review audio-0160 (drv-webcam line) -> 0.1.7.0 (a685721d)
All six findings verified against eaad56163 and fixed; 0.1.6.0 is not to be staged.

| # | Finding | Verified | Fix | Regression |
|---|---|---|---|---|
| 1 | D0Exit freed the DART tables while ACX RT packets stayed Mapped: no audio after sleep | yes (traced) | `AaDartSuspend` (translation off, tables + PTEs kept) at D0Exit, `AaDartResume` at D0Entry; tables freed only in ReleaseHardware; `AaDmaUnmap` clears Mapped even without tables | `test_review_0160_dx_keeps_streams_and_mappings` |
| 2 | Jack timer re-armed inside its callback; `WdfTimerStop(TRUE)` could leave a queued re-arm that ran after ReleaseHardware unmapped I2C | yes | `JackPollEnabled` under `JackLock` checked before re-arm; `AaJackPollStop` = flag off, then stop-and-wait (D0Exit and ReleaseHardware); I2C refuses when unmapped | `test_review_0160_jack_timer_cannot_rearm_after_stop` |
| 3 | `Strm[dir]` released at stream ReleaseHardware, not at deletion: re-prepared stream lost notifications; a second stream could share/free the first one's buffers | yes | slot owned from CreateStream until the ACXSTREAM `EvtCleanupCallback`; CreateStream/Allocate refuse while owned or allocated; FreeRtPackets of a non-owner never touches the slot | `test_review_0160_stream_slot_owned_until_cleanup` |
| 4 | D0Exit cleared Prepared/LinkUsers behind ACX | yes | `AaHeadphoneSuspend`: hardware off, logical state kept, running streams marked ResumeRunning; `AaHeadphoneResume` after the probe rebuilds the link for the kept users and restarts them (ramp from mute); an ACX Pause/Release during Dx cancels the restore and touches no hardware | same as #1 |
| 5 | Ramp overflowed the 48-op plan above -15 dB | yes (arithmetic) | step widened to ceil(span/16) when needed; compile-time invariant (16 steps x 4 dB >= 63) | host test over every target -63..0 |
| 6 | ADMAC STATUS_ERR acked and ignored | yes | ISR records it; DPC stops SERDES + channel, marks Faulted, counts; work item mutes the mixer and writes AdmacErrTx/AdmacErrRx | `test_review_0160_admac_error_stops_muted_and_counts` |

ACX contract used (MS Learn, quoted by the fetch): acx-device-enumeration "ACX Moves the streams (if
any) to their previous state before the device was powered down" after D0Entry; acx-streaming "The
stream buffer is a system resource and you should release it only when the user mode client closes
the stream's handle", FreeRtPackets "might happen after the driver processes the WDF release hardware
callback". The docs do not say whether ACX pauses/releases streams before D0Exit; 0.1.7.0 is correct
either way (state kept and restored, or already released and untouched). First hardware check of
this contract: a sleep/resume sheet (H3) after H2.
