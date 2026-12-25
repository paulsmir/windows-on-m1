# AUDIO-HP: headphones on today's standing images (prepared offline 2026-12-24, not run)

Clean sound through the headphone jack was heard on this machine on 2026-11-18 (EXP2743 tone, EXP2748 music without stutter,
EXP2754 on the current launch contract). The standing images of 2026-12-24 (m1n1 750619fa, Mu 170a91b4) leave it out: the
m1n1 audio flags are off and the DSDT has no APPL0006 device. This sheet brings it back; nothing in the driver changes.
The hour with Pavel, with the missing pieces and the way back: `SOUND_HOUR_BENCH.md` and `SOUND_HOUR_PAVEL.md` (2026-12-25).

## Artifacts

| Part | What | State |
|---|---|---|
| m1n1 | `.local/experiments/m1n1-audio-hp-c8caa0c4/artifact/m1n1-5b221e88-l1prod-audio.macho`, sha256 a41c5572451b7d3885b07cc774b059bf7572e09cf6b87d436046614cf0e2a64c. Source 5b221e88 = standing c8caa0c4 + the three audio commits up to c7d01adf (clean merge); standing flags + APPLE_AUDIO_SDZ_GUARD=1 APPLE_AUDIO_PLATFORM=1. The same source with the standing flags rebuilds 750619fa bit for bit | built, host tests pass |
| Mu | MUAUDHP002, `.local/experiments/MUCOMBO001/artifact/J313_EFI-muaudhp002.fd`, sha256 9f3c60cacdc1c8d3d8526f69526d20a13aa9d98c3e2ff6b85ccbe42ce8dfdd78 (mu branch audio/combined-standing, flag J313_AUDIO_ACPI). Standing Mu + device AUDI; the same source with the flag off rebuilds 170a91b4 bit for bit. The DSDT equals the proof table, whose device bytes are those of EXP2743-EXP2754. Replaces the recipe MUAUDHP001 | built 2026-12-25, not run |
| Driver | AppleAudio 0.1.12.12, sys 524bcb3cc055f10f..., `.claude/worktrees/driver-audio-63dee2/.local/handoff/night-20261117/drv-audio-pkg-a5bcd24f` (accepted, EXP2757/EXP2760). Default build: no speaker code | exists |

The speaker amplifiers are held in hardware shutdown by this m1n1 image; it has no code that can release them.

## Steps

1. Before the reboot remove every AppleAudio package and the absent APPL0006 device from the guest (0.1.12.15 was still bound
   on 2026-11-20 and would start by itself). Boot the pair with the standing GPU and Wi-Fi packages, no audio driver. Expected: contract PASS with maps 61/61 and
   routes 15/15 (standing: 61/13), line `HV: audio platform ... failed_mask=0x0`, GPU, Wi-Fi and SSD as standing.
2. Install 0.1.12.12 by hash. Expected: device OK, endpoints Headphones and Microphone, ADDSTEP 301, status 0.
3. Silent, unattended, `ForceJackPlugged` = 1: R1 steps 1-4 and 8 (BEFORE_TEXTS.md). Expected: ADMAC errors 0, 37.5
   completions per second, wasapi-glitch v3 pass. New against November: deep idle and the performance-state code are on, so
   read `maxIsrToDpcUs` (November: 497 us) and the glitch tool's late events first.
4. One GravityMark FULL with the driver installed and idle against the last standing FULL: no difference beyond run noise.
5. With Pavel, headset in the jack: music from a browser 10 minutes at a normal level, unplug and plug once, then a
   30 second voice recording judged by Pavel (November: the microphone reacted, peak -41 dBFS, level not judged).

**Stop:** contract or budget failure, `failed_mask` not 0, IRQ STORM / PACED, bugcheck, ADMAC errors, GPU or SSD different from
standing. **Recovery:** disable APPL0006, delete the package with /uninstall, boot the standing pair.
**After a pass:** the pair can become the standing pair; sound through headphones is then always there.
