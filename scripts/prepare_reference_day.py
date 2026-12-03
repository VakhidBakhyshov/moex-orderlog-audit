#!/usr/bin/env python3
"""Materialize the pinned SBER day from MOEX's September 2014 demonstration archive."""
import argparse
import hashlib
import json
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

MANIFEST = Path(__file__).resolve().parents[1] / "docs/data/reference.json"
HEADER = b"NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE"


def digest(path):
    checksum = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            checksum.update(chunk)
    return checksum.hexdigest()


def verify(path, expected):
    if digest(path) != expected:
        raise ValueError(f"{path}: SHA-256 does not match the published reference manifest")


def open_url(url):
    """Use hostname verification and the user's optional PEM trust bundle on all platforms."""
    context = ssl.create_default_context(cafile=os.environ.get("SSL_CERT_FILE"))
    return urllib.request.urlopen(url, context=context, timeout=180)


def prepare(directory, archive, manifest):
    day = manifest["session"]
    output = directory / day["csv_name"]
    if output.exists():
        verify(output, day["csv_sha256"])
        return output

    archive_info = manifest["archive"]
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as tmp_name:
        tmp = Path(tmp_name)
        if not archive.exists():
            if archive != directory / "equity.rar":
                raise ValueError(f"specified archive does not exist: {archive}")
            with open_url(archive_info["url"]) as source:
                with (tmp / "download.rar").open("wb") as target:
                    shutil.copyfileobj(source, target, 1024 * 1024)
            verify(tmp / "download.rar", archive_info["sha256"])
            (tmp / "download.rar").replace(archive)
        else:
            verify(archive, archive_info["sha256"])

        bsdtar = shutil.which("bsdtar")
        if not bsdtar:
            raise OSError("requires bsdtar with RAR support (macOS system bsdtar / Linux libarchive-tools)")
        prefix = day["date"].replace("-", "").encode() + b","
        member = archive_info["member"]
        with subprocess.Popen([bsdtar, "-xOf", str(archive), member], stdout=subprocess.PIPE) as extract:
            with extract.stdout as records, (tmp / "day.csv").open("wb") as target:
                if records.readline().rstrip(b"\r\n") != b"DATE," + HEADER:
                    raise ValueError("unexpected archive header")
                target.write(HEADER + b"\n")
                for raw in records:
                    if raw.startswith(prefix):
                        data = raw[len(prefix):].rstrip(b"\r\n")
                        if data.split(b",", 2)[1] != day["seccode"].encode():
                            raise ValueError("wrong instrument in archive member")
                        target.write(data + b"\n")
            if extract.wait() != 0:
                raise ValueError("archive extraction failed")
        verify(tmp / "day.csv", day["csv_sha256"])
        (tmp / "day.csv").replace(output)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="directory for the archive and extracted CSV")
    parser.add_argument("--archive", type=Path, help="existing equity.rar for an offline extraction")
    args = parser.parse_args()
    manifest = json.loads(MANIFEST.read_text())
    path = prepare(args.directory, args.archive or args.directory / "equity.rar", manifest)
    print(path)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as exc:
        sys.exit(str(exc))
