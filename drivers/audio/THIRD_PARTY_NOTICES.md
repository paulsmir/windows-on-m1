# AppleAudio: third-party material

## Speaker protection parameters for J313 (MacBook Air M1)

**What is used:** numeric parameter values only. No code, text or file layout was copied.

| | |
|---|---|
| Project | speakersafetyd, Asahi Linux, https://github.com/AsahiLinux/speakersafetyd |
| Commit | a87e6da5627150edd3ac45c622739c5998ebc3a1 (the `main` archive's pax comment; Cargo version 3.0.0) |
| File | `conf/apple/j313.conf`, SHA-256 d406bafc24c42179980db2ea6cb39d8d31aa1c503363a48e8412cc27adf3c890 |
| Archive | fetched 2026-11-12T13:02:57Z, SHA-256 b32c37707e273ecc163557dc34b88de1dc6c41ac5e578ce747282bf6b4f2b787 (local reference copy, not in this repository) |
| Licence | the file carries `SPDX-License-Identifier: GPL-2.0-only`, `Copyright The Asahi Linux Contributors` |
| Permission | the project owner granted the use of these parameters on 2026-11-17 (decision D7) |

**Values taken from that file:**
- per speaker: thermal resistances (coil, magnet), time constants (coil, magnet), temperature limit
  and headroom, nominal impedance, I/V sense scales, sense channel indices;
- global: ambient temperature, hysteresis, window, amplifier gain.

**Where they live:** `config/j313-audio.json` (`speakers.protection`). The generator copies them into
`drivers/audio/common/src/apple_audio_machines.generated.c`, whose comment repeats this
attribution.

**What was not taken:** the thermal model and the fail-safe rules are re-implemented in integer
arithmetic from the published description (`docs/drivers/audio/DESIGN.md` section 4). No
speakersafetyd source code was copied. The float oracle in `tests/test_apple_audio_core.py` is
written from that design document.

## Behavioural references (no material copied)

Asahi Linux kernel sources were read to learn hardware behaviour: the Apple MCA, ADMAC, NCO and DART
drivers, macaudio, and the cs42l42, tas2770 and Apple GPIO pinctrl drivers. The m1n1 sources were
read the same way. Facts taken this way (register meanings, slot assignment, sequencing) are cited
where they are used (`DESIGN.md` section 2). The speaker playback TDM slots (left 0, right 1) follow
macaudio's slot assignment. The sense slots follow the Asahi J313 device tree.
