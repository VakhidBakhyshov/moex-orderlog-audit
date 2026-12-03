"""Regression cases for auditing both execution legs in a full OrderLog."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "verify_trades.py"
HEADER = ("line,no,seccode,time_ns,order_no,side,action,price_ticks,volume,trade_no,"
          "trade_price_ticks,outcome,flags,applied_volume,reason,raw").split(",")
META = {code: {"date": "2014-09-02", "board": "TQBR", "price_step": step, "volume_unit": "shares"}
        for code, step in (("SBER", "0.01"), ("LKOH", "0.10"))}


def leg(code, trade, side, volume=10, trade_px=1000, outcome="pass", applied=10):
    return {"seccode": code, "trade_no": trade, "side": side, "volume": volume,
            "trade_price_ticks": trade_px, "order_no": 5 if side == "B" else 7,
            "action": 2, "outcome": outcome, "applied_volume": applied}


def report(folder, rows, meta=META):
    counts = {"parsed": 0, "parse_errors": 0}
    with (folder / "events.csv").open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=HEADER)
        writer.writeheader()
        for i, row in enumerate(rows, start=1):
            writer.writerow({**row, "line": i + 1, "no": 10*i})
            counts["parse_errors" if row["outcome"] == "parse_error" else "parsed"] += 1
    quality = {"schema_version": 1, "source": "fixture", "metadata": meta, **counts}
    (folder / "quality_report.json").write_text(json.dumps(quality))


def run(folder, code, *extra):
    result = subprocess.run([sys.executable, SCRIPT, folder, *extra], capture_output=True)
    assert result.returncode == code, (result.args, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout)


with tempfile.TemporaryDirectory() as work:
    folder = Path(work)
    # Interleaved instruments use different price grids and reuse the trade number.
    # A repaired or quarantined book leg still reports the source trade volume.
    good = [leg("SBER", 4, "B", 15, outcome="repair", applied=3), leg("LKOH", 4, "B", 7),
            leg("LKOH", 4, "S", 7), leg("SBER", 4, "S", 15, outcome="quarantine", applied=0)]
    report(folder, good)
    result = run(folder, 0)
    assert result["status"] == "PASS" and result["matched_trades"] == 2
    assert result["matched_source_volume_by_instrument"] == {"SBER": 15, "LKOH": 7}
    assert result["execution_outcomes"] == {"pass": 2, "repair": 1, "quarantine": 1}
    assert run(folder, 2, "--date", "2014-09-01")["status"] == "ERROR"
    assert run(folder, 2, "--board", "OTHER")["status"] == "ERROR"

    # Original stress regression: TRADENO=4242 records 3 at 100 and 8 at 104.
    report(folder, [leg("SBER", 4242, "B", 3, 10000), leg("SBER", 4242, "S", 8, 10400)])
    result = run(folder, 1)
    assert result["failed_trades"] == 1 and result["status"] == "FAIL"
    assert result["issues_by_trade"] == {"price_mismatch": 1, "volume_mismatch": 1}
    e = result["examples"][0]
    assert [r["no"] for r in e["legs"]] == [10, 20]
    assert [r["line"] for r in e["legs"]] == [2, 3]

    rows = [leg("SBER", 1, "B"), leg("LKOH", 1, "S"), leg("SBER", 2, "B"),
            leg("SBER", 2, "B"), leg("SBER", 3, "S"), leg("SBER", 3, "B"),
            leg("SBER", 3, "S"), leg("SBER", 4, "B", 0), leg("SBER", 4, "S", 0)]
    report(folder, rows)
    result = run(folder, 1, "--max-examples", "1")
    assert result["failed_trades"] == 5 and len(result["examples"]) == 1
    assert result["issues_by_trade"] == {
        "missing_buy": 1, "missing_sell": 2, "duplicate_buy": 1, "duplicate_sell": 1,
        "extra_legs": 1, "nonpositive_volume": 1,
    }
    report(folder, good + [{"outcome": "parse_error", "reason": "invalid_tradeprice"}])
    result = run(folder, 1)
    assert result["matched_trades"] == 2 and result["failed_trades"] == 0
    assert result["parse_error_examples"] == [{"line": 6, "reason": "invalid_tradeprice"}]

    report(folder, good, {})
    assert run(folder, 2)["status"] == "ERROR"
    assert run(folder, 0, "--date", "2014-09-02", "--board", "TQBR")["matched_trades"] == 2
    with (folder / "events.csv").open("rb+") as f:
        f.truncate(len(f.readline()))  # valid header, but all four events disappeared
    assert run(folder, 2, "--date", "2014-09-02", "--board", "TQBR")["status"] == "ERROR"

    report(folder, [])
    assert run(folder, 0)["distinct_trades"] == 0
print("Trade audit regression cases passed.")
