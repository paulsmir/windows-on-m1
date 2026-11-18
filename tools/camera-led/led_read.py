#!/usr/bin/env python3
"""Camera indicator observer: reader for bench-cam frames.

Contract: docs/drivers/webcam/LED-OBSERVER-CARD.md parts 2-4.

    led_read.py calibrate --control ID --lit FRAME... --dark FRAME...
    led_read.py classify  --control ID --start UTC --end UTC FRAME...

Frames are the full bench-cam frames (`<UTC>.jpg` plus the `<UTC>.json`
sidecar) inside the bench-cam home (`BENCH_CAM_HOME`, default
<repository>/.local/bench-cam).  The reader only reads images.  The single
file it writes is the control `led-control-<ID>.json` in that home.  Stdout
carries counts, scores and UTC timestamps only, never a path or an image.

Verdicts per frame: lit, dark, indeterminate, invalid.  Only lit and dark
are observations; indeterminate and invalid never count as one.
"""
import argparse
import datetime as dt
import hashlib
import json
import math
import os
import re
import subprocess
import sys
from pathlib import Path

try:
    from PIL import Image, ImageStat
except ImportError:  # pragma: no cover
    Image = ImageStat = None

VERDICTS = ("lit", "dark", "indeterminate", "invalid")
OBSERVATIONS = ("lit", "dark")

MIN_CONTROL_FRAMES = 20      # per state (card part 2)
SEPARATION_FACTOR = 2.0      # lit minimum >= 2 x dark maximum
SEPARATION_SIGMA = 6.0       # and >= 6 sigma above it
REGISTRATION_NCC = 0.9
SEARCH_PX = 3                # lens/LED must be within 3 px of the control
EXPOSURE_EV = 1.0            # +-1 EV around the control's range
AMBIENT_FRACTION = 0.25      # +-25 % around the control's range
DARK_FACTOR = 1.5            # dark: score <= 1.5 x control dark maximum
DARK_FLOOR = 1.0             # ... with the maximum floored at 1 sigma
MAX_GAP_S = 6.0
WINDOW_PAD_S = 10.0
WINDOW = 2                   # 5x5 score window (half width)
RING = (10, 20)              # noise annulus radii around the LED
PATCH_HALF_MAX = 40          # registration patch half width
LED_REGION, AMBIENT_REGION = "lid-led", "led-ambient"


class ReaderError(Exception):
    pass


# ------------------------------------------------------------------ store --
def home():
    override = os.environ.get("BENCH_CAM_HOME")
    if override:
        return Path(override).resolve()
    here = Path(__file__).resolve().parent
    try:
        common = subprocess.run(
            ["git", "-C", str(here), "rev-parse", "--path-format=absolute", "--git-common-dir"],
            capture_output=True, text=True, timeout=10, check=True,
        ).stdout.strip()
        return (Path(common).parent / ".local" / "bench-cam").resolve()
    except (subprocess.SubprocessError, OSError):
        return (here.parents[1] / ".local" / "bench-cam").resolve()


def control_path(control_id):
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,64}", control_id):
        raise ReaderError(f"bad control id {control_id!r}")
    return home() / f"led-control-{control_id}.json"


def local_frame(path):
    p = Path(path).resolve()
    if home() not in p.parents:
        raise ReaderError("frame outside the bench-cam home refused")
    return p


def regions():
    try:
        r = json.loads((home() / "regions.json").read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise ReaderError("regions.json missing in the bench-cam home") from None
    for name in (LED_REGION, AMBIENT_REGION):
        if name not in r:
            raise ReaderError(f"region {name} not defined (bench-cam region set {name} ...)")
    return r


def parse_utc(s):
    return dt.datetime.strptime(s, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=dt.timezone.utc)


def fmt_utc(t):
    return t.strftime("%Y-%m-%dT%H:%M:%SZ")


# --------------------------------------------------------------- measuring --
class Frame:
    """Measurements of one frame; holds no image after construction."""

    def __init__(self, path, regs):
        p = local_frame(path)
        side_path = p.with_suffix(".json")
        try:
            side = json.loads(side_path.read_text(encoding="utf-8"))
        except (FileNotFoundError, json.JSONDecodeError):
            side = {}
        phone = side.get("phone", {})
        self.utc = side.get("taken_utc")
        self.settled = bool(phone.get("settled")) and self.utc is not None
        iso, exp_ns = phone.get("iso"), phone.get("exposure_ns")
        self.ev = math.log2(iso * exp_ns / 1e9) if iso and exp_ns else None
        self.sha256 = hashlib.sha256(p.read_bytes()).hexdigest()
        with Image.open(p) as im:
            im = im.convert("RGB")
            w, h = im.size
            self.ambient = ImageStat.Stat(im.convert("L").crop(box(regs[AMBIENT_REGION], w, h))).mean[0]
            crop = im.crop(box(regs[LED_REGION], w, h))
            self.cw, self.ch = crop.size
            r, g, b = (list(c.getdata()) for c in crop.split())
        self.excess = [gi - max(ri, bi) for ri, gi, bi in zip(r, g, b)]
        self.rb = [(ri + bi) / 2.0 for ri, bi in zip(r, b)]


def box(frac, w, h):
    x0, y0, x1, y1 = frac
    return (int(round(x0 * w)), int(round(y0 * h)), int(round(x1 * w)), int(round(y1 * h)))


def window_mean(values, w, h, x, y, half):
    s = n = 0
    for yy in range(max(0, y - half), min(h, y + half + 1)):
        row = yy * w
        for xx in range(max(0, x - half), min(w, x + half + 1)):
            s += values[row + xx]
            n += 1
    return s / n if n else 0.0


def ncc(f, ref, half, cx, cy):
    a = []
    for yy in range(cy - half, cy + half + 1):
        if yy < 0 or yy >= f.ch:
            return -1.0
        row = yy * f.cw
        for xx in range(cx - half, cx + half + 1):
            if xx < 0 or xx >= f.cw:
                return -1.0
            a.append(f.rb[row + xx])
    ma, mb = sum(a) / len(a), sum(ref) / len(ref)
    num = sum((x - ma) * (y - mb) for x, y in zip(a, ref))
    da = math.sqrt(sum((x - ma) ** 2 for x in a))
    db = math.sqrt(sum((y - mb) ** 2 for y in ref))
    return num / (da * db) if da > 0 and db > 0 else -1.0


def register(f, ctl):
    """Best (ncc, dx, dy) of the control patch within +-SEARCH_PX."""
    x, y = ctl["position"]
    best = (-1.0, 0, 0)
    for dy in range(-SEARCH_PX, SEARCH_PX + 1):
        for dx in range(-SEARCH_PX, SEARCH_PX + 1):
            c = ncc(f, ctl["reference"], ctl["patch_half"], x + dx, y + dy)
            if c > best[0]:
                best = (c, dx, dy)
    return best


def score(f, x, y):
    """Green excess of the 5x5 window at (x, y), searched +-SEARCH_PX, in
    units of the annulus noise (sigma floored at one code value)."""
    best = None
    for dy in range(-SEARCH_PX, SEARCH_PX + 1):
        for dx in range(-SEARCH_PX, SEARCH_PX + 1):
            m = window_mean(f.excess, f.cw, f.ch, x + dx, y + dy, WINDOW)
            best = m if best is None or m > best else best
    ring = []
    for yy in range(max(0, y - RING[1]), min(f.ch, y + RING[1] + 1)):
        for xx in range(max(0, x - RING[1]), min(f.cw, x + RING[1] + 1)):
            d2 = (xx - x) ** 2 + (yy - y) ** 2
            if RING[0] ** 2 <= d2 <= RING[1] ** 2:
                ring.append(f.excess[yy * f.cw + xx])
    mean = sum(ring) / len(ring) if ring else 0.0
    sd = math.sqrt(sum((v - mean) ** 2 for v in ring) / len(ring)) if ring else 0.0
    return (best - mean) / max(sd, 1.0)


# ------------------------------------------------------------- calibration --
def calibrate(control_id, lit_paths, dark_paths):
    regs = regions()
    lit_all = [Frame(p, regs) for p in lit_paths]
    dark_all = [Frame(p, regs) for p in dark_paths]
    # A capture that did not settle (or lacks its sidecar) is not a detection
    # result: it is excluded and counted, and the per-state minimum applies
    # to the remaining frames.  Every counted frame must still register and
    # classify correctly.
    lit = [f for f in lit_all if f.settled and f.ev is not None]
    dark = [f for f in dark_all if f.settled and f.ev is not None]
    excluded = {"lit_unsettled": len(lit_all) - len(lit), "dark_unsettled": len(dark_all) - len(dark)}
    reasons = []
    if len(lit) < MIN_CONTROL_FRAMES or len(dark) < MIN_CONTROL_FRAMES:
        reasons.append(f"needs {MIN_CONTROL_FRAMES} frames per state")
    if not lit or not dark:
        return write_control(control_id, {"passed": False, "reasons": reasons or ["no frames"]})
    cw, ch = lit[0].cw, lit[0].ch
    if any((f.cw, f.ch) != (cw, ch) for f in lit + dark):
        return write_control(control_id, {"passed": False, "reasons": ["frames differ in size"]})

    # LED position: peak of (mean lit excess - mean dark excess), 5x5 box.
    n = cw * ch
    diff = [sum(f.excess[i] for f in lit) / len(lit) - sum(f.excess[i] for f in dark) / len(dark) for i in range(n)]
    best, pos = None, (cw // 2, ch // 2)
    for y in range(WINDOW, ch - WINDOW):
        for x in range(WINDOW, cw - WINDOW):
            m = window_mean(diff, cw, ch, x, y, WINDOW)
            if best is None or m > best:
                best, pos = m, (x, y)
    x, y = pos
    half = min(PATCH_HALF_MAX, x - 2 * SEARCH_PX, cw - 1 - x - 2 * SEARCH_PX, y - 2 * SEARCH_PX,
               ch - 1 - y - 2 * SEARCH_PX)
    if half < 8:
        return write_control(control_id, {"passed": False, "reasons": reasons + ["LED too close to the region edge"]})
    reference = []
    for yy in range(y - half, y + half + 1):
        for xx in range(x - half, x + half + 1):
            reference.append(sum(f.rb[yy * cw + xx] for f in dark) / len(dark))

    ctl = {"position": [x, y], "patch_half": half, "reference": reference}
    for f in lit + dark:
        if register(f, ctl)[0] < REGISTRATION_NCC:
            reasons.append(f"{f.utc} registration")
    lit_s = [score(f, x, y) for f in lit]
    dark_s = [score(f, x, y) for f in dark]
    lit_min, dark_max = min(lit_s), max(dark_s)
    if lit_min < SEPARATION_FACTOR * dark_max or lit_min - dark_max < SEPARATION_SIGMA:
        reasons.append("lit and dark scores not separated")
    threshold = (lit_min + dark_max) / 2.0
    dark_limit = min(DARK_FACTOR * max(dark_max, DARK_FLOOR), threshold)
    evs = [f.ev for f in lit + dark if f.ev is not None]
    amb = [f.ambient for f in lit + dark]
    ctl.update({
        "passed": not reasons,
        "reasons": reasons,
        **excluded,
        "lit_frames": len(lit),
        "dark_frames": len(dark),
        "lit_min": round(lit_min, 3),
        "dark_max": round(dark_max, 3),
        "threshold": round(threshold, 3),
        "dark_limit": round(dark_limit, 3),
        "ev_range": [min(evs), max(evs)] if evs else None,
        "ambient_range": [min(amb), max(amb)],
        "crop_size": [cw, ch],
        "frames": [{"utc": f.utc, "sha256": f.sha256, "state": s} for s, fs in (("lit", lit), ("dark", dark)) for f in fs],
        "utc_first": min(f.utc for f in lit + dark if f.utc),
        "utc_last": max(f.utc for f in lit + dark if f.utc),
    })
    return write_control(control_id, ctl)


def write_control(control_id, ctl):
    ctl = dict(ctl, control=control_id)
    control_path(control_id).write_text(json.dumps(ctl), encoding="utf-8")
    return public(ctl)


def public(ctl):
    """What may leave the bench-cam home: counts, scores, timestamps."""
    keys = ("control", "passed", "reasons", "lit_frames", "dark_frames", "lit_unsettled", "dark_unsettled", "lit_min", "dark_max", "threshold",
            "dark_limit", "ev_range", "ambient_range", "utc_first", "utc_last")
    return {k: ctl[k] for k in keys if k in ctl}


def load_control(control_id):
    try:
        ctl = json.loads(control_path(control_id).read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise ReaderError(f"control {control_id} not found") from None
    if not ctl.get("passed"):
        raise ReaderError(f"control {control_id} did not pass")
    return ctl


# ---------------------------------------------------------- classification --
def frame_verdict(ctl, score, reasons):
    if reasons:
        return "invalid"
    if score >= ctl["threshold"]:
        return "lit"
    if score <= ctl["dark_limit"]:
        return "dark"
    return "indeterminate"


def classify_frame(ctl, path, regs=None):
    f = Frame(path, regs or regions())
    reasons = []
    if not f.settled or f.ev is None:
        reasons.append("capture")
    if [f.cw, f.ch] != ctl["crop_size"]:
        reasons.append("registration")
    else:
        lo, hi = ctl["ev_range"]
        if f.ev is not None and not (lo - EXPOSURE_EV <= f.ev <= hi + EXPOSURE_EV):
            reasons.append("exposure")
        alo, ahi = ctl["ambient_range"]
        if not (alo * (1 - AMBIENT_FRACTION) <= f.ambient <= ahi * (1 + AMBIENT_FRACTION)):
            reasons.append("ambient")
        c, dx, dy = register(f, ctl)
        if c < REGISTRATION_NCC:
            reasons.append("registration")
    s = 0.0
    if "registration" not in reasons:
        s = score(f, ctl["position"][0] + dx, ctl["position"][1] + dy)
    return {"utc": f.utc, "verdict": frame_verdict(ctl, s, reasons), "score": round(s, 3), "reasons": reasons}


def classify(control_id, start, end, paths):
    ctl = load_control(control_id)
    regs = regions()
    ws = parse_utc(start) - dt.timedelta(seconds=WINDOW_PAD_S)
    we = parse_utc(end) + dt.timedelta(seconds=WINDOW_PAD_S)
    per, outside = [], 0
    for p in paths:
        v = classify_frame(ctl, p, regs)
        t = parse_utc(v["utc"]) if v["utc"] else None
        if t is None or not (ws <= t <= we):
            outside += 1
            continue
        per.append((t, v))
    per.sort(key=lambda tv: tv[0])
    counts = {k: 0 for k in VERDICTS}
    for _, v in per:
        counts[v["verdict"]] += 1
    reasons = []
    for _, v in per:
        if v["verdict"] == "invalid":
            reasons.append(f"{v['utc']} invalid: {','.join(v['reasons'])}")
        elif v["verdict"] == "indeterminate":
            reasons.append(f"{v['utc']} indeterminate")
    times = [ws] + [t for t, _ in per] + [we]
    if not per:
        reasons.append("no frames in the window")
    for a, b in zip(times, times[1:]):
        if (b - a).total_seconds() > MAX_GAP_S:
            reasons.append(f"gap {int((b - a).total_seconds())} s before {fmt_utc(b)}")
    lit_utc = [v["utc"] for _, v in per if v["verdict"] == "lit"]
    if lit_utc:
        verdict = "observed lit"
    elif not reasons:
        verdict = "observed dark"
    else:
        verdict = "observer invalid"
    return {
        "control": control_id,
        "window_utc": [fmt_utc(ws), fmt_utc(we)],
        "verdict": verdict,
        "counts": dict(counts, outside_window=outside),
        "first_utc": per[0][1]["utc"] if per else None,
        "last_utc": per[-1][1]["utc"] if per else None,
        "score_max": max((v["score"] for _, v in per), default=None),
        "threshold": ctl["threshold"],
        "lit_utc": lit_utc,
        "reasons": reasons,
        "per_frame": [v for _, v in per],
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("calibrate")
    c.add_argument("--control", required=True)
    c.add_argument("--lit", nargs="+", required=True)
    c.add_argument("--dark", nargs="+", required=True)
    k = sub.add_parser("classify")
    k.add_argument("--control", required=True)
    k.add_argument("--start", required=True, help="driver start, UTC YYYY-MM-DDTHH:MM:SSZ")
    k.add_argument("--end", required=True, help="driver shutdown, UTC")
    k.add_argument("frames", nargs="*")
    a = ap.parse_args(argv)
    if Image is None:
        print("led_read: Pillow is required", file=sys.stderr)
        return 2
    try:
        if a.cmd == "calibrate":
            r = calibrate(a.control, a.lit, a.dark)
            print(json.dumps(r, indent=1))
            return 0 if r.get("passed") else 1
        r = classify(a.control, a.start, a.end, a.frames)
        print(json.dumps(r, indent=1))
        return 0
    except ReaderError as e:
        print(f"led_read: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
