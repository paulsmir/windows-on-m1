# EXP2739 (attended H1 + H2, AppleAudio 0.1.12.5): why the tone did not play, and what the next package records

Offline analysis, 2026-11-18. Evidence: `.local/experiments/EXP2739-aud-h12/evidence/` (devparams-after-tone.txt,
after-tone-decoded.txt, run.log). No build until the architect has read this.

## 1. The receipts decoded

`ModelEvents` (ULONG[16] by `enum aa_model_event`, counted only when the model accepts the event,
`headphone.c AaModelSubmit`), full value from devparams-after-tone.txt:

| idx | event | count |
|---|---|---|
| 0 | PREPARE_HW | 1 |
| 2 | D0_ENTRY | 1 |
| 3 | POST_IRQ | 1 |
| **6** | **CREATE** | **55 (0x37)** |
| 7 | ALLOC | 0 |
| 8 | FREE | 0 |
| 9-12 | PREPARE, RUN, PAUSE, RELEASE | 0 |
| **13** | **CLEANUP** | **55 (0x37)** |
| others | | 0 |

`ModelState` (struct aa_dev_model): res 1, res_wanted 1, hw_ok 1, power 2 (D0), probed 1, dart_tables 0, dart_on 0,
mixer_muted 1, in_restore 0; render direction (byte 9..): acx 0 (STOP), power 2, hw 0 (OFF), faulted 0, owned 0,
owner 0, no stream id exists, no packet token, pk_alloc 0; capture likewise idle.

**State:** the audio engine created a render ACXSTREAM 55 times, and every one was deleted again
(CREATE = CLEANUP; a second CREATE is only accepted after the previous CLEANUP, so they alternated).
**No stream ever reached the model's ALLOC**, so no PREPARE, RUN, DMA, MCA or mixer-ramp action ran. The mixer stayed at
mute and the codec output path stayed powered down. The 0.32 s "PlaySync" is the engine giving up after its
retries. That matches no v963 and no sound.

## 2. Which of our callbacks can do that (from source), and what each leaves

The callbacks on the path (MS Learn: AllocateRtPackets is called before PrepareHardware; the stream sits in Pause
after creation and allocation):

| Candidate | Where | Leaves | Fits EXP2739? |
|---|---|---|---|
| **A. AllocateRtPackets refuses PacketCount = 1** | `circuit.c AaEvtAllocateRtPackets`: `if (PacketCount != AA_RT_PACKETS (2) ...) return STATUS_INVALID_PARAMETER`, before any model event | CREATE +1, ALLOC 0, FREE 0, CLEANUP +1 | **yes** |
| B. AllocateRtPackets refuses the size | same line: `AaRtPacketValid` (multiple of 8-byte frame and of 4, <= 256 KiB slot) | same as A | only for a size that is not a multiple of 8 bytes or above 256 KiB: unlikely for a 10 ms period (3840 / 3528 bytes) |
| C. AcxRtStreamCreate fails | `circuit.c AaEvtCreateStream` undo path: CREATE accepted, then `AA_ME_CLEANUP` on failure | CREATE +1, CLEANUP +1 | yes; no reason found in source (callbacks and attributes as the sample) |
| D. Model refuses ALLOC | `AA_ME_ALLOC` refusal returns STATUS_DEVICE_BUSY, and the glue then submits FREE | **FREE +1** | **no** (FREE 0) |
| E. PK_ALLOC action fails (memory, DART) | ALLOC accepted, PK_ALLOC fails | **ALLOC +1** | **no** (ALLOC 0) |
| F. Prepare / Run fail | PREPARE/RUN counted | PREPARE/RUN > 0 | **no** |
| G. GetHwLatency / GetCurrentPacket / GetPresentationPosition / SetRenderPacket fail | all four return STATUS_SUCCESS unconditionally | - | no |
| H. Data-format list / pin / jack unusable | the engine would not create a stream at all on an unusable endpoint; it created 55 | - | no |

**Strongest candidate, A (HYP; the receipts cannot separate A from C):**
- the MS Learn page for EVT_ACX_STREAM_ALLOCATE_RTPACKETS says PacketCount "Valid values are 1 or 2. Event-driven
  streams will use two packets while timer-driven streams will use one packet";
- the ACX streaming page: "The Timer Driven streaming mode is supported and is indicated by using a PacketCount
  value of 1";
- the AudioCodec sample only checks `PacketCount > MAX_PACKET_COUNT`; it accepts 1;
- ours accepts only 2. That is assumption **W1, never executed before EXP2739 and contradicted by the documentation**
  (ASSUMPTIONS.md updated).
The INF sets `PKEY_AudioEndpoint_Supports_EventDriven_Mode = 1`, but no page states that this makes ACX/the engine
pass 2. 55 retries with no ALLOC fit an engine that asks for one packet each time and is refused each time.

**Defect fix for the next package (proposal):** accept PacketCount = 1. One page-aligned buffer (DART-page rounded,
offset 0, as the docs require for a single packet), mapped into the render IOVA slot; ADMAC still runs a cyclic
ring of two descriptors over the two halves of that buffer (so the hardware side stays ping-pong); position and
`GetCurrentPacket` count bytes of the one ACX packet. This changes the model's packet bookkeeping (one ACX packet,
two DMA halves) and needs its own host tests (model + RT position math) before any build.

## 3. Receipts the next package adds (to tell A-H apart on the first run)

Per direction, under the service Parameters key (like AddStep) and written even on failure:
- **StreamSteps**: count + last NTSTATUS for each callback *entry*, refusals included: CreateStream (with the
  AcxRtStreamCreate status separately), AllocateRtPackets (**PacketCount, PacketSize**, status), FreeRtPackets,
  PrepareHardware, Run, Pause, ReleaseHardware, Cleanup, GetHwLatency;
- **Format** at CreateStream: rate, channels, container bits, valid bits, SubFormat (PCM/float) from the ACXDATAFORMAT;
- **HwStart steps**: MCA TX arm, ADMAC start, MCA TX run, mixer ramp - each status; ADMAC channel status/ctl word
  after start; completed-packet count and ADMAC error count at Pause; TX SERDES status word at Run and at Pause;
- **Codec output path at Run (after the ramp, read only)**: PWR_CTL1, HP_CTL, MIXER_CHA/CHB_VOL, ASP_CLK_CFG,
  ASP_FRM_CFG, the ASP RX enable / channel registers, the PLL/clock status registers used by the playback plans;
- **Jack**: TSRS_PLUG_STATUS raw at every state change (with the new state and the interrupt time), the last raw
  value read, and a counter of reads that decoded as "transition".

## 4. The unplug (H1: no return to 0x8 seen)

What must happen (source): the jack poll timer (500 ms, `headphone.c AaJackPollTimer`, running from D0Entry while
`Model.res && Model.hw_ok`) reads TSRS_PLUG_STATUS. `Cs42l83JackDecode` gives 3 = plugged, 0 = unplugged (TS_PLUG
0x04 and TS_UNPLUG 0x08 both clear), and 1 or 2 = transition, which keeps the last stable state. On a change to
unplugged: JackInserted FALSE, HeadsetMic FALSE, HSBIAS off plan, then `AcxJackChangeStateNotification` for both
jacks. The endpoints then report 0x8 through the presence callbacks.

Plausible misses:
- (a) the plug stayed in (operator question pending);
- (b) the status stayed in a **transition** code (one of the two bits set) after a headset unplug with HSBIAS on.
  Our decode then keeps "plugged" forever. This is possible if the unplug debounce or the tip-sense configuration
  after headset detection leaves one bit set. It is not visible in the present receipts: the jack receipt above
  closes this;
- (c) a failing I2C read: JackUpdateLocked returns "no change" on a read error. The 0.1.12.5 trace keeps only the
  first 12 transfers (all at start), so poll errors are not recorded. Add an error counter.
There is no interrupt path (codec IRQ 183 is not used). Polling cannot miss a 15 s unplug unless (b) or (c) holds.

**Update 2026-11-18 (architect):** asked whether he unplugged at 18:00:15, Pavel answered "вынимал вроде" (probably,
not certain). So (a) is unlikely and **a missed unplug is the working assumption** (likely, unproven): the endpoints
stayed 0x1 at T1+17 s, T1+20 s and 18:02:41. That leaves (b) a status stuck in a transition code after a headset
unplug with HSBIAS on, or (c) failing poll reads. Both are invisible in 0.1.12.5 and both are closed by the jack
receipts of section 3 (raw status at every change, last raw value, transition-read count, poll I2C error count).
**Next sheet:** the unplug is its own timed operator step (exact clock time, one-minute notice), with bench reads at
T+2 s, T+5 s and T+10 s of the endpoint states and of the jack receipts (last raw TSRS_PLUG_STATUS, transition count,
poll error count), before any tone step.

## 5. Unattended stream test without a plug: forced jack state

Yes. A diagnostic switch `ForceJackPlugged` (INF `HKR,,ForceJackPlugged,0x00010001,0`, written 0 at every install;
read at PrepareHardware):
- when 1, the Headphones presence callback reports connected (the mic jack stays unplugged and no headset detection
  runs), so "Headphones" becomes ACTIVE and default without anyone at the machine;
- the bench sets it in the device key, restarts the device, runs `audio_tone.ps1`, and reads the receipts of
  section 3: CREATE..RUN, packets, format, IRQ v963 rate, MCA/ADMAC/codec state. Then it clears the switch and
  removes the package;
- **safety**: the output goes to an empty 3.5 mm jack (inaudible); the hearing ceiling and the ramp are unchanged;
  the speakers stay held by SDZ and are never configured. Windows sounds may also play into the empty jack: harmless;
- it does not test plug detection or the listening level; those stay for the attended run.
With this, the next attended run is a listening check only: the stream start, DMA and IRQ rate are proven unattended
first. The switch must never be set in the attended run (real plug detection).
