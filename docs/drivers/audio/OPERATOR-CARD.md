# Audio — operator card for the first sound tests (2026-11-17 evening)

For Pavel at the machine. The bench runs every command and tells you when each step starts. This card
covers only what you do with your hands, what you should see or hear, how long it takes, and when to
stop. Run sheets with the exact expectations: `BEFORE_TEXTS.md`. Speakers are not part of tonight: they
are held off below Windows and the driver has no speaker code.

**Bring:** plain wired headphones with a 3.5 mm plug and no microphone (3 contacts on the plug). For
the optional M steps, also a wired headset with a microphone (4 contacts, e.g. phone earbuds with a
mic). If you have only a headset, tell the bench before H1: H1's expected result changes.

## Hearing rule (from H1 on, every step)

1. **The headphones are never on your ears unless the bench has just announced a tone.** Windows can
   play its own sounds through them at any moment, and those can be up to about 20 dB louder than the
   test tone. Between steps, let them lie on the desk.
2. Before every tone: the bench sets the Windows volume to 50 %. You can check it on the speaker
   icon in the taskbar.
3. For the first second of every tone, hold the headphones a few cm away from your ears. Bring them
   closer only if the tone is quiet and clean.
4. **Abort:** if a sound is loud, harsh, distorted or does not stop, pull the plug out of the jack.
   That is the fastest safe action. Then tell the bench.
5. **Any sound from the built-in speakers is an abort at every step.** Tell the bench at once: the
   speaker hold has failed.

## Steps

| # | Step | What you do | What you should see or hear | Time | Abort / tell the bench |
|---|---|---|---|---|---|
| 1 | A0 (read-only check) | nothing | nothing (the machine waits for the bench) | ~1 min | — |
| 2 | A1 (new m1n1, audio blocks powered) | stay near the machine; touch nothing | a normal boot to the Windows desktop | ~5 min (normal bench boot) | a hang: see "If the machine hangs in A1" below |
| 3 | H0 (firmware with the audio device) | nothing | a normal boot to the desktop | ~5 min | the bench judges this one |
| 4 | H1 (driver installed, no sound) | when asked: put the headphone plug into the jack, wait ~10 s, then pull it out. Headphones stay on the desk | no sound expected. A faint click when you plug in is possible and is not a failure | ~2 min | a sound from the speakers; any sound that continues |
| 5 | H2 (first sound) | plug in before the run, headphones on the desk. When the bench says "tone": hold them a few cm off your ears for the first second, then listen | a steady, moderate beep (1 kHz) for 10 s. Report three things: heard yes/no, level moderate yes/no, click at start or stop yes/no | ~1 min | loud or harsh: pull the plug. Speakers: abort |
| 6 | H3 (sleep and wake), if time | after the bench puts the machine to sleep, wait ~60 s, then press one key to wake it. Then repeat H2 exactly (hearing rule 3) | the screen goes dark, then comes back on the key press. Then the same tone as H2 | ~3 min | no wake after the key press within ~30 s: tell the bench, do not press the power button |
| 7 | M1 (headset type), if time | unplug the headphones, plug in the headset (not on your ears), wait ~5 s, then swap back to the headphones. Tell the bench the headset brand and type | no sound expected | ~2 min | any sound |
| 8 | M2 (headset microphone), if time | headset plugged in, its mic near your mouth. When the bench starts: stay silent 5 s, then count aloud 5 s | no sound expected | ~1 min | any sound in the earpieces |
| 9 | M3 (play and record together), if time | headset on the desk, not on your ears | a faint 10 s beep from the earpieces on the desk, then a second one. Report: was it continuous? | ~2 min | loud or harsh: pull the plug |

## If the machine hangs in A1

A1 protects itself. If the new audio setup stalls the machine, a hardware timer restarts it about
10 s later, with no help from you. The machine then waits for the bench, and the bench puts back the
last working setup by itself.

- You cannot tell a hang from the screen. The bench sees it and tells you.
- **Your action only if the bench asks** (that happens when the machine has not come back to the
  bench within about a minute):
  1. Press and hold the power button until the machine switches off (about 10 s).
  2. Release it, wait 5 s, then press it once briefly.
  3. Tell the bench when you have done this. Touch nothing else. The bench sees the machine waiting
     and restores the last working setup (a normal bench boot, ~5 min).
- After a hang, A1 is not retried tonight, and the H and M steps do not run.

## Stop for the evening when

- A1 or H0 fails: no sound steps tonight.
- H1 ends with the device in an error state: the bench removes the driver; no H2.
- Any step makes a sound from the speakers, or a sound you did not expect.
- You want to stop: say so. Unplug the headphones first.
