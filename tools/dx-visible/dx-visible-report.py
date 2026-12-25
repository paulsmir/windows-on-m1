#!/usr/bin/env python3
"""Prints one line per case of a dx-visible.txt and compares it with an expectation file.

usage: dx-visible-report.py dx-visible.txt [expected.txt]
expected.txt: "<case> <VERDICT>" or "<arch>/<case> <VERDICT>", several verdicts joined by "|"; "#" starts a comment.
The exit code is that of the suite itself; an expected failure is still a failure.
"""
import re
import sys

LINE = re.compile(r"^DXV RESULT (\S+) (\S+) (PASS|INVISIBLE|REFUSED|CRASH|NOT_PROVABLE|NOT_RUN|WRONG)\b(.*)$")


def parse(text):
    rows = [m.groups() for m in map(LINE.match, text.splitlines()) if m]
    summary = re.search(r"^DXV SUMMARY .*\bexit=(\d+)$", text, re.M)
    refused = re.search(r"^DXV REFUSED_TO_RUN (\S+)$", text, re.M)
    ended = re.search(r"^DXV END$", text, re.M) is not None
    return rows, int(summary[1]) if summary else None, refused[1] if refused else None, ended


def expectations(text):
    table = {}
    for line in text.splitlines():
        fields = line.split("#")[0].split()
        if len(fields) >= 2:
            table[fields[0]] = fields[1].split("|")
    return table


def report(text, expected):
    rows, code, refused, ended = parse(text)
    out = []
    differ = 0
    for arch, case, verdict, rest in rows:
        want = expected.get(f"{arch}/{case}", expected.get(case))
        mark = ""
        if want and verdict not in want:
            mark = "  <-- expected " + "|".join(want)
            differ += 1
        fields = dict(re.findall(r"(\S+?)=(\S+)", rest))
        out.append(f"{arch:5} {case:32} {verdict:12} {fields.get('hr', '-'):10} {fields.get('reason', '-')}{mark}")
    skipped = re.findall(r"^DXV SKIPPED (\S+) (\S+)", text, re.M)
    out += [f"{arch:5} {case:32} SKIPPED      excluded by the caller" for arch, case in skipped]
    void = re.findall(r"^DXV (CONTROL_FAIL .*|VOID .*)$", text, re.M)
    if any(v.startswith("VOID") for v in void):
        return out + void, 2
    if refused:
        out.append(f"NOT STARTED: {refused}")
        return out, 2
    if not ended or code is None or not rows:
        out.append("INCOMPLETE: no summary, the run was cut")
        return out, 4
    if skipped:
        out.append(f"skipped {len(skipped)}: this is not the whole set")
    out.append(f"cases {len(rows)}, different from the expectation {differ}, suite exit code {code}")
    return out, code


def main(argv):
    with open(argv[1], encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    expected = {}
    if len(argv) > 2:
        with open(argv[2], encoding="utf-8") as handle:
            expected = expectations(handle.read())
    lines, code = report(text, expected)
    print("\n".join(lines))
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv))
