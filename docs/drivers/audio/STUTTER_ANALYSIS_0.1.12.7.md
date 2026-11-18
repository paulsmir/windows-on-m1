# Browser playback stutter on 0.1.12.7: position contract, options, receipts, a listener-free check (2026-11-18)

This is offline analysis of sources and documentation. Nothing has been built for it. The architect reads it before any package.

**Observation** (architect, 2026-11-18 evening, 0.1.12.7 guest):
- Pavel played YouTube in the browser and heard intermittent stutter ("как будто он запинается немного").
- Two bench windows of about 20 s were read: one he called clean, one stuttering. They are identical:
  - IRQ v963 375 per 10 s, the exact nominal rate: one packet of 20480 B, chunks of 10240 B = 1280 frames = 26.67 ms at 48 kHz;
  - admacErrors 0; one stream, no restart;
  - format 48000 / 2 ch / 32-bit container / 24 valid bits;
  - CPU 10 % on average.

Sources:
- the current code:
  - `windows/src/circuit.c`: AaEvtGetPresentationPosition, AaEvtGetCurrentPacket, Snap;
  - `windows/src/admac.c`: AaAdmacIsr, AdDrain;
  - `common/src/apple_audio_hw.c`: AaRtPositionFrames;
  - `tools/audio/audio_tone.ps1`.
- MS Learn:
  - "ACX streaming", Timer-driven buffers section;
  - EVT_ACX_STREAM_GET_PRESENTATION_POSITION; EVT_ACX_STREAM_GET_CURRENT_PACKET;
  - IMiniportWaveRTStream::GetPosition;
  - Low Latency Audio.
- The SYSVAD sample `audio/sysvad/EndpointsCommon/minwavertstream.cpp` (GetPosition / UpdatePosition).
- Asahi Linux:
  - `drivers/dma/apple-admac.c`: admac_cyclic_read_residue, admac_tx_status, `residue_granularity`, FIFOCTL;
  - `sound/soc/apple/mca.c`: mca_pointer.

## 1. What a timer-driven stream must report, and what we report

**Contract (MS Learn, ACX streaming, timer-driven):**
- The engine reads EvtAcxStreamGetPresentationPosition. The page says the client uses that value "to determine how many frames can be written".
- The client writes "starting at the position it last wrote to through the position the driver reports".
- The page states the granularity rule directly:
  - the presentation position "needs to be updated more than once per pass through the buffer";
  - "The more granular the position, the less likely you are to experience glitching";
  - its example of a design that "would behave reasonably well" is a 20 ms buffer split into ten 2 ms chunks.
- QPCPosition is the counter at the time the position was valid.
- No page gives a numeric accuracy or a monotonicity rule. Monotonic is implied: the position counts frames consumed.
- EvtAcxStreamGetCurrentPacket is a packet index (0-based). With PacketCount 1 it carries no position within the buffer.
- ACX exposes no hardware position register.
- What the samples do:
  - SYSVAD (WaveRT) computes the position from elapsed QPC × byte rate at every GetPosition call. That is a continuously advancing position, read at the moment of the query.
  - The ACX AudioCodec sample (MS Learn snippet) calls UpdateStreamPosition, then reads QPC at the same moment, then returns.
  - Both are virtual devices.
- Linux on the same hardware reports the PCM pointer at DMA burst granularity:
  - `mca_pointer` → snd_dmaengine_pcm_pointer → `admac_tx_status` → `admac_cyclic_read_residue`;
  - that function reads the channel's residue register (bytes left in the current descriptor), with a race rule against the report ring;
  - `residue_granularity = DMA_RESIDUE_GRANULARITY_BURST`;
  - the FIFO threshold is 0x18 words, so a burst is about 96 B = 12 frames ≈ 0.25 ms. This is derived from the FIFOCTL comment, which reads "seem to".
- PipeWire on Asahi schedules on that pointer with timers, the same model as the Windows timer-driven engine.

**What 0.1.12.7 reports (source):**
- `PositionInBlocks = CompletedPackets × 1280`, which counts whole DMA chunks completed (AaRtPositionFrames).
- `QpcPosition = LastCompletionQpc`. That QPC is taken in the DPC (AdDrain), not in the ISR, so DPC latency shifts it late.
- So the position stands still for 26.67 ms and then jumps by 1280 frames. That is two updates per 53.33 ms pass through the buffer: formally "more than once", but at the coarsest end of the rule. MS's own example is 2 ms steps.
- The position never runs ahead of the data the DMA has fetched. It only lags it, by between 0 and 26.67 ms plus the DPC delay.

**What that does to the engine, which works on a 10 ms period (derived; HYP where marked):**
- Ten-millisecond wakes against 26.67 ms steps repeat every 80 ms: three chunk boundaries fall in eight wakes. Per wake, the freed space the engine sees is 0, 0, 1280, 0, 0, 1280, 0, 1280 frames. The true rate is 480 frames per 10 ms.
- On five wakes in eight the position has not moved, so no space is free. On the other three, 2.67 periods are freed at once.
- **HYP:** the shared engine pumps its clients by the space it can write. A client that buffers about one period, as a browser's low-latency WASAPI stream usually does, is not pulled for 20 ms and then is asked for 26.67 ms at once. It underruns, and the engine plays silence or a gap for that client. Whether the gap is audible depends on how much the client has buffered at that moment. That fits "intermittent" and "perfect, then seconds later the same".
- **HYP:** the same steps also drive IAudioClock / presentation-time estimates, which A/V sync in a video player uses.
- None of this shows on the hardware counters. The DMA always finds a descriptor, so v963 stays exact and admacErrors stays 0: exactly the bench reading.

**Could the tone test have missed it? Yes, for two independent reasons:**
1. `audio_tone.ps1` plays through `System.Media.SoundPlayer.PlaySync` (MME/waveOut). That path buffers far more than one engine period. A client with a deep buffer is never starved by a bursty pump, so the tone itself most likely never glitched. The test did not exercise the failing mode at all.
2. Even where a fragment is repeated or skipped, a steady sine hides it badly. A dropped or repeated block of a stationary sine is a phase jump. At a moderate level and with no reference signal it is easy to miss, or to hear as "even".

The tone test therefore proves the DMA, IRQ and codec path. It does not prove the timing contract with a low-latency client.

**Alternative causes kept open (ranked below the position):**
- (b) Stale data fetched by the DMA. This needs the engine's writes to land behind the DMA fetch. The position never runs ahead of the fetch, so this needs the engine to write late. It is not excluded: the 0.1.12.7 receipts cannot see it.
- (c) Sample-rate drift handling in the engine. The steady rate (exactly 37.5 /s) makes this unlikely.
- (d) Something in the browser's own pipeline. Not excluded without a second client.

The receipts of section 3 and the check of section 4 separate the position cause from (b) and (d).

## 2. Options, ranked

| Rank | Option | What changes | Cost | Risk |
|---|---|---|---|---|
| **1** | **Residue-based position** (the Linux method) | AaEvtGetPresentationPosition and the capture-side equivalent read the channel's `REG_RESIDUE` (0x8064 + ch × 0x200, already defined as AA_ADMAC_REG_RESIDUE) and the report ring under StreamLock. The position is `CompletedPackets × chunk + chunk × pendingReports + (chunk − residue)`, where pendingReports are reports in the ring that the DPC has not drained yet. The Linux race rule applies: read ring, residue, ring, residue; if the second residue is larger, a descriptor load happened between the reads, so take the first ring's count + 1. QPC is read at the residue read. Clamped to monotonic and to at most (completed + in-flight) × chunk. Fallback to the chunk-step value, counted, if the residue is out of range (> chunk) | Small: one pure function in common/ (host-testable with a model of the ring and residue race), about 40 lines in admac.c/circuit.c, 4 MMIO reads per query. Also needs the RING_READ_SLOT / RING_WRITE_SLOT fields (not in our header yet) | Low to medium. The register semantics come from Linux on this controller, but our ring use (2 descriptors in flight) is not identical to Linux's (up to 4). The first run must show residue samples counting down within each chunk; the receipt and the fallback counter cover this. The position measures fetch into the ADMAC FIFO, which is ahead of the I2S output by the FIFO depth; GetHwLatency already reports that FIFO. Granularity about 0.25 ms (burst) |
| 2 | Time interpolation between completions | position = completed × chunk + min(elapsed since the completion QPC × rate, chunk − margin) | Smallest code, no new MMIO | Medium. It reports progress the DMA may not have made (DMA stall, IRQ-to-completion offset), and an overestimate lets the engine overwrite data not yet fetched, which is a new glitch. It needs the completion QPC stamped in the ISR and a safety margin, and it is never better than option 1. Use it only if the residue proves unusable |
| 3 | Smaller DMA chunks for one-packet streams | e.g. 8 chunks per buffer = 2560 B = 320 frames = 6.67 ms, at most 4 in flight (the ring has 4 slots), 150 IRQ/s | Moderate: AaRtChunkBytes / AaRtDescriptor and their tests, the descriptor refill logic, a 44.1 kHz frame-alignment review | Medium. Steps are still 6.67 ms, coarser than MS's 2 ms example. IRQ rate ×4. A DPC delayed beyond (in-flight − 1) × chunk starves the DMA (an ADMAC error and fault stop, where today the margin is 26.67 ms). It can be added on top of option 1 later if latency matters, but it is not the fix |
| 4 | Steer the shared engine to the event-driven 2-packet path | the engine chose timer-driven although the INF sets `PKEY_AudioEndpoint_Supports_EventDriven_Mode = 1` | Unknown: no documented lever found, so research first | High uncertainty. Even in event-driven mode the presentation position still serves IAudioClock and would still step. Last |

Fixes that go with option 1 regardless:
- stamp the completion QPC in the ISR (AdAck), not in the DPC. AcxRtStreamNotifyPacketComplete asks for "the QPC value taken as close to packet completion as possible", and the event-driven path uses it;
- keep GetCurrentPacket as it is (packet index, contract satisfied);
- apply the same change to the capture direction (timer-driven capture also reads the position). GetCapturePacket stays packet-based.

## 3. The receipts that would have shown it

All are written at Pause/Release from nonpaged state, like StreamRcpt, per direction:

- **PosRing**: the last 64 position queries. Each entry: QPC at the query (µs since Run), reported frames, CompletedPackets, raw residue, raw report ring, the path used (residue / fallback).
  Aggregates over the whole run:
  - query count;
  - queries with zero advance since the previous query;
  - the largest step in frames;
  - the largest gap between queries;
  - `NonMonotonic` (must be 0);
  - `ResidueRejects`.
  - On 0.1.12.7 this would have shown 5 of 8 queries with zero advance and steps of exactly 1280.
- **Completion timing**:
  - per-second completed-chunk counts (a ring of the last 64 seconds);
  - minimum and maximum interval between completions (ISR QPC);
  - maximum ISR-to-DPC latency.
  This catches the DMA side that the 10 s v963 window averages out.
- **Engine write offsets**: in timer mode the engine writes the buffer directly, and no callback reports the write position. They can be inferred without touching the buffer:
  - at each chunk completion (DPC), read 16 probe words spread over the chunk just fetched and compare them with the copy saved at the same chunk's previous completion;
  - equal and non-zero means the DMA fetched the same data as a lap earlier, so the engine did not write that region in time. Count it as `StaleChunks`; the probe bitmap of the latest event estimates the engine's write cursor (about 1.7 ms resolution);
  - equal zeros are counted separately (silence is ambiguous);
  - a region the engine already rewrote for the next lap reads as different, a safe false negative;
  - cost: 16 uncached reads and 16 stores per completion.
  The buffer is never written: an earlier sentinel idea would overwrite engine data under a residue-based position and is rejected.
- **DMA-side underrun indicator**: none found. Neither apple-admac.c nor mca.c reads an underflow status, and the ADMAC only signals an empty descriptor ring, which is our existing admacErrors. `StaleChunks` is the data-level substitute.

## 4. A bench check with no listener

- **Codec loop-back**: the CS42L83 register map that Linux uses (`include/sound/cs42l42.h`) has no digital loop-back from the DAC/ASP RX path to the ADC/ASP TX path, so there is no on-codec loop-back.
- **Cable loop-back through the jack**: HP left through a DC block and an attenuator into the mic contact of a TRRS plug. It would need a custom cable, an operator, and a mic load that passes headset detection. HSBIAS sits at 2.7 V on the mic contact, so a DC block is mandatory. Possible for a later attended sheet; not unattended.
- **Recommended: a user-mode WASAPI test tool** (new, C++, built on the builder, run over SSH with ForceJackPlugged = 1 and an empty jack):
  - it renders a known pattern through the shared engine as a Chrome-like client: event-driven, a 10 ms or minimum IAudioClient3 period, a small buffer;
  - the pattern is a click train every 480 frames, each click carrying a 16-bit frame index in the sample values (or an exact 24-bit float ramp);
  - at the same time it captures the endpoint's **loopback** stream (the engine's mix);
  - it reports discontinuities per minute (missing or repeated frames, inserted silence), the client's own GetBuffer / padding starvation counts, and IAudioClock position against QPC.
  This turns stutter at the client/engine level, the hypothesis of section 1, into a number.
- **Coverage split**: loopback taps the mix before the driver, so DMA-level stale fetches are covered by the driver's `StaleChunks` receipt. Together the two give a number at both levels.
- **Run order**:
  1. the tool can run on the current 0.1.12.7 guest with no driver change, giving a baseline number (a falsifiable checkpoint: a non-zero count with the 26.67 ms beat confirms the cause);
  2. then the same run on the fixed package (expected 0).
- **Optional second number**: an ETW trace of the Windows audio stack's glitch events (the WPR audio profile, analysed with WPA). Which provider and events exist on the guest is unverified (HYP); by the guest-ETW rule, delete the ETL after fetch.

**Proposed AUDIO-R1 stutter step** (added to the sheet once the tool exists):
- 60 s of the pattern through the tool with ForceJackPlugged;
- pass when all hold: discontinuities 0; client starvation 0; `StaleChunks` 0; `NonMonotonic` 0; `ResidueRejects` 0;
- PosRing shows no query with zero advance while running, and steps of at most about 1 ms.
