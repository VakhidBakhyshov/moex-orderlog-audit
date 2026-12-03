#!/usr/bin/env python3
"""Check a CLI report for tests/data/sample_orderlog.csv against a hand-computed ledger."""
import argparse
import csv
import json
import sys
from pathlib import Path


def check(directory):
    # Physical CSV line → outcome, applied quantity, best bid (ticks/size), best ask (ticks/size).
    expected = [
        (3, "pass", 10, "25000", "10", "", ""),
        (4, "pass", 5, "25000", "10", "25010", "5"),
        (5, "pass", 3, "25020", "3", "25010", "5"),
        (6, "pass", 3, "25020", "3", "25010", "2"),
        (7, "pass", 3, "25000", "10", "25010", "2"),
        (8, "repair", 10, "", "", "25010", "2"),
        (9, "quarantine", 0, "", "", "25010", "2"),
        (10, "reject", 0, "", "", "25010", "2"),
        (11, "pass", 2, "", "", "", ""),
        (12, "parse_error", 0, "", "", "", ""),
        (13, "pass", 4, "16000", "4", "", ""),
    ]
    with (directory / "events.csv").open(newline="") as file:
        events = [(int(r["line"]), r["outcome"], int(r["applied_volume"])) for r in csv.DictReader(file)]
    with (directory / "best_quotes.csv").open(newline="") as file:
        quotes = [(int(r["line"]), r["bid_ticks"], r["bid_volume"], r["ask_ticks"], r["ask_volume"])
                  for r in csv.DictReader(file)]
    if events != [r[:3] for r in expected]:
        raise ValueError(f"sample event ledger differs: {events}")
    if quotes != [(r[0], *r[3:]) for r in expected if r[1] != "parse_error"]:
        raise ValueError(f"sample quotes differ: {quotes}")
    quality = json.loads((directory / "quality_report.json").read_text())
    if (quality["lines"], quality["parsed"], quality["parse_errors"]) != (13, 10, 1):
        raise ValueError("sample coverage differs")
    print("Verified 11 source data rows, 10 quotes and all four outcomes.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    try:
        check(parser.parse_args().report)
    except (ValueError, KeyError, OSError) as exc:
        sys.exit(str(exc))
