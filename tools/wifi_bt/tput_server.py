#!/usr/bin/env python3
"""Wi-Fi throughput / latency counterpart for one bench run (WIFI-DONE-PLAN D3/D4, sheet T1).

Runs on the Mac for ONE run only, then exits: it listens on the given bench-facing address
(never a wildcard), accepts at most --max-conn connections, and stops after --run-seconds
whatever happens.  Output is counts and rates only (JSON lines on stdout); no peer address,
name or payload is printed or stored.

Protocol (one TCP connection per stream, header line first, ASCII):
    TPUT1 up <seconds>\\n     client sends, server sinks and measures received bytes
    TPUT1 down <seconds>\\n   server sends zero-filled blocks, measures bytes handed to TCP
    TPUT1 echo <seconds>\\n   server echoes every byte back (client measures RTT)
<seconds> is clamped to 1..120.  The server closes the stream when <seconds> have passed.

A plain `nc` is a valid client (the macOS reference on the J313):
    { echo "TPUT1 up 30"; cat /dev/zero; } | nc <server> <port>
    echo "TPUT1 down 30" | nc <server> <port> > /dev/null

"down" counts bytes accepted by the kernel; with TCP back-pressure that exceeds the bytes the
client received by at most the socket buffers (a few MiB), i.e. under 1 % of a 30 s run at
>= 10 Mbit/s; the guest client reports its own received count as well.
"""
import argparse
import ipaddress
import json
import re
import selectors
import socket
import sys
import threading
import time

BLOCK = 256 * 1024
re_ifname = re.compile(r"^[A-Za-z][A-Za-z0-9_.-]{0,15}$")
MAX_SECONDS = 120
HEADER_MAX = 64


def _emit(obj, out):
    out.write(json.dumps(obj, sort_keys=True) + "\n")
    out.flush()


def parse_header(line):
    """b'TPUT1 up 30' -> ('up', 30); None if malformed."""
    try:
        parts = line.decode("ascii").strip().split()
    except UnicodeDecodeError:
        return None
    if len(parts) != 3 or parts[0] != "TPUT1" or parts[1] not in ("up", "down", "echo"):
        return None
    try:
        secs = int(parts[2])
    except ValueError:
        return None
    return parts[1], max(1, min(MAX_SECONDS, secs))


def address_of_interface(ifname, runner=None):
    """The first IPv4 address of a local interface, read from `ifconfig <ifname>` (macOS and
    BSD print 'inet a.b.c.d ...'); never printed or stored.  ValueError when there is none."""
    import subprocess
    if not re_ifname.match(ifname or ""):
        raise ValueError("bad interface name")
    out = (runner or (lambda a: subprocess.run(a, capture_output=True, text=True, timeout=5).stdout))(
        ["/sbin/ifconfig", ifname])
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] == "inet":
            return check_bind_address(parts[1])
    raise ValueError("no IPv4 address on that interface")


def check_bind_address(addr):
    """Refuse wildcard and non-IP binds: the server must face one interface only."""
    ip = ipaddress.ip_address(addr)          # raises ValueError for names
    if ip.is_unspecified:
        raise ValueError("wildcard bind refused")
    return str(ip)


def _read_header(conn, deadline):
    buf = b""
    while b"\n" not in buf:
        conn.settimeout(max(0.1, deadline - time.monotonic()))
        chunk = conn.recv(HEADER_MAX - len(buf))
        if not chunk:
            return None, b""
        buf += chunk
        if len(buf) >= HEADER_MAX and b"\n" not in buf:
            return None, b""
    line, rest = buf.split(b"\n", 1)
    return parse_header(line), rest


def serve_stream(conn, idx, stop_at, out):
    """One stream; emits per-second and summary records."""
    head, rest = _read_header(conn, min(stop_at, time.monotonic() + 5))
    if head is None:
        _emit({"stream": idx, "error": "bad header"}, out)
        return
    mode, secs = head
    t0 = time.monotonic()
    end = min(t0 + secs, stop_at)
    per_sec = []
    cur, total, next_mark = 0, 0, t0 + 1.0
    if mode == "up":
        cur = total = len(rest)
    elif mode == "echo" and rest:               # bytes that came in the header's segment
        conn.sendall(rest)
        cur = total = len(rest)
    zero = bytes(BLOCK)
    conn.settimeout(0.2)
    while True:
        now = time.monotonic()
        while now >= next_mark and len(per_sec) < secs:
            per_sec.append(cur)
            cur = 0
            next_mark += 1.0
        if now >= end:
            break
        try:
            if mode == "up":
                n = len(conn.recv(BLOCK))
                if n == 0:
                    break
            elif mode == "down":
                n = conn.send(zero)
            else:
                data = conn.recv(4096)
                if not data:
                    break
                conn.sendall(data)
                n = len(data)
        except socket.timeout:
            continue
        except OSError:
            break
        cur += n
        total += n
    elapsed = max(1e-6, min(time.monotonic(), end) - t0)
    if cur and len(per_sec) < secs:
        per_sec.append(cur)
    _emit({"stream": idx, "mode": mode, "seconds": round(elapsed, 3), "bytes": total,
           "mbit_s": round(total * 8 / elapsed / 1e6, 3),
           "per_sec_mbit": [round(b * 8 / 1e6, 3) for b in per_sec]}, out)


def run(bind, port, run_seconds, max_conn, out=sys.stdout, ready=None):
    addr = check_bind_address(bind)
    fam = socket.AF_INET6 if ":" in addr else socket.AF_INET
    srv = socket.socket(fam, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((addr, port))
    srv.listen(max_conn)
    stop_at = time.monotonic() + run_seconds
    _emit({"event": "listening", "port": srv.getsockname()[1], "run_seconds": run_seconds,
           "max_conn": max_conn}, out)
    if ready is not None:
        ready(srv.getsockname()[1])
    sel = selectors.DefaultSelector()
    sel.register(srv, selectors.EVENT_READ)
    threads, accepted = [], 0
    try:
        while accepted < max_conn and time.monotonic() < stop_at:
            if not sel.select(timeout=min(0.5, max(0.0, stop_at - time.monotonic()))):
                continue
            conn, _peer = srv.accept()          # the peer address is never printed or kept
            del _peer
            accepted += 1
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            t = threading.Thread(target=lambda c=conn, i=accepted: (serve_stream(c, i, stop_at, out), c.close()),
                                 daemon=True)
            t.start()
            threads.append(t)
    finally:
        sel.close()
        srv.close()                             # stop listening before the streams end
    for t in threads:
        t.join(max(0.0, stop_at - time.monotonic()) + 2)
    _emit({"event": "done", "streams": accepted}, out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--bind", help="bench-facing IP address of this Mac (no wildcard)")
    g.add_argument("--bind-if", help="bench-facing interface (e.g. en0): its own IPv4 address, resolved now, never printed")
    ap.add_argument("--port", type=int, default=5299)
    ap.add_argument("--run-seconds", type=int, required=True, help="the server exits after this (<= 1800: one sheet batch)")
    ap.add_argument("--max-conn", type=int, default=2)
    a = ap.parse_args(argv)
    if not 1 <= a.run_seconds <= 1800 or not 1 <= a.max_conn <= 32:
        ap.error("run-seconds 1..1800, max-conn 1..32")
    addr = a.bind if a.bind else address_of_interface(a.bind_if)
    run(addr, a.port, a.run_seconds, a.max_conn)


if __name__ == "__main__":
    main()
