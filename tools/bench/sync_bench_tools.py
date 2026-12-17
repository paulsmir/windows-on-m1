#!/usr/bin/env python3
"""Keep the tracked copies of the bench run tools in tools/bench/ equal to the run copies, redacted.

The bench runs its tools from an untracked folder (.local/scratchpad-tools-backup, the run copies).  The
tracked copy of each tool listed in MANAGED is the run copy passed through the repository redaction
(scripts/redact_bench_identifiers.py --filter: host serial and home path) and the bench network map
(.local/bench-net.conf, untracked: the guest and builder addresses become <GUEST_ADDR> / <BUILDER_ADDR>; the account
name inside guest Windows paths and in the guest SSH login becomes <GUEST_USER>),
so no machine identifier is committed and a drift between the two cannot pass silently.

  sync_bench_tools.py --write [--run-dir DIR]   regenerate the tracked copies from the run copies
  sync_bench_tools.py --check [--run-dir DIR]   exit 1 when a tracked copy differs from its redacted run copy

Both modes need the untracked bench config; without it --check prints SYNC_SKIPPED and exits 0.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
MANAGED = (
    "gshut-v3.sh",          # clean guest shutdown + the boot's wifi-watch.sh tree (2026-12-16)
    "std-bridge.sh",        # std bridge start with the cwd check (2026-12-16, EXP3177)
    "tracegate.ps1",        # trace-file rule 3: the chain-start guest read
    "tracejudge.py",        # trace-file rule 3: the decision
    "trace_insert.py",      # trace-file rule 3: inserts the gate into a generated chain
    "nextkit3.sh",          # nextkit2 + the trace gate
    "tracetools-cases.sh",  # cases for tracejudge.py and the gshut-v3 watcher stop
    "lld-ensure.sh",        # pinned chainload linker recreated right before a launch (2026-12-17, EXP3191)
    "lld-cases.sh",         # cases for lld-ensure.sh, template v9, the launchers and chainlint rule 11
    "chain-template-v9.sh", # v8 + the lld-ensure HOLD line before the kit run line
    "genchain.py",          # chain generator (v9 allowed)
    "chainlint.py",         # chain static checks (rule 11: lld-ensure)
    "launch-kbd-hr.sh",     # kit launcher (lld-ensure before the BEFORE entry and before chainload.py)
    "hsw_insert2.py",       # report-only host watcher insert (5 kill sites with the v9 lld-ensure line)
)


def net_map(root):
    """(literal, token) pairs from the untracked bench network file."""
    conf = root / ".local" / "bench-net.conf"
    if not conf.is_file():
        return None
    pairs = []
    for line in conf.read_text().splitlines():
        m = re.match(r"^(GUEST_WIRED_ADDR|BUILDER_ADDR)=(\d+\.\d+\.\d+\.\d+)\s*$", line)
        if m:
            pairs.append((m.group(2), "<GUEST_ADDR>" if m.group(1) == "GUEST_WIRED_ADDR" else "<BUILDER_ADDR>"))
    return pairs


def redact(text, pairs):
    out = subprocess.run([sys.executable, str(ROOT / "scripts" / "redact_bench_identifiers.py"), "--filter"],
                         input=text, capture_output=True, text=True, check=True).stdout
    for literal, token in pairs:
        out = re.sub(r"(?<![0-9.])" + re.escape(literal) + r"(?![0-9])", token, out)
    # tools/ must not name the account even inside the guest's own Windows paths (test_repository_hygiene):
    # C:/Users/<name> and C:\\Users\\<name> become <GUEST_USER> in the tracked mirror only
    user = Path.home().name
    out = re.sub(r"(?i)(C:[/\\]+Users[/\\]+)" + re.escape(user) + r"(?![A-Za-z0-9_-])", lambda m: m.group(1) + "<GUEST_USER>", out)
    # the SSH login on the guest is the same account: <name>@<GUEST_ADDR> becomes <GUEST_USER>@<GUEST_ADDR>
    out = re.sub(r"(?<![A-Za-z0-9_.-])" + re.escape(user) + r"@(?=<GUEST_ADDR>)", "<GUEST_USER>@", out)
    return out


def main():
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--write", action="store_true")
    g.add_argument("--check", action="store_true")
    ap.add_argument("--run-dir", default=None)
    a = ap.parse_args()
    bench_root = Path(a.run_dir).resolve().parents[1] if a.run_dir else None
    pairs = net_map(bench_root or Path("/Volumes/pwdev/public_windows"))
    run_dir = Path(a.run_dir) if a.run_dir else Path("/Volumes/pwdev/public_windows/.local/scratchpad-tools-backup")
    if pairs is None or not run_dir.is_dir():
        print("SYNC_SKIPPED no untracked bench config or run-copy folder on this machine")
        return 0
    bad = []
    for name in MANAGED:
        src = run_dir / name
        if not src.is_file():
            bad.append(f"{name}: run copy missing")
            continue
        want = redact(src.read_text(), pairs)
        dst = HERE / name
        if a.write:
            dst.write_text(want)
        elif not dst.is_file() or dst.read_text() != want:
            bad.append(f"{name}: tracked copy differs from the redacted run copy")
    if bad:
        print("SYNC_DRIFT " + "; ".join(bad))
        return 1
    print(f"SYNC_{'WRITTEN' if a.write else 'OK'} {len(MANAGED)} tools")
    return 0


if __name__ == "__main__":
    sys.exit(main())
