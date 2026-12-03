"""Publish reports only after verifying the complete byte stream and its data rows."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

command = sys.argv[1:]
generator = Path(__file__).resolve().parents[1] / "scripts" / "make_input_manifest.py"
header = b"NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE"
row = b"1,TEST,B,100000000,1,1,17.00,10,,"


def manifest_bytes(data, rows):
    return f"sha256={hashlib.sha256(data).hexdigest()}\ndata_rows={rows}\n".encode()


def check(directory):
    manifest = directory / "manifest.txt"
    source = directory / "input.csv"
    # Exact raw bytes include a BOM and CRLF, and the final record has no newline.
    raw = b"\xef\xbb\xbf" + header + b"\r\n# test\r\n\r\n" + row + b"\r\nbad record\xff"
    source.write_bytes(raw)
    expected = manifest_bytes(raw, 2)
    for args, data in [([source], None), (["-"], raw)]:
        created = subprocess.run([sys.executable, generator, *args], input=data,
                                 capture_output=True, check=True)
        assert created.stdout == expected
    manifest.write_bytes(expected)

    def cli(path, *options, data=None, success=True):
        invocation = [*command, str(path), "--manifest", str(manifest), *map(str, options)]
        proc = subprocess.run(invocation, input=data, capture_output=True)
        assert (proc.returncode == 0) == success, (proc.args, proc.returncode, proc.stderr)
        return proc

    reports = []
    for name in ("from-file", "from-stdin"):
        out = directory / name
        use_file = name == "from-file"
        cli(source if use_file else "-", "--out", out, "--source-id", "fixture",
            data=None if use_file else raw)
        reports.append({p.name: p.read_bytes() for p in out.iterdir()})
    assert reports[0] == reports[1]
    result = json.loads(reports[0]["quality_report.json"])
    assert result["lines"] == 5 and result["parsed"] == 1 and result["parse_errors"] == 1
    assert result["input_manifest"] == {"sha256": hashlib.sha256(raw).hexdigest(), "data_rows": 2}

    dest = directory / "failed"
    for data, error in [(raw[:raw.index(b"bad record")], "data_rows mismatch"),
                        (raw.replace(b"17.00", b"17.01"), "SHA-256 mismatch"),
                        (raw.replace(b"\r\n", b"\n"), "SHA-256 mismatch")]:
        result = cli("-", "--out", dest, data=data, success=False)
        assert error.encode() in result.stderr and not result.stdout
        assert not dest.exists() and not list(directory.glob("failed.partial.*"))

    # Malformed records count towards completeness even if the replay rejects the data.
    manifest.write_bytes(manifest_bytes(raw, 1))
    assert b"data_rows mismatch" in cli("-", data=raw, success=False).stderr
    for invalid in [b"data_rows=", b"data_rows=-1", b"data_rows=18446744073709551616",
                    b"data_rows=1.5", b"data_rows=1\ndata_rows=1", b"unknown=1"]:
        manifest.write_bytes(expected.splitlines()[0] + b"\n" + invalid)
        cli("-", "--out", dest, data=raw, success=False)
        assert not dest.exists()
    for invalid in [b"", b"sha256=x\ndata_rows=0", expected + expected]:
        manifest.write_bytes(invalid)
        cli("-", data=raw, success=False)

    # A read error must still fail when an empty source would have matched the manifest.
    manifest.write_bytes(manifest_bytes(b"", 0))
    result = cli(directory, "--out", dest, success=False)
    assert result.stderr and not dest.exists() and not list(directory.glob("failed.partial.*"))

    # Published SHA-256 vectors for empty input, 'abc' and a million 'a' bytes.
    for data, rows, sha in [
        (b"", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
        (b"abc", 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
        (b"a"*1_000_000, 1, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"),
    ]:
        manifest.write_bytes(f"data_rows={rows}\r\nsha256={sha.upper()}\r\n".encode())
        cli("-", data=data)
    # SHA padding blocks and input buffer boundaries; every byte belongs to a comment.
    for n in (54, 55, 56, 63, 64, 65, 119, 120, 32767, 32768, 32769, 65536):
        data = b"#" + b"x"*(n-1)
        manifest.write_bytes(manifest_bytes(data, 0))
        cli("-", data=data)


with tempfile.TemporaryDirectory() as work:
    check(Path(work))
