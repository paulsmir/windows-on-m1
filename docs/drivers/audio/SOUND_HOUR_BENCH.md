# Sound hour, bench part: what is missing and how to get there (offline, 2026-12-25; nothing here has run)

Pavel's own sheet is `SOUND_HOUR_PAVEL.md`. All images start from the Mac over USB. **Nothing in this file writes to the
boot partition**; making sound permanent needs Pavel's own yes.

## 1. Headphones: what worked, why it is gone, the shortest way back

**It worked with these three parts together** (Pavel's ear in EXP2743, EXP2748 and EXP2754; automatic checks in EXP2757 and
EXP2760; again beside the speaker build in EXP2780):

| Part | November | Today's standing set |
|---|---|---|
| m1n1 | audio platform built in: 3ed910f0, then c21d8254 | 750619fa: **built without it** |
| Mu | MUAUD004 d9be25cb, with the device APPL0006 | 170a91b4: **no APPL0006 in the tables** |
| Driver | 0.1.12.7, then 0.1.12.10, accepted: 0.1.12.12 | last record (EXP2804, 2026-11-20): 0.1.12.15 in the store, device absent. **Today's state is unknown** |

**It is not a driver defect.** The audio images were only ever started for audio experiments and never became the standing
pair. Every later standing pair was built from sources without the audio switches. Without APPL0006 Windows has no device
to show, whatever driver is installed.

**Shortest way back, for good:**

1. One silent boot of the ready pair a41c5572 + 9f3c60ca (section 4). It is today's standing source plus the audio parts.
2. Pavel's 5-minute check.
3. The same pair passes the usual test for a standing set together with the graphics driver.
4. **Pavel's yes**, then the pair and driver 0.1.12.12 replace the standing ones. Before that, the guard of section 6.

Who does what now: steps 1 and 3 need the architect's order, steps 2 and 4 need Pavel. Nothing is left to build for
steps 1 to 3. The guard of section 6 is built as its own image, MUAUDHP003 (not booted yet).

## 2. Artifacts

`X` = `/Volumes/pwdev/public_windows/.local/experiments`, `A` =
`/Volumes/pwdev/public_windows/.claude/worktrees/driver-audio-63dee2/.local` (the audio worktree, not the main checkout).

| Use | Part | File | SHA-256 |
|---|---|---|---|
| Headset | m1n1 | `X/m1n1-audio-hp-c8caa0c4/artifact/m1n1-5b221e88-l1prod-audio.macho` | a41c5572451b7d3885b07cc774b059bf7572e09cf6b87d436046614cf0e2a64c |
| Headset | Mu MUAUDHP002 | `X/MUCOMBO001/artifact/J313_EFI-muaudhp002.fd` | 9f3c60cacdc1c8d3d8526f69526d20a13aa9d98c3e2ff6b85ccbe42ce8dfdd78 |
| Headset | driver 0.1.12.12 | `A/handoff/night-20261117/drv-audio-pkg-a5bcd24f` | sys 524bcb3cc055f10f78c4e5bafe6ce237ae6f0fed55d03231377349f359a215ba |
| Headset, for good | Mu MUAUDHP003 = MUAUDHP002 + power guard (section 6) | `X/MUCOMBO001/artifact/J313_EFI-muaudhp003.fd` | c863f78fa0fce5ef4fc3bf6a4c9220d030f80d892f4b55410413c5047beeb988 |
| Later | Mu MUCOMBO001 (audio + Wi-Fi address) | `X/MUCOMBO001/artifact/J313_EFI-mucombo001.fd` | 82947f8205e6ce7f5e461acd542c9b58aff96d34323b1ea74063c627d5f8597b |
| Speakers, silent first | m1n1 guard level (cannot release the amplifiers) | `X/m1n1-audio-guard-c8caa0c4/artifact/m1n1-4e261f5a-guard-amp.macho` | b016a77ae8436d1e5ab64508484303c016892aa6a23f7acf4528e5b96ad70d2f |
| Speakers | m1n1 release level | `X/m1n1-audio-guard-c8caa0c4/artifact/m1n1-4e261f5a-release-amp.macho` | 86cda77560ebac7d8ca86479f9b1ed2a1ba11558514ab14c5d23fefad77ce654 |
| Speakers | Mu MUAUDSPK002 | `X/MUCOMBO001/artifact/J313_EFI-muaudspk002.fd` | 2f460aae0592b4f0f6c1ace12798c642c72c0c70f2e7bd68dc4ba068678c9ec1 |
| Speakers, line 3 (silent) | driver **0.1.12.22**, limit -95.5 dB | `A/experiments/AUDIO-SPK-0.1.12.22` | sys 8ddb79496552fec0469f6707a8227d3ed5149a972a3d046bf4a03862131d709a |
| Speakers, with Pavel; **only when the architect opens S-LADDER** | driver **0.1.12.26**, limit -30 dB, same source plus the latched-fault fix and the volume compare | `A/experiments/AUDIO-SPK-0.1.12.26` | sys 234fa36406b1c7fe8fe9307b825caedf17d456237064cab9c1d9b84f8b239f91 |
| Speakers, 0.1.12.22 | decoder | `d0-receipt-decode.ps1` in its folder | c880fb91c7d1573a5fe93669f94df684d48ea3b762ecb5f9a4b042368c428d11 |
| Speakers, 0.1.12.26 | decoder | `d0-receipt-decode.ps1` in its folder | 042b34c5302acfcbd1a2a1041bea076b1639ff98660ea3bb101792babd692650 |

- **Not these:** 876f8529 and 90d06dc0, the first speaker pair, lack the amplifier bus (EXP3301). Run
  `tools/audio_m1n1_preflight.py` on every m1n1 image here before its boot.
- **Client:** headset boots use the standing proxyclient. Speaker boots use `X/m1n1-integration/sdz-chain/b3/pc` with
  `WOM1_APGPIO_FILTER=1`: compared today, it is the standing client plus only the lines of the pin filter.
- **Mu source:** mu branch `audio/combined-standing`, local, no pin changed. One flag each, all off by default:
  `J313_AUDIO_ACPI`, `J313_AUDIO_SPEAKER_ACPI`, `J313_WIFI_MAC_ACPI`, `J313_AGX_DISPLAY_INSTANCES`. With all flags off
  the branch builds the standing image 170a91b4 bit for bit.
- **Which Mu first:** MUAUDHP002, because it changes one thing. MUCOMBO001 comes after the Wi-Fi line has its driver for
  the address and after MUAUDHP002 has passed.
- **Display pages stay off** in every image here. If they are ever switched on, the order is graphics driver, then Mu,
  then m1n1: 3113 and 3119 refuse an unknown memory range.

## 3. Order of installation

Graphics driver stays as it stands (3119). STANDING.json lists it as valid on the standing pair only, so a bench gate that
reads that list needs the audio pair added for these boots; the graphics code in both images is the standing one. Audio needs **the Mu and m1n1 images together**, then the audio driver.

| Mu | m1n1 | Allowed |
|---|---|---|
| audio (9f3c60ca, 82947f82) | a41c5572 | yes |
| standing 170a91b4 | a41c5572 | yes: Windows sees no audio device |
| audio | **750619fa or any image without the audio platform** | **never** (section 6) |

## 4. Before Pavel comes (silent, about an hour, needs the architect's order)

- **A. On the standing guest, before the reboot.** Read `pnputil /enum-drivers` and list every `appleaudio.inf`. Remove all
  of them (`pnputil /delete-driver <oemNN.inf> /uninstall /force`) and the absent device
  (`pnputil /remove-device "ACPI\APPL0006\0"`).
  Why: otherwise Windows starts an old package by itself in the first boot, and 0.1.12.15 is a speaker build that also
  outranks 0.1.12.12.
- **B. Boot MUAUDHP002 + a41c5572, no audio driver.** Pass: contract PASS, maps 61/61 and routes **15/15**; the line
  `HV: audio platform ... failed_mask=0x0`; graphics, Wi-Fi and SSD as standing; APPL0006 present without a driver.
- **C. Install 0.1.12.12 by hash.** Pass: AddStep 301, D0Step 499, both status 0; "Headphones" and "Headset Microphone"
  exist and read unplugged (0x8).
- **D. Silent stream check, jack empty:** `ForceJackPlugged` = 1, restart the device, R1 steps 1 to 4 and 8 of
  `BEFORE_TEXTS.md`. Pass: ADMAC errors 0, 37.5 completions per second, wasapi-glitch v3 pass. Read `maxIsrToDpcUs` first:
  deep idle and the performance-state code are new against November (497 us then). Afterwards `ForceJackPlugged` = 0 and
  restart the device.
- **E. Speakers:** section 5.2, all three lines before Pavel comes.

If B, C or D fails, Pavel does not need to come.

## 5. Speakers

### 5.1 Where it stands

| Part | State | Evidence |
|---|---|---|
| Clocks, link, slots, DMA | work; every register holds the planned value; Linux differs in two fields of TDM_CFG2 that do not change the decoded value | EXP2772, EXP2774, EXP2780 |
| Amplifiers: power, start, volume, gain | work on both; no fault flag | EXP2768, EXP2770, EXP2774 |
| Volume limit | held at the amplifier | EXP2770: 0x3c read back on both |
| **Clean sound** | **failed.** The 1 kHz tone at -30 dB was harsh, "like a bare wire". Cause open | EXP2770 |
| Measuring the amplifier's own output | capture works, never used on a visible signal | EXP2780 |
| Protection by temperature model | written, tested on the host, **never run** | 0.1.12.21, 7b136e086 |
| Mute from below Windows, November line | passed the silent chain up to the release image | EXP2758 to EXP2768 |
| Mute from below Windows on today's m1n1 with deep idle | written, **never run** | 4e261f5a |
| Pause and resume, headphones after speakers, sense mapping, sound with a live model, loss of the measurement | never run | S-FS steps 6 and 7, S2, S3, S4 |
| Louder than -30 dB, sound correction, use without a person | not allowed, not built | - |

Excluded as cause of the harsh tone: sample format, gaps in the data, clock rate, slot and polarity registers. Still possible:
the amplifier reads the words wrongly, its output stage, or a correct tone that sounds harsh on small speakers without
correction. The next step separates the first from the other two, without a sound.

### 5.2 Silent, without Pavel (each line needs the architect's order)

| # | Boot | What | Pass | Time |
|---|---|---|---|---|
| 1 | m1n1 b016a77a + MUAUDSPK002, no speaker driver | mute guard with deep idle; this image **cannot** switch the amplifiers on | `SPEAKER_GUARD_DEEP_IDLE.md` section 6, checkpoint 1; budget as in November (64/15), another number is a stop | 25 min |
| 2 | m1n1 86cda775 + MUAUDSPK002, driver 0.1.12.15 (`A/handoff/night-20261117/drv-audio-pkg-8d360d0a`) | amplifiers on, volume at the floor, no data | S1/B3 of `SPEAKER_SHEETS.md`. **Not** checkpoints 2 and 3: this package cannot trigger them (corrected 2026-12-25) | 25 min |
| 3 | the same boot, driver **0.1.12.22 (stage silent)** | **S-SILENT:** do the amplifiers read the right words? | sheet S-SILENT: WORDS CORRECT on both sides | 15 min |
| 4 | the same boot, driver **0.1.12.24 (test package)** | checkpoints 2 and 3: automatic mute without the driver, clock loss | sheet S-GTEST; needs the independent review and the architect's order | 10 min |

- **Order in one boot: 0.1.12.15, 0.1.12.22, 0.1.12.24** (versions only go up; a lower one needs delete-driver first). Between them:
  `SpeakerProtection` = 0 and a device restart, one-shot values absent, pin low, new baseline of the guard counters, old receipts
  saved. Old receipts stay in the registry: accept only lines marked CURRENT; read B3 before the swap (0.1.12.15 has no mark).
- Line 3 plays a tone at -95.5 dB. The volume limit is compiled in, so it stays there even with Windows at 100 %. In November
  Pavel heard nothing at -68 dB.
- It is still a powered amplifier with nobody in the room. **Pavel has allowed this -95.5 dB test** (2026-12-25, passed on by the
  architect). Louder steps only with Pavel at the machine.
- If line 3 says WORD ERROR, the cause is found. The fix gets a new package and the same silent test before anybody listens.

### 5.3 With Pavel

**Use the page S-LADDER in `SPEAKER_SHEETS.md` (2026-12-25): steps, stop values, who mutes. It replaces the table below
where they differ (step 5 is music 10 s and step 6 music 20 s, left and right alone is dropped).**

**0.1.12.23 and 0.1.12.25 are withdrawn (2026-12-25).** The replacement is reviewed; S-LADDER is still closed (gate 1).
Driver **0.1.12.26 (stage S)**: the source of 0.1.12.22 with the -30 dB limit, the latched-fault fix and the volume compare. Sheet S-SENSE v2 for the first three steps.

| Pavel's step | Decoder | Go on only if |
|---|---|---|
| 1, lowest step | `AA_SENSE_STEP=1a` | PASS |
| 2, -60 dB | `1a1` | "not distorted" |
| 3, -40 dB | `1b`, `AA_SENSE_LEVEL_DB=-40` | CLEAN, level within 3 dB, shadow model without a fault |
| 4, -30 dB, 5 s | `1b`, `AA_SENSE_LEVEL_DB=-30` | CLEAN, no fault flag, **and** Pavel accepts |
| 5, music at -30 dB, 1 min | receipts only | no fault, no revoke |
| 6, left, right | receipts only | - |

How to read step 4, together with the phone recording:

| Measured at the amplifier | Pavel hears | Conclusion |
|---|---|---|
| clean | harsh | the amplifier is right. Speaker, enclosure or missing correction. Next: correction filters as in Asahi, no driver bug |
| clean | even | November's tone was a matter of level or of that boot. Next: S2 to S4 |
| distorted | harsh | the amplifier's output stage at this level. Next: its limiter and supply registers |
| distorted | even | the measurement is wrong. Stop and check the sense scale |

## 6. Crash risk at first start: result of the review

Read: driver, device, circuit, headphone, admac, dart, hw_exec, i2c and the INF. **No certain defect found, no code
changed.** For the pair above:

- Register ranges must match the machine table exactly, or the device fails to start with an error code.
- First start touches only I2C3 and the codec. Audio clocks, DMA and the DART are touched only when a program plays.
- Streams start only after the interrupts are connected. Registry writes happen at PASSIVE_LEVEL only.
- DMA memory is taken from the RAM range 0x818000000 to 0xa00000000 and never from the low-memory alias. Both agree with
  the memory profile in the log of EXP3281.

**One real risk is a wrong pair**, audio Mu on an m1n1 without the audio platform. The live power read of EXP2691 at the proxy
shows I2C3 and the ADMAC on, but MCA0 and MCA2 **off** (0x200). So the driver may start, and the first sound would then
touch a block without power: SError, bugcheck, and again after every reboot. Whether the codec answers in that state, and
so whether it gets that far, was never measured.

- **For the hour:** the table in section 3, checked by hash before each launch. On trouble change the Mu first, or both.
- **Before audio becomes standing:** use MUAUDHP003 instead of MUAUDHP002. Same source, one more flag
  (`J313_AUDIO_STA_GUARD`): the firmware table reads the power words of I2C3, ADMAC, MCA0 and MCA2 (0x23b700208, 0x23b700230,
  0x23b7002b8, 0x23b7002c8) and hides the device (`_STA` = 0) unless all four are on, not disabled and out of reset.
  File `X/MUCOMBO001/artifact/J313_EFI-muaudhp003.fd`, sha256 c863f78fa0fce5ef4fc3bf6a4c9220d030f80d892f4b55410413c5047beeb988.
  - **Checked offline:** only `_STA` of the device differs from MUAUDHP002; the method gives the right answer for 14 sets of
    register values, among them the live values of EXP2691 and an all-ones read.
  - **Not checked:** Windows has never run this method. Reading a power word of the same register page from ACPI did work
    (keyboard light, EXP2432).
  - **Two silent boots prove it,** after MUAUDHP002 has passed: with a41c5572 APPL0006 must be present; with the standing
    750619fa it must be **absent** and everything else unchanged. No audio driver is needed for either.
  - **Limit:** it only proves power. It does not check the speaker guard page, so it is not a guard for the speaker images.

## 7. When something fails

| Seen | Meaning | Do |
|---|---|---|
| `failed_mask` not 0, or budget different | m1n1 did not finish the audio setup | stop, boot the standing pair |
| APPL0006 missing | wrong Mu image; with MUAUDHP003 also: m1n1 did not power the audio blocks | check both hashes and `failed_mask` |
| Code 10, D0Step 410 to 412 | codec does not answer on I2C | decoder, no retry, remove the package |
| Code 10, D0Step 413 | an unexpected codec identity | the same |
| Code 31, AddStep below 301 | a Windows audio object was refused | the same; AddStep names it |
| Device OK, no endpoint | old interface keys | remove package and device, install again once |
| Endpoint active with an empty jack | `ForceJackPlugged` still 1, or tip sense inverted | set 0; if it stays active, remove the package |
| ADMAC errors, `DART`, `SError`, `IRQ STORM`, `IRQ PACED` | DMA or interrupt fault | stop playback, disable the device, standing pair |
| Hang or bugcheck | unknown | collect the log and dump, boot the standing pair |

**Way back, always the same:** `pnputil /disable-device "ACPI\APPL0006\0"`, delete the package with
`/uninstall /force`, ordered restart, boot 750619fa + 170a91b4. If Windows is not reachable, boot that pair directly: without
APPL0006 the audio driver does not load.
