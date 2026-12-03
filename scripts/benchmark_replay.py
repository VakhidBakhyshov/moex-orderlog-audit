#!/usr/bin/env python3
"""Measure a complete replay including both CSVs. Requires macOS or Linux."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import time
from statistics import median


def digest(path):
    checksum = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            checksum.update(chunk)
    return checksum.hexdigest()


def trial(args, parent):
    with tempfile.TemporaryDirectory(dir=parent) as scratch:
        dest = Path(scratch) / "report"
        command = [args.olv, args.input, "--instruments", args.instruments, "--out", dest,
                   "--source-id", args.source_id]
        with open(os.devnull, "wb") as silent:
            started = time.monotonic()
            with subprocess.Popen(command, stdout=silent) as proc:
                _, status, usage = os.wait4(proc.pid, 0)
                proc.returncode = os.waitstatus_to_exitcode(status)
                if proc.returncode:
                    raise subprocess.CalledProcessError(proc.returncode, command)
            seconds = time.monotonic() - started
        report = json.loads((dest / "quality_report.json").read_text())
        peak_mib = usage.ru_maxrss / (1024**2 if sys.platform == "darwin" else 1024)
        return ({"seconds": round(seconds, 4), "events_per_second": round(report["parsed"] / seconds),
                 "peak_rss_mib": round(peak_mib, 3)},
                {p.name: digest(p) for p in sorted(dest.iterdir())})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("olv", type=Path)
    parser.add_argument("input", type=Path)
    parser.add_argument("instruments", type=Path)
    parser.add_argument("--source-id", required=True)
    parser.add_argument("--runs", type=int, default=5)
    parser.add_argument("--scratch", type=Path, default=None)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    args.olv = args.olv.resolve()
    runs, expected = [], None
    for _ in range(args.runs):
        result, hashes = trial(args, args.scratch)
        if expected is not None and hashes != expected:
            raise SystemExit("output digest changed between runs")
        expected = hashes
        runs.append(result)
    print(json.dumps({"platform": platform.platform(), "architecture": platform.machine(),
                      "input_sha256": digest(args.input), "runs": runs,
                      "median_events_per_second": median(r["events_per_second"] for r in runs),
                      "max_peak_rss_mib": max(r["peak_rss_mib"] for r in runs),
                      "output_sha256": expected}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
