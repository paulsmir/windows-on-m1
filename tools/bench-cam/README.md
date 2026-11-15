# bench-cam

An old Android phone on a USB cable, standing in front of the test bench, used as
an on-demand camera: any shell on the host can take a photo of the bench now.

- Operator checklist (Russian): `docs/bench-cam/OPERATOR_RU.md`
- One-page note for agent sessions: `docs/bench-cam/FOR_SESSIONS.md`

## Commands

```
tools/bench-cam/snap.sh [--out FILE] [--label TEXT] [--region NAME]... [--all-regions]
                        [--every SECONDS --count N [--sheet]] [--profile NAME]
                        [--width PX] [--quality Q] [--ev STEPS] [--focus auto|DIOPTRES]
                        [--rotate 0|90|180|270] [--settle-ms MS] [--json]
tools/bench-cam/status.sh [--json]
tools/bench-cam/bench-cam install | bind | caps | prune
tools/bench-cam/bench-cam region set NAME X0 Y0 X1 Y1 | rm NAME | list | show [--ref FILE]
tools/bench-cam/bench-cam config show | set KEY [VALUE] [--profile NAME]
```

`snap.sh` prints the frame path, `sha256 <hex>`, one `region <name> <path>` line per
requested crop and an `info` line (size, ISO, exposure, whether exposure and focus
settled). A frame takes about four seconds.

Exit codes: 0 ok, 2 phone not connected, 3 USB debugging not authorised, 4 app not
installed, 5 capture or transfer failed, 6 phone restarted and not unlocked since,
7 host volume too full. The reason is printed on stderr.

## Where things are stored

Everything that is produced lives in `<repository>/.local/bench-cam/`, which is
ignored by git (override with `BENCH_CAM_HOME`):

- `<UTC>.jpg` frames, `<UTC>.json` sidecars (label, hash, capture metadata),
  `<UTC>.<region>.jpg` crops, `<UTC>.sheet.jpg` contact sheets, `captures.jsonl` index;
- `config.json` (bound device, defaults, profiles), `regions.json`, `caps.json`, `build/`.

Photos show a private room and private screens. They are never committed and never
leave the host. The store is capped (`max_store_mb`, default 3 GiB) and keeps
`min_free_mb` (default 6.5 GiB) free on the volume: unlabelled frames older than an
hour are removed first, oldest first.

## How it works

Approach 1 from the task (camera intent plus a shutter key event) needs an unlocked,
lit screen and the vendor camera UI, so it cannot run for hours unattended. The tool
therefore uses a small own app (`app/`, package `local.benchcam`, Java, Camera2,
no dependencies):

- `SnapService` is a foreground service that only the adb shell may start (it requires
  the `DUMP` permission). One start request takes one picture: open the rear camera,
  run a preview until exposure and focus settle (bounded by `--settle-ms`), capture a
  JPEG, close the camera, write `<id>.jpg` and `<id>.json` to the app's external files
  directory. The service stops itself after a minute without requests.
- The host fetches the result with `adb exec-out`, deletes it on the phone and checks
  the byte count. Anything left behind is removed by the app after ten minutes.
- The app has no `INTERNET` permission and does not use the microphone.
- It works with the phone screen off and the keyguard locked. After a phone restart
  the phone must be unlocked once (file-based encryption), which `status` reports.

`build-apk.sh` builds with the installed Android SDK only (`javac`, `d8`, `aapt2`,
`zipalign`, `apksigner`) and signs with the local debug keystore; there is no Gradle
project and nothing is downloaded.

Only the bound phone is addressed (`adb -s <serial>`). The tool never restarts the
adb server and touches no other USB device. The serial number is kept in the
untracked `config.json`.

## Calibration

Regions are fractions of the upright frame, so they survive a change of resolution:

```
tools/bench-cam/snap.sh --label calibration
tools/bench-cam/bench-cam region show            # frame with a 10 % grid and the regions
tools/bench-cam/bench-cam region set panel 0.08 0.30 0.52 0.74
tools/bench-cam/snap.sh --all-regions
```

Repeat the calibration whenever the phone or the bench is moved.

## Measured on the first phone (Honor 9, Android 9)

- Rear camera: 3968x2976, hardware level LIMITED; no manual sensor control, so
  `--iso`/`--exposure-ms` fall back to auto exposure (recorded in `notes`). Auto
  exposure reaches ISO 3500 at 60 ms. Exposure compensation is +-4 steps of 1/2 EV.
- `--focus DIOPTRES` is accepted by the camera; whether the lens really holds the
  distance has to be checked on a placed phone.
- The JPEG may carry padding after the end-of-image marker.
- The phone is mounted in landscape, so the stored default is `rotate 0`.
- After the phone ran on battery (cable unplugged), the vendor power manager set the
  app-op `RUN_ANY_IN_BACKGROUND` to `ignore`; the foreground service was demoted and
  the camera refused the app ("cannot open camera from background"). `snap` detects
  this error, restores the app-op over adb and retries once; `status` reports
  `background_restricted`.
- At about 70 cm, taskbar-sized text on the laptop panel is readable in a region crop.

## Tests

`python3 -m unittest tests/test_bench_cam.py` exercises the host contract against a
fake adb (failure reasons, storage, crops, pruning). The phone side is verified on
the device.
