#!/usr/bin/env python3
"""Does this m1n1 image have what an audio boot needs?  Reads the image, and with --log the boot lines.

EXP3301: both speaker images lacked APPLE_AUDIO_AMP_BUS=1 and the guard refused every release.  The code
of each build flag brings its own texts into the image, so a missing flag shows as a missing text.

  audio_m1n1_preflight.py --level guard|release|headset --standing <standing.macho> [--sha256 H] [--log full.log] IMAGE

guard    speaker guard page, amplifiers cannot be released
release  the same with the code that can release them
headset  headphones only: no guard page, no amplifier bus
--standing  the standing image; each of its "HV: " texts must be in IMAGE too (a lost GPU, Wi-Fi or
            interrupt flag shows there).  "none" skips this, only for images older than the standing one.
Exit 0 = PASS, 1 = REFUSED.  It proves what was compiled in, not that it works.
"""
import argparse
import hashlib
import pathlib
import re
import sys

AMP = "APPLE_AUDIO_AMP_BUS=1 is missing"
# what the launch lines must say: flags, actions
EXPECTED = {"headset": (3, 10), "guard": (7, 11), "release": (7, 11)}


def texts(data):
    """All NUL-terminated printable texts, whole."""
    return {t for t in data.split(b"\0") if t and re.fullmatch(rb"[\t\n\r\x1b\x20-\x7e]+", t)}


def check_image(data, level, standing):
    have = texts(data)
    part = lambda p: any(p in t for t in have)
    bad = []

    def need(ok, why):
        if not ok:
            bad.append(why)

    need(part(b"HV: audio platform flags="), "APPLE_AUDIO_PLATFORM=1 is missing")
    if level == "headset":
        need(not part(b"HV: audio SDZ guard page"), "has the speaker guard page: not the headset image")
        need(not part(b"HV: audio amp bus"), "has the amplifier bus: not the headset image")
    else:
        other = "release" if level == "guard" else "guard"
        need(part(b"HV: audio amp bus ") and b"/arm-io/i2c1" in have, AMP)
        need(part(b"HV: audio SDZ guard page"), "the speaker guard page is missing")
        need(level.encode() in have, "level text '%s' is missing" % level)
        need(other.encode() not in have, "level text '%s' is in the image" % other)
        need(part(b"HV: APGPIO filter installed"), "APGPIO_FILTER=1 is missing")
        need(b"deny" in have and b"count" not in have, "pin filter is not in deny mode (APGPIO_FILTER_DENY=1)")
        need(not part(b"guard soc-wdt"), "APPLE_AUDIO_SDZ_WDT is built in: not for these boots")
    if standing is not None:
        for t in sorted(t for t in texts(standing) if t.startswith(b"HV: ")):
            need(t in have, "text of the standing image is missing: %s" % t.decode("latin1").strip()[:90])
    return bad


def check_log(text, level):
    flags, actions = EXPECTED[level]
    bad = []

    def line(name, key, *wants):
        found = [l for l in text.splitlines() if key in l]
        if not found:
            bad.append("log: no line '%s'" % name)
        for l in found:
            for what, rx in wants:
                if not re.search(rx, l):
                    bad.append("log: %s: %s not as expected: %s" % (name, what, l.strip()[:200]))

    line("audio platform", "HV: audio platform flags=",
         ("flags", r"flags=%d " % flags), ("actions", r"actions=%d " % actions),
         ("failed_mask", r"failed_mask=0x0 "), ("skipped_mask", r"skipped_mask=0x0 "), ("refused", r"refused=0 "),
         # bit 0 of the pin word is the output level: the amplifiers stay in shutdown
         ("SDZ low", r"SDZ\(pin 181\) word 0x[0-9a-f]{8}->0x[0-9a-f]{7}[02468ace]\s*$"))
    if level != "headset":
        line("audio amp bus", "HV: audio amp bus ", ("planned", r"amp bus planned \(failure=0 "))
        line("guard page", "HV: audio SDZ guard page ",
             ("mapped", r"page mapped at "), ("layout and level", r"\(layout 5, %s\)" % level),
             ("platform", r" platform=1 "), ("armed", r" armed=1 "), ("cadence", r" cadence=1 "),
             ("cpus", r" cpus=8 "), ("amp_getter", r" amp_getter=1 "), ("ret", r" ret=0\s*$"))
        line("pin filter", "HV: APGPIO filter installed ", ("deny mode", r" mode=deny "))
    return bad


def main(argv=None):
    p = argparse.ArgumentParser()
    p.add_argument("--level", required=True, choices=sorted(EXPECTED))
    p.add_argument("--standing", help="standing m1n1 image, or 'none'")
    p.add_argument("--sha256", help="expected hash of IMAGE")
    p.add_argument("--log", help="launch log of a boot of this image")
    p.add_argument("image")
    a = p.parse_args(argv)
    bad, digest = [], "unread"
    try:
        data = pathlib.Path(a.image).read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if a.sha256 and a.sha256.lower() != digest:
            bad.append("sha256 is not %s" % a.sha256)
        if not a.standing:
            bad.append("--standing is not given")
        base = None if a.standing in (None, "none") else pathlib.Path(a.standing).read_bytes()
        bad += check_image(data, a.level, base)
        if a.log:
            bad += check_log(pathlib.Path(a.log).read_text(errors="replace"), a.level)
    except OSError as e:
        bad.append("cannot read: %s" % e)
    for why in bad:
        print("  " + why)
    print("%s %s %s" % ("REFUSED" if bad else "PASS", a.level, digest))
    if not bad:
        print("  boot must show flags=%d actions=%d%s" % (
            EXPECTED[a.level] + ("" if a.level == "headset" else " amp_getter=1",)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
