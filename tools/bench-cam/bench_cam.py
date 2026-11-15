#!/usr/bin/env python3
"""Bench camera: on-demand photos of the test bench from an Android phone over adb.

The phone runs the small `local.benchcam` app from ./app. Each capture is one
`am start-foreground-service` request; the app writes a JPEG and a JSON result to
its external files directory, and this tool fetches both and deletes them on the
phone. Captures, configuration and calibration regions live outside version
control, in <repository>/.local/bench-cam (override with BENCH_CAM_HOME).

Only the selected adb device is ever addressed (`adb -s <serial>`); the adb
server is never killed and no other USB device is touched.
"""

import argparse
import datetime as dt
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
PACKAGE = "local.benchcam"
SERVICE = PACKAGE + "/.SnapService"
REMOTE_DIR = "/sdcard/Android/data/" + PACKAGE + "/files"

EXIT_USAGE = 1
EXIT_NO_DEVICE = 2
EXIT_NOT_AUTHORISED = 3
EXIT_NOT_INSTALLED = 4
EXIT_CAPTURE_FAILED = 5
EXIT_PHONE_LOCKED = 6
EXIT_HOST_STORAGE = 7

CAPTURE_OPTIONS = ("width", "quality", "rotate", "ev", "iso", "exposure_ms", "focus", "settle_ms", "camera")
DEFAULTS = {"quality": 88, "max_store_mb": 3072, "min_free_mb": 6656}


class BenchCamError(Exception):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


# --------------------------------------------------------------------------- storage


def home():
    override = os.environ.get("BENCH_CAM_HOME")
    if override:
        return Path(override)
    try:
        common = subprocess.run(
            ["git", "-C", str(HERE), "rev-parse", "--path-format=absolute", "--git-common-dir"],
            capture_output=True, text=True, timeout=10, check=True,
        ).stdout.strip()
        return Path(common).parent / ".local" / "bench-cam"
    except (subprocess.SubprocessError, OSError):
        return HERE.parents[1] / ".local" / "bench-cam"


def load_json(path, fallback):
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except FileNotFoundError:
        return fallback
    except ValueError as error:
        raise BenchCamError(EXIT_USAGE, f"{path} is not valid JSON: {error}")


def save_json(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    partial = path.with_name(path.name + ".part")
    partial.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    partial.replace(path)


def load_config():
    config = dict(DEFAULTS)
    config.update(load_json(home() / "config.json", {}))
    return config


def update_config(**changes):
    stored = load_json(home() / "config.json", {})
    for key, value in changes.items():
        if value is None:
            stored.pop(key, None)
        else:
            stored[key] = value
    save_json(home() / "config.json", stored)


def load_regions():
    return load_json(home() / "regions.json", {})


def utc_now():
    return dt.datetime.now(dt.timezone.utc)


def captures():
    """Stored frames, oldest first, as (path, sidecar dict)."""
    found = []
    for path in sorted(home().glob("*.jpg")):
        if path.name.count(".") != 1:
            continue  # region crops and overlays are named <frame>.<suffix>.jpg
        found.append((path, load_json(path.with_suffix(".json"), {})))
    return found


def frame_files(path):
    return [path, path.with_suffix(".json"), *path.parent.glob(path.stem + ".*.jpg")]


def free_mb(path):
    return shutil.disk_usage(path).free // (1024 * 1024)


def prune(config, keep_recent_s=3600):
    """Keeps the store under max_store_mb and the volume above min_free_mb.

    Unlabelled frames go first, oldest first; frames from the last hour stay.
    """
    root = home()
    if not root.exists():
        return 0
    frames = captures()
    now = time.time()

    def store_mb():
        return sum(p.stat().st_size for p in root.glob("*.jpg")) // (1024 * 1024)

    removed = 0
    order = [f for f in frames if not f[1].get("label")] + [f for f in frames if f[1].get("label")]
    for path, _meta in order:
        if store_mb() <= config["max_store_mb"] and free_mb(root) >= config["min_free_mb"]:
            break
        if now - path.stat().st_mtime < keep_recent_s:
            continue
        for item in frame_files(path):
            item.unlink(missing_ok=True)
        removed += 1
    return removed


# ------------------------------------------------------------------------------- adb


def adb_path():
    override = os.environ.get("BENCH_CAM_ADB")
    if override:
        return override
    found = shutil.which("adb")
    if found:
        return found
    sdk = os.environ.get("ANDROID_SDK_ROOT") or os.environ.get("ANDROID_HOME") \
        or str(Path.home() / "Library/Android/sdk")
    candidate = Path(sdk) / "platform-tools" / "adb"
    if candidate.exists():
        return str(candidate)
    raise BenchCamError(EXIT_NO_DEVICE, "adb not found on this computer")


def adb(args, serial=None, timeout=15, binary=False):
    command = [adb_path()]
    if serial:
        command += ["-s", serial]
    command += list(args)
    try:
        done = subprocess.run(command, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        raise BenchCamError(EXIT_NO_DEVICE, f"adb did not answer within {timeout} s: {' '.join(args[:3])}")
    except OSError as error:
        raise BenchCamError(EXIT_NO_DEVICE, f"cannot run adb: {error}")
    out = done.stdout if binary else done.stdout.decode("utf-8", "replace")
    return done.returncode, out, done.stderr.decode("utf-8", "replace")


def shell(serial, script, timeout=15):
    code, out, err = adb(["shell", script], serial, timeout)
    return code, out.replace("\r\n", "\n"), err


def list_devices():
    code, out, err = adb(["devices"], timeout=20)
    if code != 0:
        raise BenchCamError(EXIT_NO_DEVICE, "adb devices failed: " + err.strip())
    devices = []
    for line in out.splitlines()[1:]:
        parts = line.split()
        if len(parts) >= 2:
            devices.append((parts[0], parts[1]))
    return devices


def pick_device(config):
    """Returns the serial of the bench phone, or raises with a clear reason."""
    wanted = os.environ.get("BENCH_CAM_SERIAL") or config.get("serial")
    devices = list_devices()
    if wanted:
        states = dict(devices)
        if wanted not in states:
            raise BenchCamError(EXIT_NO_DEVICE, "phone not connected: the configured device is not in `adb devices`")
        chosen = (wanted, states[wanted])
    else:
        allow_emulator = os.environ.get("BENCH_CAM_ALLOW_EMULATOR") == "1"
        physical = [d for d in devices if allow_emulator or not d[0].startswith("emulator-")]
        if not physical:
            raise BenchCamError(EXIT_NO_DEVICE, "phone not connected: no adb device (cable, USB debugging, charge-only mode?)")
        if len(physical) > 1:
            raise BenchCamError(EXIT_NO_DEVICE, "several adb devices and none bound: run `bench-cam bind` with only the bench phone connected")
        chosen = physical[0]
    serial, state = chosen
    if state == "offline":
        adb(["reconnect", "offline"], timeout=10)
        time.sleep(2)
        state = dict(list_devices()).get(serial, "missing")
    if state == "unauthorized":
        raise BenchCamError(EXIT_NOT_AUTHORISED, "phone connected but USB debugging is not authorised: accept the RSA prompt on the phone")
    if state != "device":
        raise BenchCamError(EXIT_NO_DEVICE, f"phone not usable: adb state is `{state}`")
    return serial


def unlocked_since_boot(serial):
    _code, out, _err = shell(serial, "getprop sys.user.0.ce_available")
    return out.strip() != "false"


def installed(serial):
    _code, out, _err = shell(serial, "pm path " + PACKAGE)
    return "package:" in out


# --------------------------------------------------------------------------- capture


def shell_quote(value):
    return "'" + str(value).replace("'", "'\\''") + "'"


def request(serial, action, request_id, extras, wait_s=25):
    """Starts one app request and returns its JSON result."""
    command = f"am start-foreground-service -n {SERVICE} -a {action} --es id {shell_quote(request_id)}"
    for key, value in extras.items():
        command += f" --es {key} {shell_quote(value)}"
    _code, out, err = shell(serial, command)
    text = (out + err).strip()
    if "Error" in text or "Exception" in text:
        if not installed(serial):
            raise BenchCamError(EXIT_NOT_INSTALLED, "the bench-cam app is not installed on the phone: run `bench-cam install`")
        raise BenchCamError(EXIT_CAPTURE_FAILED, "the phone refused to start the capture service: " + text.splitlines()[-1])

    remote = f"{REMOTE_DIR}/{request_id}.json"
    deadline = time.monotonic() + wait_s
    while time.monotonic() < deadline:
        code, out, _err = shell(serial, f"cat {remote} 2>/dev/null")
        if code == 0 and out.strip().endswith("}"):
            try:
                return json.loads(out)
            except ValueError:
                pass
        time.sleep(0.2)

    if not unlocked_since_boot(serial):
        raise BenchCamError(EXIT_PHONE_LOCKED, "phone was restarted and has not been unlocked since: unlock it once by hand")
    _code, log, _err = shell(serial, "logcat -d -t 20 -s BenchCam:* AndroidRuntime:E 2>/dev/null")
    tail = " | ".join(line for line in log.splitlines()[-4:] if line.strip())
    raise BenchCamError(EXIT_CAPTURE_FAILED, f"no result from the phone within {wait_s} s (app killed or blocked by the power manager?) {tail}".strip())


def lift_background_restriction(serial):
    shell(serial, f"cmd appops set {PACKAGE} RUN_ANY_IN_BACKGROUND allow")
    shell(serial, f"dumpsys deviceidle whitelist +{PACKAGE}")


def cleanup_remote(serial, request_id):
    shell(serial, f"rm -f {REMOTE_DIR}/{request_id}.jpg {REMOTE_DIR}/{request_id}.json {REMOTE_DIR}/{request_id}.*.part")


def capture_extras(options):
    extras = {}
    for key in CAPTURE_OPTIONS:
        value = options.get(key)
        if value is None or value == "" or value == "auto":
            continue
        if key == "exposure_ms":
            extras["exposure_us"] = int(float(value) * 1000)
        else:
            extras[key] = value
    return extras


def normalise_orientation(path):
    """Bakes an EXIF rotation into the pixels so that regions always mean the same area."""
    try:
        from PIL import Image, ImageOps
    except ImportError:
        return False
    with Image.open(path) as image:
        if image.getexif().get(0x0112, 1) == 1:
            return False
        turned = ImageOps.exif_transpose(image)
        turned.save(path, "JPEG", quality=92)
    return True


def crop_regions(path, names, regions):
    if not names:
        return {}
    try:
        from PIL import Image
    except ImportError:
        raise BenchCamError(EXIT_USAGE, "region crops need the Pillow package for this python3")
    made = {}
    with Image.open(path) as image:
        width, height = image.size
        for name in names:
            if name not in regions:
                raise BenchCamError(EXIT_USAGE, f"unknown region `{name}` (known: {', '.join(sorted(regions)) or 'none'})")
            x0, y0, x1, y1 = regions[name]
            box = (round(x0 * width), round(y0 * height), round(x1 * width), round(y1 * height))
            target = path.with_name(f"{path.stem}.{name}.jpg")
            image.crop(box).save(target, "JPEG", quality=92)
            made[name] = str(target)
    return made


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def snap_once(serial, config, options, label=None, out=None, region_names=()):
    root = home()
    root.mkdir(parents=True, exist_ok=True)
    prune(config)
    if free_mb(root) < config["min_free_mb"] - 256:
        raise BenchCamError(EXIT_HOST_STORAGE, f"host volume has only {free_mb(root)} MiB free; refusing to store more frames")

    taken = utc_now()
    stamp = taken.strftime("%Y%m%dT%H%M%SZ")
    target = Path(out) if out else root / f"{stamp}.jpg"
    suffix = 2
    while not out and target.exists():
        target = root / f"{stamp}-{suffix}.jpg"
        suffix += 1
    request_id = f"{target.stem}-{os.getpid()}"

    started = time.monotonic()
    healed = False
    try:
        result = request(serial, "snap", request_id, capture_extras(options))
        if not result.get("ok") and "from background" in str(result.get("error")):
            # The vendor power manager restricted the app (seen after running on battery):
            # its foreground service was demoted and the camera refuses background callers.
            lift_background_restriction(serial)
            cleanup_remote(serial, request_id)
            healed = True
            result = request(serial, "snap", request_id, capture_extras(options))
        if not result.get("ok"):
            reason = result.get("error", "unknown error")
            if not unlocked_since_boot(serial):
                raise BenchCamError(EXIT_PHONE_LOCKED, "phone was restarted and has not been unlocked since: unlock it once by hand")
            raise BenchCamError(EXIT_CAPTURE_FAILED, f"capture failed on the phone: {reason}")
        code, data, err = adb(["exec-out", f"cat {REMOTE_DIR}/{request_id}.jpg"], serial, timeout=60, binary=True)
        # Some camera stacks pad the file after the end-of-image marker, so only the start is checked.
        if code != 0 or len(data) != result.get("bytes") or data[:2] != b"\xff\xd8":
            raise BenchCamError(EXIT_CAPTURE_FAILED, f"transfer incomplete: got {len(data)} of {result.get('bytes')} bytes {err.strip()}")
    finally:
        try:
            cleanup_remote(serial, request_id)
        except BenchCamError:
            pass  # the app removes anything older than ten minutes on its next request

    target.parent.mkdir(parents=True, exist_ok=True)
    partial = target.with_name(target.name + ".part")
    partial.write_bytes(data)
    partial.replace(target)
    normalise_orientation(target)

    meta = {
        "file": str(target),
        "sha256": sha256(target),
        "taken_utc": taken.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "label": label or "",
        "round_trip_ms": round((time.monotonic() - started) * 1000),
        "background_restriction_lifted": healed,
        "options": {k: v for k, v in options.items() if v is not None},
        "phone": {k: v for k, v in result.items() if k not in ("id", "ok")},
    }
    meta["regions"] = crop_regions(target, region_names, load_regions())
    save_json(target.with_suffix(".json"), meta)
    with open(root / "captures.jsonl", "a", encoding="utf-8") as index:
        index.write(json.dumps({k: meta[k] for k in ("file", "sha256", "taken_utc", "label")}) + "\n")
    return meta


def describe(meta):
    phone = meta["phone"]
    exposure = phone.get("exposure_ns")
    parts = [
        f"{phone.get('width')}x{phone.get('height')}",
        f"iso={phone.get('iso')}",
        f"exposure={exposure / 1e6:.1f}ms" if exposure else "exposure=?",
        f"settled={phone.get('settled')}",
        f"round_trip={meta['round_trip_ms']}ms",
    ]
    if phone.get("notes"):
        parts.append("notes=" + "; ".join(phone["notes"]))
    return " ".join(parts)


def contact_sheet(metas, target, columns=4, cell_width=640):
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        return None
    if not metas:
        return None
    if len(metas) > 24:  # evenly spaced selection keeps the sheet readable
        metas = [metas[round(i * (len(metas) - 1) / 23)] for i in range(24)]
    thumbs = []
    for meta in metas:
        with Image.open(meta["file"]) as image:
            ratio = cell_width / image.width
            thumb = image.convert("RGB").resize((cell_width, round(image.height * ratio)))
        draw = ImageDraw.Draw(thumb)
        caption = meta["taken_utc"][11:19] + "Z"
        draw.rectangle((0, 0, 8 * len(caption) + 12, 18), fill=(0, 0, 0))
        draw.text((6, 3), caption, fill=(255, 255, 0))
        thumbs.append(thumb)
    cell_height = max(t.height for t in thumbs)
    rows = -(-len(thumbs) // columns)
    sheet = Image.new("RGB", (cell_width * min(columns, len(thumbs)), cell_height * rows))
    for index, thumb in enumerate(thumbs):
        sheet.paste(thumb, ((index % columns) * cell_width, (index // columns) * cell_height))
    sheet.save(target, "JPEG", quality=85)
    return str(target)


# -------------------------------------------------------------------------- commands


def effective_options(args, config):
    options = {}
    profile = {}
    if getattr(args, "profile", None):
        profiles = config.get("profiles", {})
        if args.profile not in profiles:
            raise BenchCamError(EXIT_USAGE, f"unknown profile `{args.profile}` (known: {', '.join(sorted(profiles)) or 'none'})")
        profile = profiles[args.profile]
    for key in CAPTURE_OPTIONS:
        value = getattr(args, key, None)
        if value is None:
            value = profile.get(key, config.get(key))
        options[key] = value
    return options


def cmd_snap(args):
    config = load_config()
    options = effective_options(args, config)
    if args.out and args.count > 1:
        raise BenchCamError(EXIT_USAGE, "--out cannot be combined with --count")
    regions = list(args.region or [])
    if args.all_regions:
        regions = sorted(load_regions())

    metas, failures = [], []
    begin = time.monotonic()
    for index in range(args.count):
        if index:
            delay = begin + index * args.every - time.monotonic()
            if delay > 0:
                time.sleep(delay)
        try:
            serial = pick_device(config)
            meta = snap_once(serial, config, options, args.label, args.out, regions)
        except BenchCamError as error:
            if args.count == 1:
                raise
            failures.append((index, error))
            print(f"frame {index + 1}/{args.count} FAILED: {error}", file=sys.stderr, flush=True)
            continue
        metas.append(meta)
        if args.json:
            print(json.dumps(meta), flush=True)
        else:
            print(meta["file"])
            print("sha256 " + meta["sha256"])
            for name, path in meta["regions"].items():
                print(f"region {name} {path}")
            print("info " + describe(meta), flush=True)

    if args.count > 1:
        sheet = None
        if args.sheet and metas:
            sheet = contact_sheet(metas, Path(metas[0]["file"]).with_suffix(".sheet.jpg"))
        print(f"frames ok={len(metas)} failed={len(failures)}" + (f" sheet {sheet}" if sheet else ""))
        if failures:
            raise BenchCamError(failures[-1][1].code, f"{len(failures)} of {args.count} frames failed; last: {failures[-1][1]}")
    return 0


def first_match(pattern, text, fallback="unknown"):
    match = re.search(pattern, text)
    return match.group(1) if match else fallback


def cmd_status(args):
    config = load_config()
    status = {"connected": False, "authorised": False}
    code = 0
    try:
        serial = pick_device(config)
    except BenchCamError as error:
        status["problem"] = str(error)
        status["authorised"] = False
        status["connected"] = error.code == EXIT_NOT_AUTHORISED
        code = error.code
        serial = None
    if serial:
        status["connected"] = status["authorised"] = True
        _c, props, _e = shell(serial, "getprop ro.product.model; getprop ro.build.version.release; getprop sys.user.0.ce_available")
        lines = (props.splitlines() + ["", "", ""])[:3]
        status["model"], status["android"] = lines[0], lines[1]
        status["unlocked_since_boot"] = lines[2].strip() != "false"
        _c, battery, _e = shell(serial, "dumpsys battery")
        status["battery_percent"] = first_match(r"level: (\d+)", battery)
        state = first_match(r"status: (\d+)", battery)
        status["charging"] = {"2": "charging", "5": "full", "3": "discharging", "4": "not charging"}.get(state, "unknown")
        status["battery_temp_c"] = first_match(r"temperature: (\d+)", battery)
        if status["battery_temp_c"] != "unknown":
            status["battery_temp_c"] = int(status["battery_temp_c"]) / 10
        _c, power, _e = shell(serial, "dumpsys power | grep -E 'mWakefulness='")
        status["screen"] = first_match(r"mWakefulness=(\w+)", power)
        _c, window, _e = shell(serial, "dumpsys window | grep -E 'mShowingLockscreen|mDreamingLockscreen|isStatusBarKeyguard|showing=' | head -5")
        if re.search(r"(mShowingLockscreen|isStatusBarKeyguard|showing)=true", window):
            status["keyguard"] = "locked"
        elif re.search(r"(mShowingLockscreen|isStatusBarKeyguard|showing)=false", window):
            status["keyguard"] = "unlocked"
        else:
            status["keyguard"] = "unknown"
        _c, space, _e = shell(serial, "df -k /sdcard | tail -1")
        fields = space.split()
        status["phone_free_mb"] = int(fields[3]) // 1024 if len(fields) > 3 and fields[3].isdigit() else "unknown"
        status["app_installed"] = installed(serial)
        if status["app_installed"]:
            _c, package, _e = shell(serial, f"dumpsys package {PACKAGE} | grep -E 'versionName|android.permission.CAMERA'")
            status["app_version"] = first_match(r"versionName=(\S+)", package)
            status["camera_permission"] = "CAMERA: granted=true" in package
            _c, leftovers, _e = shell(serial, f"ls {REMOTE_DIR} 2>/dev/null | wc -l")
            status["files_left_on_phone"] = leftovers.strip()
            _c, ops, _e = shell(serial, f"cmd appops get {PACKAGE} RUN_ANY_IN_BACKGROUND")
            status["background_restricted"] = "ignore" in ops or "deny" in ops
            if not status["camera_permission"]:
                status["problem"] = "camera permission not granted: run `bench-cam install` or open the app on the phone"
                code = EXIT_CAPTURE_FAILED
        else:
            status["problem"] = "the bench-cam app is not installed: run `bench-cam install`"
            code = EXIT_NOT_INSTALLED
        if not status["unlocked_since_boot"]:
            status["problem"] = "phone was restarted and has not been unlocked since"
            code = EXIT_PHONE_LOCKED

    frames = captures()
    status["store"] = str(home())
    status["stored_frames"] = len(frames)
    status["last_capture_utc"] = frames[-1][1].get("taken_utc", "unknown") if frames else "never"
    status["host_free_mb"] = free_mb(home()) if home().exists() else free_mb(home().parent.parent)
    status["regions"] = sorted(load_regions())

    if args.json:
        print(json.dumps(status, indent=2))
    else:
        for key, value in status.items():
            print(f"{key}: {value}")
    return code


def cmd_caps(_args):
    config = load_config()
    serial = pick_device(config)
    request_id = f"caps-{os.getpid()}"
    try:
        result = request(serial, "caps", request_id, {})
    finally:
        cleanup_remote(serial, request_id)
    save_json(home() / "caps.json", result)
    print(json.dumps(result, indent=2))
    return 0


def cmd_bind(_args):
    config = load_config()
    config.pop("serial", None)
    serial = pick_device(config)
    update_config(serial=serial)
    print("bound to the connected phone (serial stored in the untracked config)")
    return 0


def cmd_install(args):
    config = load_config()
    serial = pick_device(config)
    build_dir = home() / "build"
    environment = dict(os.environ, BENCH_CAM_BUILD_DIR=str(build_dir))
    built = subprocess.run([str(HERE / "build-apk.sh")], env=environment, capture_output=True, text=True, timeout=300)
    if built.returncode != 0:
        raise BenchCamError(EXIT_USAGE, "APK build failed: " + (built.stderr or built.stdout).strip()[-400:])
    apk = build_dir / "bench-cam.apk"
    print("installing (the phone may ask to confirm an install over USB) ...", flush=True)
    code, out, err = adb(["install", "-r", str(apk)], serial, timeout=180)
    if code != 0 or "Success" not in out:
        raise BenchCamError(EXIT_NOT_INSTALLED, "adb install failed: " + (out + err).strip()[-300:])
    shell(serial, f"pm grant {PACKAGE} android.permission.CAMERA")
    lift_background_restriction(serial)
    if not config.get("serial") and not args.no_bind:
        update_config(serial=serial)
    print("installed; camera permission granted; phone bound")
    return 0


def parse_box(values, reference):
    numbers = [float(v) for v in values]
    if max(numbers) > 1.0:
        try:
            from PIL import Image
        except ImportError:
            raise BenchCamError(EXIT_USAGE, "pixel coordinates need the Pillow package; pass fractions 0..1 instead")
        if reference is None:
            raise BenchCamError(EXIT_USAGE, "pixel coordinates need a reference frame, and no frame is stored yet")
        with Image.open(reference) as image:
            width, height = image.size
        numbers = [numbers[0] / width, numbers[1] / height, numbers[2] / width, numbers[3] / height]
    x0, y0, x1, y1 = numbers
    if not (0 <= x0 < x1 <= 1 and 0 <= y0 < y1 <= 1):
        raise BenchCamError(EXIT_USAGE, "region must satisfy 0 <= x0 < x1 <= 1 and 0 <= y0 < y1 <= 1")
    return [round(v, 4) for v in numbers]


def cmd_region(args):
    regions = load_regions()
    frames = captures()
    reference = Path(args.ref) if getattr(args, "ref", None) else (frames[-1][0] if frames else None)
    if args.action == "set":
        regions[args.name] = parse_box(args.box, reference)
        save_json(home() / "regions.json", regions)
        print(f"{args.name}: {regions[args.name]}")
    elif args.action == "rm":
        regions.pop(args.name, None)
        save_json(home() / "regions.json", regions)
    elif args.action == "list":
        for name in sorted(regions):
            print(f"{name}: {regions[name]}")
    elif args.action == "show":
        if reference is None:
            raise BenchCamError(EXIT_USAGE, "no frame to draw on: take a snap first or pass --ref")
        try:
            from PIL import Image, ImageDraw
        except ImportError:
            raise BenchCamError(EXIT_USAGE, "region overlay needs the Pillow package for this python3")
        with Image.open(reference) as image:
            ratio = 1600 / image.width
            view = image.convert("RGB").resize((1600, round(image.height * ratio)))
        draw = ImageDraw.Draw(view)
        for step in range(1, 10):
            x, y = view.width * step // 10, view.height * step // 10
            draw.line((x, 0, x, view.height), fill=(90, 90, 90))
            draw.line((0, y, view.width, y), fill=(90, 90, 90))
            draw.text((x + 3, 3), f"{step / 10:.1f}", fill=(255, 255, 0))
            draw.text((3, y + 3), f"{step / 10:.1f}", fill=(255, 255, 0))
        for name, (x0, y0, x1, y1) in sorted(regions.items()):
            box = (x0 * view.width, y0 * view.height, x1 * view.width, y1 * view.height)
            draw.rectangle(box, outline=(255, 0, 0), width=4)
            draw.text((box[0] + 6, box[1] + 6), name, fill=(255, 0, 0))
        target = reference.with_name(reference.stem + ".regions.jpg")
        view.save(target, "JPEG", quality=85)
        print(target)
    return 0


def cmd_config(args):
    if args.action == "show":
        visible = {k: ("<set>" if k == "serial" else v) for k, v in load_config().items()}
        print(json.dumps(visible, indent=2, sort_keys=True))
        return 0
    value = args.value
    if value is not None and re.fullmatch(r"-?\d+", value):
        value = int(value)
    if args.profile:
        profiles = load_json(home() / "config.json", {}).get("profiles", {})
        entry = profiles.setdefault(args.profile, {})
        if value is None:
            entry.pop(args.key, None)
        else:
            entry[args.key] = value
        update_config(profiles=profiles)
    else:
        update_config(**{args.key: value})
    return 0


def cmd_prune(_args):
    print(f"removed {prune(load_config(), keep_recent_s=0)} frames")
    return 0


def build_parser():
    parser = argparse.ArgumentParser(prog="bench-cam", description=__doc__.split("\n\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)

    snap = commands.add_parser("snap", help="take a photo now")
    snap.add_argument("--out", help="write the frame to this file instead of the store")
    snap.add_argument("--label", help="free text stored with the frame (labelled frames are pruned last)")
    snap.add_argument("--region", action="append", help="also write a crop of this calibrated region (repeatable)")
    snap.add_argument("--all-regions", action="store_true", help="write a crop of every calibrated region")
    snap.add_argument("--every", type=float, default=5.0, help="seconds between frames with --count")
    snap.add_argument("--count", type=int, default=1, help="number of frames")
    snap.add_argument("--sheet", action="store_true", help="with --count: also write one contact sheet")
    snap.add_argument("--profile", help="named option set from the config (for example `dark`)")
    snap.add_argument("--width", type=int, help="minimum frame width in pixels (default: largest)")
    snap.add_argument("--quality", type=int, help="JPEG quality 40..100")
    snap.add_argument("--rotate", type=int, choices=(0, 90, 180, 270), help="JPEG orientation in degrees")
    snap.add_argument("--ev", type=int, help="auto-exposure compensation in device steps")
    snap.add_argument("--iso", type=int, help="manual sensitivity (with --exposure-ms)")
    snap.add_argument("--exposure-ms", dest="exposure_ms", type=float, help="manual exposure time")
    snap.add_argument("--focus", help="`auto` or a fixed focus distance in dioptres (1/metres)")
    snap.add_argument("--settle-ms", dest="settle_ms", type=int, help="longest wait for exposure and focus")
    snap.add_argument("--camera", help="camera id (default: first rear camera)")
    snap.add_argument("--json", action="store_true", help="print one JSON object per frame")
    snap.set_defaults(handler=cmd_snap)

    status = commands.add_parser("status", help="phone, app and store state")
    status.add_argument("--json", action="store_true")
    status.set_defaults(handler=cmd_status)

    commands.add_parser("caps", help="dump the phone's camera capabilities").set_defaults(handler=cmd_caps)
    commands.add_parser("bind", help="remember the connected phone as the bench camera").set_defaults(handler=cmd_bind)
    install = commands.add_parser("install", help="build the app and install it on the phone")
    install.add_argument("--no-bind", action="store_true")
    install.set_defaults(handler=cmd_install)

    region = commands.add_parser("region", help="calibrated crop regions")
    actions = region.add_subparsers(dest="action", required=True)
    setter = actions.add_parser("set", help="define a region as fractions 0..1 or pixels of the reference frame")
    setter.add_argument("name")
    setter.add_argument("box", nargs=4, metavar=("X0", "Y0", "X1", "Y1"))
    setter.add_argument("--ref", help="reference frame for pixel coordinates (default: newest frame)")
    actions.add_parser("rm").add_argument("name")
    actions.add_parser("list")
    actions.add_parser("show", help="draw the regions and a 10 %% grid on a frame").add_argument("--ref")
    region.set_defaults(handler=cmd_region)

    config = commands.add_parser("config", help="stored defaults and profiles")
    config_actions = config.add_subparsers(dest="action", required=True)
    config_actions.add_parser("show")
    config_set = config_actions.add_parser("set", help="set a default, or a profile value with --profile")
    config_set.add_argument("key")
    config_set.add_argument("value", nargs="?")
    config_set.add_argument("--profile")
    config.set_defaults(handler=cmd_config)

    commands.add_parser("prune", help="apply the store size limits now").set_defaults(handler=cmd_prune)
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        return args.handler(args)
    except BenchCamError as error:
        print(f"bench-cam: {error}", file=sys.stderr)
        return error.code
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
