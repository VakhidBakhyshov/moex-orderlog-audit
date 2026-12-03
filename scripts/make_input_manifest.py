#!/usr/bin/env python3
"""Emit a completeness manifest for a trusted complete MOEX OrderLog input."""
import argparse
import hashlib
from pathlib import Path
import sys

HEADER = b"NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE"


def emit(stream):
    digest = hashlib.sha256()
    rows = 0
    for line_no, raw in enumerate(stream, start=1):
        digest.update(raw)
        line = raw.removesuffix(b"\n").removesuffix(b"\r")
        if line_no == 1:
            line = line.removeprefix(b"\xef\xbb\xbf")
        if line and not line.startswith(b"#") and line != HEADER:
            rows += 1
    print(f"sha256={digest.hexdigest()}\ndata_rows={rows}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", help="trusted complete file, or - for stdin")
    args = parser.parse_args()
    if args.input == "-":
        emit(sys.stdin.buffer)
    else:
        with Path(args.input).open("rb") as source:
            emit(source)
