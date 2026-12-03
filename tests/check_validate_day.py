"""Exercise the day acceptance command from input through publication."""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "validate_day.py"
SOURCE = b"""NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE
1,SBER,B,100000000,11,1,100.00,10,,
2,SBER,S,100000001,12,1,100.00,10,,
3,SBER,B,100000002,11,2,100.00,3,4242,100.00
4,SBER,S,100000002,12,2,100.00,3,4242,100.00
"""


def files(path):
    return {f.name: f.read_bytes() for f in path.iterdir()}


with tempfile.TemporaryDirectory() as work:
    directory = Path(work)
    command = sys.argv[1:] or [str(ROOT / "build" / "olv")]
    olv = command[0]
    if len(command) > 1:
        # The public CLI accepts one executable path. CMake may supply an emulator and flags.
        olv = directory / "emulated-olv"
        olv.write_text("#!/bin/sh\nexec " + shlex.join(command) + ' "$@"\n')
        olv.chmod(0o700)
    manifest = directory / "input.manifest"
    source = directory / "orderlog.csv"
    source.write_bytes(SOURCE)
    bounds = directory / "bounds.csv"
    bounds.write_text("SECCODE,END_NO\nSBER,4\n")
    dest = directory / "accepted"

    def trust(data):
        manifest.write_text(f"data_rows=4\nsha256={hashlib.sha256(data).hexdigest()}\n")

    def run(out=dest, data=None, success=False):
        command = [sys.executable, SCRIPT, source if data is None else "-", "--olv", olv,
                   "--instruments", ROOT / "docs" / "data" / "instruments.csv",
                   "--out", out, "--manifest", manifest, "--source-id", "fixture",
                   "--boundaries", bounds]
        result = subprocess.run(command, input=data, capture_output=True)
        assert (result.returncode == 0) == success, (result.args, result.returncode, result.stderr)
        assert not list(directory.glob(f".{out.name}.partial.*"))
        return result

    trust(SOURCE)
    run(success=True)
    expected = files(dest)
    assert set(expected) == {"events.csv", "best_quotes.csv", "transaction_ends.csv",
                             "quality_report.json", "trade_audit.json"}
    audit = json.loads(expected["trade_audit.json"])
    assert audit["status"] == "PASS" and audit["matched_trades"] == 1
    assert audit["source"] == "fixture" and audit["matched_source_volume_by_instrument"] == {"SBER": 3}
    complete = json.loads(expected["quality_report.json"])["input_manifest"]
    assert complete == {"data_rows": 4, "sha256": hashlib.sha256(SOURCE).hexdigest()}
    piped = directory / "from-pipe"
    run(piped, SOURCE, success=True)
    assert files(piped) == expected

    assert b"already exists" in run().stderr
    assert files(dest) == expected
    empty = directory / "empty"
    empty.mkdir()
    assert b"already exists" in run(empty).stderr and not list(empty.iterdir())
    dangling = directory / "dangling"
    dangling.symlink_to(directory / "missing")
    assert b"already exists" in run(dangling).stderr and dangling.is_symlink()

    failed = directory / "unpublished"
    # Remove *both* executions. A pair-only check would see no contradictions.
    prefix = b"\n".join(SOURCE.splitlines()[:3]) + b"\n"
    # Keep the transaction endpoint present so only completeness can reject the prefix.
    bounds.write_text("SECCODE,END_NO\nSBER,2\n")
    assert b"data_rows mismatch" in run(failed, prefix).stderr
    assert not failed.exists()
    bad = SOURCE.replace(b"S,100000002,12,2,100.00,3,4242,100.00",
                         b"S,100000002,12,2,100.00,8,4242,104.00")
    trust(bad)
    error = json.loads(run(failed, bad).stderr)
    assert error["status"] == "FAIL" and error["failed_trades"] == 1
    assert error["issues_by_trade"] == {"volume_mismatch": 1, "price_mismatch": 1}
    assert [r["no"] for r in error["examples"][0]["legs"]] == [3, 4]
    assert not failed.exists() and files(dest) == expected
print("Day acceptance regression cases passed.")
