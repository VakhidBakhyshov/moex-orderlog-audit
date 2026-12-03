#!/usr/bin/env python3
"""Audit both execution legs in one full, two-sided MOEX equity OrderLog report."""
import argparse
from collections import Counter
import csv
from datetime import date
import json
from pathlib import Path
import sqlite3
import sys
import tempfile


TRADE_FIELDS = ("seccode", "trade_no", "line", "no", "order_no", "side", "volume",
                "trade_price_ticks")
OUTCOMES = {"pass", "repair", "quarantine", "reject"}


def session(quality, trade_date, board):
    metadata = quality["metadata"]
    if not isinstance(metadata, dict):
        raise ValueError("invalid instrument metadata")
    if metadata:
        scopes = {(info["date"], info["board"]) for info in metadata.values()}
        if len(scopes) != 1:
            raise ValueError("one full date and board required per report")
        actual_date, actual_board = scopes.pop()
        if trade_date is not None and trade_date != actual_date:
            raise ValueError("--date disagrees with report metadata")
        if board is not None and board != actual_board:
            raise ValueError("--board disagrees with report metadata")
        trade_date, board = actual_date, actual_board
    if not trade_date or not board:
        raise ValueError("report has no instrument metadata: supply --date and --board")
    if date.fromisoformat(trade_date).isoformat() != trade_date:
        raise ValueError("expected date in YYYY-MM-DD format")
    return trade_date, board


def read_legs(path, quality, stats, errors, max_examples):
    csv.field_size_limit(sys.maxsize)
    with path.open(newline="", encoding="utf-8") as stream:
        reader = csv.reader(stream, strict=True)
        header = next(reader, [])
        required = (*TRADE_FIELDS, "action", "outcome", "reason")
        if len(set(header)) != len(header) or not set(required).issubset(header):
            raise ValueError("invalid events.csv header")
        fields = {key: header.index(key) for key in required}
        previous = 0
        for row in reader:
            if len(row) != len(header):
                raise ValueError(f"events.csv record {reader.line_num}: unexpected column count")
            line = int(row[fields["line"]])
            if line <= previous:
                raise ValueError(f"events.csv: non-increasing source line {line}")
            previous = line
            outcome = row[fields["outcome"]]
            if outcome == "parse_error":
                stats["parse_errors"] += 1
                if len(errors) < max_examples:
                    errors.append({"line": line, "reason": row[fields["reason"]]})
                continue
            code = row[fields["seccode"]]
            if not code or (quality["metadata"] and code not in quality["metadata"]):
                raise ValueError(f"source line {line}: unknown instrument")
            action = row[fields["action"]]
            if action not in ("0", "1", "2") or outcome not in OUTCOMES:
                raise ValueError(f"source line {line}: invalid action or outcome")
            stats["parsed"] += 1
            if action == "2":
                trade_no, no, order_no, price = (
                    int(row[fields[k]]) for k in ("trade_no", "no", "order_no", "trade_price_ticks")
                )
                side = row[fields["side"]]
                if min(trade_no, no, order_no, price) <= 0 or side not in ("B", "S"):
                    raise ValueError(f"source line {line}: invalid execution fields")
                stats["execution_outcomes"][outcome] += 1
                yield code, trade_no, line, no, order_no, side, int(row[fields["volume"]]), price


def audit(run_dir, trade_date=None, board=None, max_examples=20):
    quality = json.loads((run_dir / "quality_report.json").read_text(encoding="utf-8"))
    if quality["schema_version"] != 1:
        raise ValueError("unsupported report schema")
    trade_date, board = session(quality, trade_date, board)
    stats = {"parsed": 0, "parse_errors": 0, "execution_outcomes": Counter()}
    issues, diagnostics, parse_examples = Counter(), [], []
    paired_volume = Counter()
    trades = failed = 0
    with tempfile.TemporaryDirectory(prefix="olv-trades-") as work:
        db = sqlite3.connect(Path(work) / "legs.db")
        try:
            db.execute("""
                CREATE TABLE legs(
                    seccode TEXT, trade_no INTEGER, line INTEGER, no INTEGER, order_no INTEGER,
                    side TEXT, volume INTEGER, trade_price_ticks INTEGER,
                    PRIMARY KEY (seccode, trade_no, line)
                ) WITHOUT ROWID
            """)
            with db:
                db.executemany("INSERT INTO legs VALUES (?,?,?,?,?,?,?,?)", read_legs(
                    run_dir / "events.csv", quality, stats, parse_examples, max_examples))
            groups = db.execute("""
                SELECT seccode, trade_no, COUNT(*), SUM(side='B'), MIN(volume), MAX(volume),
                       MIN(trade_price_ticks), MAX(trade_price_ticks)
                FROM legs GROUP BY seccode, trade_no ORDER BY seccode, trade_no
            """)
            for code, trade_no, count, buys, min_vol, max_vol, min_px, max_px in groups:
                trades += 1
                reasons = []
                for n, label in ((buys, "buy"), (count - buys, "sell")):
                    if n == 0:
                        reasons.append("missing_" + label)
                    elif n > 1:
                        reasons.append("duplicate_" + label)
                if count > 2:
                    reasons.append("extra_legs")
                if min_vol <= 0:
                    reasons.append("nonpositive_volume")
                if min_vol != max_vol:
                    reasons.append("volume_mismatch")
                if min_px != max_px:
                    reasons.append("price_mismatch")
                if not reasons:
                    paired_volume[code] += min_vol
                    continue
                failed += 1
                issues.update(reasons)
                if len(diagnostics) < max_examples:
                    rows = db.execute("""
                        SELECT seccode, trade_no, line, no, order_no, side, volume,
                               trade_price_ticks
                        FROM legs WHERE seccode=? AND trade_no=? ORDER BY line LIMIT 6
                    """, (code, trade_no))
                    diagnostics.append({
                        "seccode": code, "trade_no": trade_no, "leg_count": count,
                        "reasons": reasons, "legs": [dict(zip(TRADE_FIELDS, row)) for row in rows],
                    })
        finally:
            db.close()
    if stats["parsed"] != quality["parsed"] or stats["parse_errors"] != quality["parse_errors"]:
        raise ValueError("events.csv row counts disagree with quality_report.json")
    status = "FAIL" if failed or stats["parse_errors"] else "PASS"
    return {"schema_version": 1, "status": status, "trade_date": trade_date, "board": board,
            "source": quality["source"], **stats,
            "execution_legs": sum(stats["execution_outcomes"].values()),
            "distinct_trades": trades, "matched_trades": trades - failed, "failed_trades": failed,
            "matched_source_volume_by_instrument": paired_volume, "issues_by_trade": issues,
            "examples": diagnostics, "parse_error_examples": parse_examples}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run_dir", type=Path, help="directory of a completed olv report")
    parser.add_argument("--date", help="trading date for a report without dated metadata")
    parser.add_argument("--board", help="trading board for a report without instrument metadata")
    parser.add_argument("--max-examples", type=int, default=20, help="limit for failure samples")
    args = parser.parse_args()
    if args.max_examples < 0:
        parser.error("--max-examples must be nonnegative")
    try:
        result = audit(args.run_dir, args.date, args.board, args.max_examples)
    except (OSError, KeyError, TypeError, ValueError, OverflowError,
            csv.Error, sqlite3.Error) as error:
        print(json.dumps({"schema_version": 1, "status": "ERROR", "error": str(error)}))
        return 2
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
