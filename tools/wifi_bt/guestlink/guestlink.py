#!/usr/bin/env python3
"""guestlink: drop-in airssh / airscp that use the wire, and the Wi-Fi while the wire is silent.

Called as `airssh ...` or `airscp ...` (links to this file) it picks the link, sets
AGX_GUEST_VIA=wire|wifi and then *becomes* the real tool of the same name in $GUESTLINK_TOOLS:
same arguments, stdin, stdout, stderr, exit code and pid, so `alarm N; exec` around it still
ends the transfer itself.  For a kit:

    export GUESTLINK_TOOLS=$T; T=<this directory>

`guestlink.py status` prints one line without an address; exit 0 when a link answers, 1 if not.

Rules
  - A link is alive only if its port sends an SSH greeting; an open port that says nothing is not.
  - The link is chosen before the command starts.  A command is never repeated on the other link:
    it may already have acted.  A copy that broke off returns non-zero; the caller may repeat it.
  - Neither link answers, or the wired address is not known: the wire, i.e. what happens today.
  - AGX_GUEST_VIA already set (wire or wifi): respected, nothing is probed.  Use that for a script
    that restarts one of the two adapters.
  - The Wi-Fi address comes from the private target file.  If it is missing or silent,
    guest_wifi_find.py looks it up, at most once per GUESTLINK_FIND_EVERY_S.  The real tools check
    the pinned host key on both links, so a reused address cannot become another machine.
  - No address, user or network name is printed, logged or kept in the state file.

Settings (environment)
  GUESTLINK_TOOLS         directory of the real airssh / airscp (required)
  AGX_GUEST_SSH           wired user@host; else read from ~/.config/agx-bench.env
  GUESTLINK_TIMEOUT_S     2    wait for one greeting
  GUESTLINK_FRESH_S       5    a wire seen alive this recently is not probed again
  GUESTLINK_HOLD_S        30   while on Wi-Fi, look at the wire again after this long
  GUESTLINK_FIND_EVERY_S  60   at most one address search per this long
  GUESTLINK_IFACE         en0  the host's interface for that search
  GUESTLINK_LOG           file that gets one line per change of link (none by default)
  GUESTLINK_STATE, GUESTLINK_WIFI_TARGET, GUESTLINK_FINDER (`none` = no search),
  GUESTLINK_WIRE_PORT, GUESTLINK_WIFI_PORT: defaults below
"""
import os
import socket
import subprocess
import sys
import time
from pathlib import Path

CONF = Path.home() / ".config/agx-bench"
HERE = Path(__file__).resolve().parent


def setting(name, default):
    return os.environ.get(name) or default


def number(name, default):
    try:
        return float(setting(name, default))
    except ValueError:
        return float(default)


STATE = Path(setting("GUESTLINK_STATE", CONF / "guestlink-state"))
TARGET = Path(setting("GUESTLINK_WIFI_TARGET", CONF / "guest-wifi-target"))


def wired_target():
    """user@host of the wire from the environment or the private env file; '' if unknown."""
    value = os.environ.get("AGX_GUEST_SSH", "")
    if not value:
        try:
            for line in (Path.home() / ".config/agx-bench.env").read_text().splitlines():
                key, _, val = line.strip().partition("=")
                if key.split()[-1:] == ["AGX_GUEST_SSH"]:
                    value = val.strip().strip("'\"")
        except OSError:
            pass
    return value if "@" in value else ""


def greets(target, port):
    """True when the SSH server behind user@host sends its greeting in time."""
    host = target.rpartition("@")[2]
    if not host:
        return False
    limit = number("GUESTLINK_TIMEOUT_S", 2)
    try:
        with socket.create_connection((host, int(port)), limit) as s:
            s.settimeout(limit)
            return s.recv(4) == b"SSH-"
    except (OSError, ValueError):
        return False


def wire_ok(wire):
    return greets(wire, setting("GUESTLINK_WIRE_PORT", 22))


def wifi_ok():
    try:
        target = TARGET.read_text().split("\n")[0].strip()
    except OSError:
        return False
    return greets(target, setting("GUESTLINK_WIFI_PORT", 22))


def write(path, text):
    """Best effort: a state file that cannot be written must not stop a command."""
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = path.with_name("%s.%d" % (path.name, os.getpid()))
        tmp.write_text(text)
        os.replace(tmp, path)
    except OSError:
        pass


def read_state():
    """(link, age in seconds) of the last wire probe; ('none', inf) if unusable."""
    try:
        link, stamp = STATE.read_text().split()
        age = time.time() - float(stamp)
    except (OSError, ValueError):
        return "none", float("inf")
    if link not in ("wire", "wifi", "none"):
        return "none", float("inf")
    return link, age if age >= 0 else float("inf")


def record(old, new):
    write(STATE, "%s %d\n" % (new, time.time()))
    log = os.environ.get("GUESTLINK_LOG")
    if log and new != old:
        try:
            with open(log, "a") as f:
                f.write(time.strftime("%Y-%m-%dT%H:%M:%SZ ", time.gmtime()) + "GUESTLINK %s->%s\n" % (old, new))
        except OSError:
            pass


def find_wifi(wire):
    """One bounded address search, unless one ran recently.  Its output is not shown."""
    finder = setting("GUESTLINK_FINDER", HERE.parent / "guest_wifi_find.py")
    stamp = STATE.with_name(STATE.name + "-find")
    try:
        if 0 <= time.time() - stamp.stat().st_mtime < number("GUESTLINK_FIND_EVERY_S", 60):
            return False
    except OSError:
        pass
    if str(finder) == "none" or not Path(finder).is_file():
        return False
    write(stamp, "")
    try:
        r = subprocess.run([sys.executable, str(finder), "find", "--iface", setting("GUESTLINK_IFACE", "en0"),
                            "--user", wire.partition("@")[0], "--target", str(TARGET)],
                           stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=6)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return r.returncode == 0


def choose():
    wire = wired_target()
    if not wire:
        return "wire"
    old, age = read_state()
    if old == "wire" and age < number("GUESTLINK_FRESH_S", 5):
        return "wire"
    if old == "wifi" and age < number("GUESTLINK_HOLD_S", 30) and wifi_ok():
        return "wifi"
    if wire_ok(wire):
        new = "wire"
    elif wifi_ok() or (find_wifi(wire) and wifi_ok()):
        new = "wifi"
    else:
        new = "none"
    record(old, new)
    return "wifi" if new == "wifi" else "wire"


def status():
    wire = wired_target()
    w, f = bool(wire) and wire_ok(wire), wifi_ok()
    print("GUESTLINK wire=%s wifi=%s use=%s" % ("ok" if w else "silent" if wire else "unknown",
                                                "ok" if f else "silent", "wire" if w else "wifi" if f else "none"))
    return 0 if w or f else 1


def main():
    name = os.path.basename(sys.argv[0])
    if name not in ("airssh", "airscp"):
        if sys.argv[1:] == ["status"]:
            return status()
        print(__doc__, file=sys.stderr)
        return 2
    tools = os.environ.get("GUESTLINK_TOOLS", "")
    real = Path(tools) / name
    if not tools or not os.access(real, os.X_OK) or real.resolve() == Path(__file__).resolve():
        print("guestlink: GUESTLINK_TOOLS must name the directory of the real %s" % name, file=sys.stderr)
        return 255
    if os.environ.get("AGX_GUEST_VIA", "") not in ("wire", "wifi"):
        os.environ["AGX_GUEST_VIA"] = choose()
    os.execv(str(real), [str(real)] + sys.argv[1:])


if __name__ == "__main__":
    sys.exit(main())
