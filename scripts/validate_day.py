#!/usr/bin/env python3
"""Publish a full two-sided MOEX OrderLog report after completeness and trade-pair checks."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent


def require_new(path):
    if os.path.lexists(path):
        raise FileExistsError(f"output already exists: {path}")


def validate(args):
    destination = args.out
    require_new(destination)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f".{destination.name}.partial.",
                                     dir=destination.parent) as work:
        report = Path(work) / "report"
        command = [args.olv, args.input, "--instruments", args.instruments,
                   "--manifest", args.manifest, "--out", report]
        if args.source_id is not None:
            command.extend(["--source-id", args.source_id])
        if args.boundaries is not None:
            command.extend(["--boundaries", args.boundaries])
        # Inherit stdin so the native replay can hash and process a pipe in one pass.
        replay = subprocess.run(command, stdout=subprocess.DEVNULL)
        if replay.returncode:
            return 1
        audit = subprocess.run([sys.executable, HERE / "verify_trades.py", report],
                               stdout=subprocess.PIPE)
        if audit.returncode:
            sys.stderr.buffer.write(audit.stdout)
            return 1 if audit.returncode == 1 else 2
        (report / "trade_audit.json").write_bytes(audit.stdout)
        require_new(destination)
        report.rename(destination)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", help="complete OrderLog CSV file, or - for stdin")
    parser.add_argument("--instruments", type=Path, required=True, help="dated instrument mapping")
    parser.add_argument("--manifest", type=Path, required=True, help="trusted SHA-256 and row count")
    parser.add_argument("--out", type=Path, required=True, help="new report directory")
    parser.add_argument("--olv", default=HERE.parent / "build" / "olv", help="path to native olv")
    parser.add_argument("--source-id", help="source identifier for both reports")
    parser.add_argument("--boundaries", type=Path, help="confirmed transaction endpoints CSV")
    try:
        return validate(parser.parse_args())
    except OSError as error:
        print(f"validate_day: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
