"""End-to-end data contract, backwards compatibility and safe publication."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile

command = sys.argv[1:-1]
data = Path(sys.argv[-1])


def run(*args, input_bytes=None, success=True):
    proc = subprocess.run(command + list(map(str, args)), input=input_bytes, capture_output=True)
    assert (proc.returncode == 0) == success, (proc.args, proc.returncode, proc.stderr)
    return proc


def table(path):
    with path.open(newline="") as stream:
        return list(csv.DictReader(stream))


def read_all(path):
    return {f.name: f.read_bytes() for f in path.iterdir()}


def check(directory):
    fixture = data / "sample_orderlog.csv"
    meta = data / "sample_instruments.csv"
    out = directory / "from-file"
    assert b"parsed events: 10, unparsable lines: 1" in run(fixture, "0.01").stdout
    run(fixture, "--instruments", meta, "--out", out, "--source-id", "fixture")
    manual = Path(__file__).resolve().parents[1] / "scripts" / "verify_example.py"
    subprocess.run([sys.executable, manual, out], check=True)
    files = read_all(out)
    assert set(files) == {"events.csv", "best_quotes.csv", "quality_report.json"}
    pipe = directory / "from-stdin"
    run("-", "--instruments", meta, "--out", pipe, "--source-id", "fixture",
        input_bytes=fixture.read_bytes())
    assert files == read_all(pipe)

    events = table(out / "events.csv")
    quotes = table(out / "best_quotes.csv")
    report = json.loads(files["quality_report.json"])
    assert report["lines"] == 13 and report["comments"] == 1 and report["headers"] == 1
    assert len(events) == report["parsed"] + report["parse_errors"] == 11
    assert all(None not in row and None not in row.values() for row in events)
    assert len(quotes) == report["parsed"] == 10
    for code, stats in report["instruments"].items():
        for outcome in ("pass", "repair", "quarantine", "reject"):
            assert stats[outcome] == sum(r["outcome"] == outcome and r["seccode"] == code for r in events)
    assert report["flags"]["crossed_book"] == 2 and report["flags"]["overfill"] == 1
    assert report["metadata"]["SBER"]["price_step"] == "0.01"
    by_no = {r["no"]: r for r in events if r["no"]}
    assert (by_no["6"]["volume"], by_no["6"]["applied_volume"]) == ("12", "10")
    bad = [r for r in events if r["outcome"] == "parse_error"]
    assert len(bad) == 1 and bad[0]["reason"] == "off_grid_price"
    assert bad[0]["line"] == "12" and "160.005" in bad[0]["raw"]
    by_quote = {r["no"]: r for r in quotes}
    assert by_quote["1"]["bid_ticks"] == "25000" and by_quote["1"]["ask_ticks"] == ""
    assert by_quote["6"]["bid_ticks"] == "" and by_quote["6"]["ask_volume"] == "2"
    assert by_quote["7"]["ask_volume"] == by_quote["8"]["ask_volume"] == "2"

    run(fixture, "--out", out, success=False)
    assert files == read_all(out)
    invalid_out = directory / "invalid"
    broken = run(fixture, "--step", "0", "--out", invalid_out, success=False)
    assert broken.stderr and not invalid_out.exists()
    run(fixture, "--step", ".1", "--instruments", meta, success=False)
    raw = b'#header\n\n1,TEST,B,100000000,1,1,100,10,,\n2,TEST,S,100000001,2,1,0,3,,\n3,TEST,S,100000001,2,0,0,3,,\n"abc",wrong\n'
    run("-", "--out", invalid_out, input_bytes=raw)
    items = table(invalid_out / "events.csv")
    market = table(invalid_out / "best_quotes.csv")
    assert len(items) == 4 and len(market) == 3
    assert all(r["ask_ticks"] == "" and r["bid_ticks"] == "10000" for r in market)
    assert all(r["flags"] == "" for r in items[:3])
    assert items[-1]["raw"] == '"abc",wrong'
    result = json.loads((invalid_out / "quality_report.json").read_text())
    assert result["lines"] == sum(result[k] for k in ("headers","comments","blank","parsed","parse_errors"))
    boundaries = directory / "ends.csv"
    boundaries.write_text("SECCODE,END_NO\nSBER,3\nSBER,5\n")
    confirmed = directory / "confirmed"
    run(fixture, "--boundaries", boundaries, "--out", confirmed)
    ends = table(confirmed / "transaction_ends.csv")
    assert [(r["no"], r["crossed"]) for r in ends] == [("3", "1"), ("5", "0")]
    scoped = json.loads((confirmed / "quality_report.json").read_text())
    assert scoped["confirmed_group_ends"] == 2 and scoped["crossed_group_ends"] == 1
    for bad_end in ("GAZP,3", "SBER,999", "SBER,3\nSBER,2"):
        boundaries.write_text("SECCODE,END_NO\n" + bad_end + "\n")
        failed = directory / "incomplete"
        run(fixture, "--boundaries", boundaries, "--out", failed, success=False)
        assert not failed.exists()
    assert not list(directory.glob("*.partial.*"))
    for suffix in ("/", "/."):
        dest = directory / ("slash" if suffix == "/" else "dot")
        run("-", "--out", str(dest) + suffix, input_bytes=b"\xff\nhex-bytes:ab\n")
        bad_bytes = table(dest / "events.csv")
        assert [bytes.fromhex(r["raw"].removeprefix("hex-bytes:")) for r in bad_bytes] == [
            b"\xff", b"hex-bytes:ab"]


with tempfile.TemporaryDirectory() as temporary:
    check(Path(temporary))
