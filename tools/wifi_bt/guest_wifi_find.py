#!/usr/bin/env python3
"""Find the J313 guest on the Wi-Fi LAN for SSH without a cable (sheet CABLE-FREE §2).

The guest's Wi-Fi address comes from the router's DHCP and may change, and no address may be
written into a tracked file, receipt, log or printout.  This tool resolves it from the guest's
private Wi-Fi MAC (the 0600 host file of wlan_mac_stage.py, never printed):

  find  --iface en0 [--user U] [--target FILE]
        a bounded sweep of the interface's IPv4 subnet (one UDP datagram per host to port 9,
        which makes the Mac resolve ARP; at most 1022 hosts), then the neighbour table
        (`arp -an`) is searched for the MAC.  The SSH target "user@address" is written into
        FILE (0600, directory 0700; default ~/.config/agx-bench/guest-wifi-target), refused
        inside any git work tree.  Prints GUEST_WIFI_FOUND or GUEST_WIFI_NOT_FOUND only.
  check [--target FILE] [--port 22] [--timeout 2]
        no sweep: is the previously written target still the guest and does it answer?  The
        neighbour entry for the address must still carry the MAC (when the table has one) and
        a TCP connection to the SSH port must open.  Prints GUEST_WIFI_ALIVE or GUEST_WIFI_GONE
        (for the bench's minute loop).

Exit codes: 0 found / alive, 1 not found / gone, 2 usage or setup error (message without any
address).
"""
from __future__ import annotations

import argparse
import ipaddress
import os
import re
import socket
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wlan_mac_stage  # noqa: E402  (private MAC file, same redaction class)

DEFAULT_TARGET = Path.home() / ".config/agx-bench/guest-wifi-target"
MAX_HOSTS = 1022                     # /22; a larger subnet is refused (bounded sweep)
re_ifname = re.compile(r"^[A-Za-z][A-Za-z0-9_.-]{0,15}$")
re_arp = re.compile(r"\((\d+\.\d+\.\d+\.\d+)\) at ([0-9a-fA-F:]+) on (\S+)")


class SetupError(Exception):
    """A refusal whose message never contains an address."""


def run_cmd(args, timeout=5):
    return subprocess.run(args, capture_output=True, text=True, timeout=timeout).stdout


def norm_mac(text: str) -> bytes | None:
    """'a:b:c:d:e:f' (macOS drops leading zeros) or 'aa:bb:..' -> 6 bytes; None if not a MAC."""
    parts = text.split(":")
    if len(parts) != 6:
        return None
    try:
        b = bytes(int(p, 16) for p in parts)
    except ValueError:
        return None
    return b if all(len(p) in (1, 2) for p in parts) else None


def iface_network(ifname: str, runner=run_cmd) -> tuple[ipaddress.IPv4Address, ipaddress.IPv4Network]:
    """The interface's own IPv4 address and network from `ifconfig` (netmask in hex)."""
    if not re_ifname.match(ifname or ""):
        raise SetupError("bad interface name")
    out = runner(["/sbin/ifconfig", ifname])
    for line in out.splitlines():
        p = line.split()
        if len(p) >= 4 and p[0] == "inet" and p[2] == "netmask":
            addr = ipaddress.IPv4Address(p[1])
            mask = int(p[3], 16) if p[3].startswith("0x") else int(ipaddress.IPv4Address(p[3]))
            prefix = bin(mask).count("1")
            net = ipaddress.IPv4Network(f"{addr}/{prefix}", strict=False)
            return addr, net
    raise SetupError("no IPv4 address on that interface")


def sweep_hosts(own: ipaddress.IPv4Address, net: ipaddress.IPv4Network) -> list[str]:
    if net.num_addresses - 2 > MAX_HOSTS:
        raise SetupError("subnet larger than /22: sweep refused")
    return [str(h) for h in net.hosts() if h != own]


def udp_poke(hosts, port=9, sock_factory=None):
    """One UDP datagram per host: the kernel resolves ARP for each; no reply is needed."""
    s = (sock_factory or (lambda: socket.socket(socket.AF_INET, socket.SOCK_DGRAM)))()
    try:
        s.setblocking(False)
        for h in hosts:
            try:
                s.sendto(b"\0", (h, port))
            except OSError:
                pass                     # unreachable / no buffer: ARP may still be pending
    finally:
        s.close()


def neighbours(runner=run_cmd, ifname: str | None = None) -> dict[str, bytes]:
    """address -> MAC from `arp -an` (incomplete entries skipped)."""
    out = runner(["/usr/sbin/arp", "-an"])
    table = {}
    for line in out.splitlines():
        m = re_arp.search(line)
        if not m or (ifname and m.group(3) != ifname):
            continue
        mac = norm_mac(m.group(2))
        if mac:
            table[m.group(1)] = mac
    return table


def inside_git_tree(path: Path) -> bool:
    p = path.resolve().parent
    for d in [p, *p.parents]:
        if (d / ".git").exists():
            return True
    return False


def write_target(path: Path, text: str):
    if inside_git_tree(path):
        raise SetupError("target file inside a git work tree: refused")
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(text + "\n")
    os.chmod(path, 0o600)


def ssh_user(arg_user: str | None, env=os.environ) -> str:
    if arg_user:
        user = arg_user
    else:
        t = env.get("AGX_GUEST_SSH", "")
        user = t.split("@", 1)[0] if "@" in t else ""
    if not re.match(r"^[A-Za-z0-9._-]{1,64}$", user or ""):
        raise SetupError("no SSH user (pass --user or set AGX_GUEST_SSH as user@host)")
    return user


def find(ifname, user, target: Path, mac: bytes, runner=run_cmd, poke=udp_poke, settle=1.5) -> bool:
    if inside_git_tree(target):
        raise SetupError("target file inside a git work tree: refused")
    own, net = iface_network(ifname, runner)
    hosts = sweep_hosts(own, net)
    hit = [a for a, m in neighbours(runner, ifname).items() if m == mac]
    if not hit:
        poke(hosts)
        time.sleep(settle)
        hit = [a for a, m in neighbours(runner, ifname).items() if m == mac]
    hit = [a for a in hit if ipaddress.IPv4Address(a) in net]
    if len(hit) != 1:                   # none, or ambiguous: never guess
        return False
    write_target(target, f"{user}@{hit[0]}")
    return True


def read_target(target: Path) -> tuple[str, str]:
    try:
        text = target.read_text().strip()
    except OSError:
        raise SetupError("no target file (run find first)")
    user, _, addr = text.partition("@")
    try:
        ipaddress.IPv4Address(addr)
    except ValueError:
        raise SetupError("target file malformed")
    return user, addr


def check(target: Path, mac: bytes | None, port=22, timeout=2.0, runner=run_cmd, connect=None) -> bool:
    _, addr = read_target(target)
    if mac is not None:
        table = neighbours(runner)
        if addr in table and table[addr] != mac:
            return False                 # the address now belongs to another device
    try:
        c = (connect or socket.create_connection)((addr, port), timeout)
        c.close()
        return True
    except OSError:
        return False


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    f = sub.add_parser("find")
    f.add_argument("--iface", required=True)
    f.add_argument("--user")
    f.add_argument("--target", default=str(DEFAULT_TARGET))
    c = sub.add_parser("check")
    c.add_argument("--target", default=str(DEFAULT_TARGET))
    c.add_argument("--port", type=int, default=22)
    c.add_argument("--timeout", type=float, default=2.0)
    a = ap.parse_args(argv)
    try:
        if a.cmd == "find":
            try:
                mac = wlan_mac_stage.load()
            except SystemExit:
                raise SetupError("no private MAC file on this host")
            ok = find(a.iface, ssh_user(a.user), Path(a.target).expanduser(), mac)
            print("GUEST_WIFI_FOUND" if ok else "GUEST_WIFI_NOT_FOUND")
            return 0 if ok else 1
        try:
            mac = wlan_mac_stage.load()
        except SystemExit:
            mac = None                   # still answer the port question
        ok = check(Path(a.target).expanduser(), mac, a.port, a.timeout)
        print("GUEST_WIFI_ALIVE" if ok else "GUEST_WIFI_GONE")
        return 0 if ok else 1
    except SetupError as e:
        print(f"GUEST_WIFI_ERROR {e}")
        return 2


if __name__ == "__main__":
    sys.exit(main())
