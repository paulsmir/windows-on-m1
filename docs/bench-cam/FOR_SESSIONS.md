# Bench camera: note for agent sessions

A phone in front of the J313 bench takes a photo on demand. Use it instead of asking
the operator to look.

## Call

```
tools/bench-cam/status.sh                     # is the camera usable right now?
tools/bench-cam/snap.sh --label "EXP1234 before restart" --all-regions
tools/bench-cam/snap.sh --every 5 --count 12 --sheet --label "EXP1234 reset"   # a transition
```

Output: line 1 the frame path, line 2 `sha256 <hex>`, then `region <name> <path>` per
crop and an `info` line. A frame takes about 4 s; plan for that, it is not a video.
Non-zero exit means no photo; stderr says why (2 not connected, 3 not authorised,
4 app missing, 5 capture failed, 6 phone needs one manual unlock, 7 host disk full).
Record the path and the sha256 as evidence. Frames stay in `.local/bench-cam/`
(untracked): never commit, upload or paste them anywhere.

## Read

- Read the region crops (`<UTC>.panel.jpg`, `.external.jpg`, `.keyboard.jpg`), not the
  full 12 MP frame: the full frame is downscaled when viewed and small text is lost.
  For a series read the contact sheet (`<UTC>.sheet.jpg`) first.
- Check the `info` line before judging brightness: at `iso=3500 exposure=60.0ms` the
  camera is at its limit, so the scene is dark and a dim glow may be invisible.
- The camera raises exposure automatically. A panel that looks grey may be a black
  panel in a dark room; a lit panel can wash out to white. Compare with a frame of a
  known state taken under the same light, with the same options.
- Keyboard backlight: compare two frames (before/after) with the same options; in a
  lit room low backlight levels are not distinguishable.

## Say what is not determinable

The camera only shows what is visible from one fixed viewpoint at one instant. State
explicitly when the photo cannot answer the question, for example:

- text too small or blurred to read (do not guess a stop code);
- a state that lasted less than the frame interval;
- the phone or bench was moved (regions no longer match: look at the full frame);
- reflections or glare on a screen; a screen outside the frame;
- "black" versus "powered off" versus "backlight on with a black image";
- anything about the guest that is not on a screen.

Do not move, restart or reconfigure the phone from a bench session; report a problem
with `status.sh` output instead.
