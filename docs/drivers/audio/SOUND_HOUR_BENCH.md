# Sound hour, bench part: what is missing and how to get there (offline, 2026-12-25; nothing here has run)

Pavel's own sheet is `SOUND_HOUR_PAVEL.md`. All images start from the Mac over USB. **Nothing in this file writes to the
boot partition**; making sound permanent needs Pavel's own yes.

## 1. Why Windows shows no audio device, and who does what

The standing pair (m1n1 750619fa, Mu 170a91b4) contains no audio: the firmware tables have no device APPL0006, and m1n1
does not power the audio blocks, set the clock muxes or route the two interrupts. The headset does not matter for this.

| # | Missing | State | Who |
|---|---|---|---|
| 1 | m1n1 with the audio platform | **ready:** a41c5572 (section 2) | audio line, done |
| 2 | Mu with APPL0006 | **ready:** MUAUDHP002, 9f3c60ca | audio line, done |
| 3 | Audio package on the guest | last record (EXP2804, 2026-11-20): 0.1.12.15 bound, device absent, older packages 0.1.12.10 to 0.1.12.12 still in the store. **Today's state is unknown** | bench: read, then clean (step A) |
| 4 | Boot order to run this pair | not given | architect |
| 5 | Silent check of the pair, nobody listening | not run on the standing m1n1 line | bench |
| 6 | Pavel with the 4-pole headset | - | Pavel |
| 7 | Speakers: silent safety boots of the new guard image | not run | bench, architect's order for each |

The 0.1.12.12 driver needs no change and no build. The power domains need nothing from Windows: m1n1 turns them on.

## 2. Artifacts

`X` = `/Volumes/pwdev/public_windows/.local/experiments`, `A` =
`/Volumes/pwdev/public_windows/.claude/worktrees/driver-audio-63dee2/.local` (the audio worktree, not the main checkout).

| Use | Part | File | SHA-256 |
|---|---|---|---|
| Headset | m1n1 | `X/m1n1-audio-hp-c8caa0c4/artifact/m1n1-5b221e88-l1prod-audio.macho` | a41c5572451b7d3885b07cc774b059bf7572e09cf6b87d436046614cf0e2a64c |
| Headset | Mu MUAUDHP002 | `X/MUCOMBO001/artifact/J313_EFI-muaudhp002.fd` | 9f3c60cacdc1c8d3d8526f69526d20a13aa9d98c3e2ff6b85ccbe42ce8dfdd78 |
| Headset | driver 0.1.12.12 | `A/handoff/night-20261117/drv-audio-pkg-a5bcd24f` | sys 524bcb3cc055f10f78c4e5bafe6ce237ae6f0fed55d03231377349f359a215ba |
| Later | Mu MUCOMBO001 (audio + Wi-Fi address) | `X/MUCOMBO001/artifact/J313_EFI-mucombo001.fd` | 82947f8205e6ce7f5e461acd542c9b58aff96d34323b1ea74063c627d5f8597b |
| Speakers, silent first | m1n1 guard level (cannot release the amplifiers) | `X/m1n1-audio-guard-c8caa0c4/artifact/m1n1-4e261f5a-guard.macho` | 876f85290123c32936404876c8cbbc26839c74fb24cac88f3b74bcfb426888b6 |
| Speakers | m1n1 release level | `X/m1n1-audio-guard-c8caa0c4/artifact/m1n1-4e261f5a-release.macho` | 90d06dc0548815cc8df5f064d0915115a8bfdd1ae06d343ac9a88255d2b20ce4 |
| Speakers | Mu MUAUDSPK002 | `X/MUCOMBO001/artifact/J313_EFI-muaudspk002.fd` | 2f460aae0592b4f0f6c1ace12798c642c72c0c70f2e7bd68dc4ba068678c9ec1 |
| Speakers | driver 0.1.12.21 | `A/experiments/AUDIO-SHADOW-0.1.12.21` | sys 80b805ed3d0851284c85ea0cdd786a6985495dbb1db802c851068a73ce92bf94 |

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
- **E. Only when the speakers shall follow:** section 5.

If B, C or D fails, Pavel does not need to come.

## 5. Speakers: what must pass first

The November speaker pair (4acb7e00 + f839992a) is **not** proposed: it predates the current graphics broker, and 3119 is
validated on 750619fa + 170a91b4 only. The replacement is the same guard on the standing m1n1. It passed host tests only.
Each line needs its own order. No line makes a sound.

1. Guard level 876f8529 + MUAUDSPK002: `SPEAKER_GUARD_DEEP_IDLE.md` section 6, checkpoint 1. This image cannot release the
   amplifiers. Expected budget as in November (64/15); a different number is a stop.
2. Release level 90d06dc0 + MUAUDSPK002: S1/B3 of `SPEAKER_SHEETS.md` with 0.1.12.15 (`A/handoff/night-20261117/drv-audio-pkg-8d360d0a`),
   then checkpoints 2 and 3. The volume stays at the floor.
3. Package 0.1.12.21, step 1a (lowest volume step, register check): needed before any audible run.

Lines 1 and 2 are two boots with 20 minutes of measurement in the first. If they have not passed before Pavel sits down,
**the hour is headset only**.

With Pavel: sheet S-SENSE v2 of `SPEAKER_SHEETS.md`: 1a again, then -60 dB, then -40 dB at most. The driver's compiled
ceiling is -30 dB and the sitting stays below it. In November the speaker tone was harsh (EXP2770) and the cause is open:
the -60 dB step decides, and more than 30 % distortion there ends the speaker part.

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
- **Before audio becomes standing:** let the firmware table hide the device (`_STA` = 0) unless the power registers of MCA0,
  ADMAC and I2C3 read active. The addresses are known from the live read (0x23b7002b8, 0x23b700230, 0x23b700208). Not done
  now: it would change the table bytes proven in EXP2743 to EXP2754.

## 7. When something fails

| Seen | Meaning | Do |
|---|---|---|
| `failed_mask` not 0, or budget different | m1n1 did not finish the audio setup | stop, boot the standing pair |
| APPL0006 missing | wrong Mu image | check the hash |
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
