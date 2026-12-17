#!/usr/bin/env python3
"""Fault-injecting stand-in for tput_server.py, to test tput_client.cs only (never a bench tool).

Same protocol as tput_server.py.  Between --drop-at and --drop-at + --gap seconds after the
start (a "pulled link"):
  --fault silence : every stream stops reading and writing, new connections are accepted
                    but not served; after the gap everything resumes (link back);
  --fault reset   : at --drop-at every open stream is reset (RST); new connections during
                    the gap are reset too.
Same lifetime rules as the real server: one bench-facing address, exits after --run-seconds,
counts only.  Prints one JSON line per stream (server view).
"""
import argparse
import json
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, __import__("os").path.dirname(__file__))
import tput_server as base  # noqa: E402

BLOCK = 64 * 1024


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--bind", required=True)
    ap.add_argument("--port", type=int, default=5298)
    ap.add_argument("--run-seconds", type=int, required=True)
    ap.add_argument("--fault", choices=("silence", "reset"), required=True)
    ap.add_argument("--drop-at", type=float, required=True)
    ap.add_argument("--gap", type=float, required=True)
    a = ap.parse_args(argv)
    addr = base.check_bind_address(a.bind)
    t0 = time.monotonic()
    stop_at = t0 + a.run_seconds
    in_gap = lambda: a.drop_at <= time.monotonic() - t0 < a.drop_at + a.gap
    lock = threading.Lock()

    def rst(c):
        try:
            c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            c.close()
        except OSError:
            pass

    def serve(c, idx):
        head, rest = base._read_header(c, time.monotonic() + 5)
        if head is None:
            c.close()
            return
        mode, secs = head
        end = min(time.monotonic() + secs, stop_at)
        total = len(rest) if mode != "down" else 0
        if mode == "echo" and rest:
            c.sendall(rest)
        c.settimeout(0.2)
        zero = bytes(BLOCK)
        reset_done = False
        while time.monotonic() < end:
            if in_gap():
                if a.fault == "reset":
                    rst(c)
                    reset_done = True
                    break
                time.sleep(0.05)                    # silence: neither read nor write
                continue
            try:
                if mode == "up":
                    d = c.recv(BLOCK)
                    if not d:
                        break
                    total += len(d)
                elif mode == "down":
                    total += c.send(zero)
                else:
                    d = c.recv(4096)
                    if not d:
                        break
                    c.sendall(d)
                    total += len(d)
            except socket.timeout:
                continue
            except OSError:
                break
        if not reset_done:
            c.close()
        with lock:
            print(json.dumps({"stream": idx, "mode": mode, "bytes": total, "reset": reset_done}), flush=True)

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((addr, a.port))
    srv.listen(16)
    srv.settimeout(0.5)
    n = 0
    while time.monotonic() < stop_at:
        try:
            c, _p = srv.accept()
            del _p
        except socket.timeout:
            continue
        n += 1
        if in_gap() and a.fault == "reset":
            rst(c)
            continue
        if in_gap():                                 # silence: hold it until the gap ends
            def held(c=c, i=n):
                while in_gap():
                    time.sleep(0.05)
                serve(c, i)
            threading.Thread(target=held, daemon=True).start()
            continue
        threading.Thread(target=serve, args=(c, n), daemon=True).start()
    srv.close()
    time.sleep(1)
    print(json.dumps({"event": "done", "streams": n}), flush=True)


if __name__ == "__main__":
    main()
