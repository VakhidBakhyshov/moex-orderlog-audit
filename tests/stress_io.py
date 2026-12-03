"""Exercise I/O failures, signals and concurrent report publication on macOS and Linux."""
import argparse
import concurrent.futures
import csv
import hashlib
import io
import json
from pathlib import Path
import platform
import resource
import signal
import subprocess
import tempfile
import threading
import time
import sys

def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("repo", type=Path)
    parser.add_argument("--results", required=True, type=Path)
    return parser.parse_args()

def run_suite(repo, root):
    root = root.resolve()
    repo = repo.resolve()
    exe = repo / "build/olv"
    fixture = (repo / "tests/data/sample_orderlog.csv").read_bytes()
    meta_header = "SECCODE,BOARD,DATE,PRICE_STEP,VOLUME_UNIT\n"
    header = b"NO,SECCODE,BUYSELL,TIME,ORDERNO,ACTION,PRICE,VOLUME,TRADENO,TRADEPRICE\n"
    checks = []
    def record(name, ok, **facts):
        checks.append(dict(name=name, expectation_met=ok, **facts))
    def run(*args, raw=None, **kwargs):
        return subprocess.run([exe, *args], input=raw, stdout=kwargs.pop("stdout", subprocess.PIPE),
                              stderr=subprocess.PIPE, timeout=12, **kwargs)
    def contents(p):
        return {f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in p.iterdir()}
    def quality(p):
        return json.loads((p / "quality_report.json").read_bytes())
    def start(opts, raw=None):
        proc = subprocess.Popen([exe,"-",*opts],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        if raw:
            proc.stdin.write(raw)
            proc.stdin.flush()
        return proc
    def wait_for(pred, n=5):
        deadline = time.monotonic() + n
        while not pred():
            if time.monotonic() >= deadline: raise RuntimeError("timeout waiting for staging")
            time.sleep(.005)
    def limited_file(limit):
        def setup():
            resource.setrlimit(resource.RLIMIT_FSIZE,(limit,limit))
            signal.signal(signal.SIGXFSZ,signal.SIG_IGN)
        return setup
    def dataset(i):
        return header + (f"1,TEST,B,100000000,1,1,100,{i+1},,\n"
                         f"2,TEST,B,100000001,1,0,100,{i+1},,\n").encode()
    golden = []
    writers = 12
    for i in range(writers):
        out = root / f"single-{i}"
        proc = run("-","--out",out,"--source-id",f"writer-{i}",raw=dataset(i))
        if proc.returncode: raise RuntimeError(proc.stderr)
        golden.append(contents(out))
    for rep in range(5):
        out = root / f"race-{rep}"
        children = [start(["--out",out,"--source-id",f"writer-{i}"]) for i in range(writers)]
        wait_for(lambda: len(list(root.glob(out.name + ".partial.*"))) == writers)
        gate = threading.Barrier(writers)
        results = []
        def finish(i):
            gate.wait(timeout=8)
            _,err = children[i].communicate(dataset(i), timeout=12)
            return children[i].returncode,err.decode(errors="replace").splitlines()[:1]
        with concurrent.futures.ThreadPoolExecutor(writers) as executor:
            results = list(executor.map(finish, range(writers)))
        winners = [i for i,(rc,_) in enumerate(results) if rc == 0]
        partials = list(root.glob(out.name+".partial.*"))
        matches = len(winners) == 1 and contents(out) == golden[winners[0]]
        record(f"publish_race_{rep+1}",matches and not partials, started_in_staging=writers,
               winner_count=len(winners), loser_count=sum(rc!=0 for rc,_ in results),
               matched_serial_hashes=matches, residual_staging=len(partials))
    base = root / "reference"
    run("-","--out",base,"--source-id","fixture",raw=fixture).check_returncode()
    expected = contents(base)
    # Kill only our child while it is blocked reading its private pipe, after writing data.
    stream = header + b"".join(f"{n},TEST,B,100000000,{n},1,100,1,,\n".encode() for n in range(1,601))
    for sigh in (signal.SIGTERM,signal.SIGKILL):
        dest = root / sigh.name
        proc = start(["--out",dest,"--source-id","fixture"],stream)
        wait_for(lambda: any(f.stat().st_size>0 for f in root.glob(dest.name+".partial.*/events.csv")))
        proc.send_signal(sigh)
        proc.communicate(timeout=10)
        leftovers = list(root.glob(dest.name+".partial.*"))
        any_partial_bytes = bool(leftovers and (leftovers[0]/"events.csv").stat().st_size)
        unpublished = not dest.exists()
        retry = run("-","--out",dest,"--source-id","fixture",raw=fixture)
        equal = retry.returncode==0 and contents(dest)==expected
        record("inflight_"+sigh.name,proc.returncode==-sigh and unpublished and equal,
               signal_rc=proc.returncode,unpublished=unpublished,partial_dirs=len(leftovers),
               staged_data_written=any_partial_bytes,retry_matches_original=equal)
    bad_dir = root / "input-directory"
    bad_dir.mkdir()
    dest = root / "from-directory"
    proc = run(bad_dir,"--out",dest)
    record("unreadable_input_directory",proc.returncode!=0 and not dest.exists(),exit=proc.returncode,
           published=dest.exists(),staging=len(list(root.glob(dest.name+".partial.*"))),
           diagnostic=proc.stderr.decode().splitlines()[:1])
    missing = root / "does-not-exist"
    proc=run(missing,"--out",root/"missing-report")
    record("missing_input",proc.returncode!=0 and not (root/"missing-report").exists(),exit=proc.returncode)
    dest = root / "write-failure"
    proc = run("-","--out",dest,raw=stream,preexec_fn=limited_file(4096))
    record("size_limit_4096_per_output_file",proc.returncode!=0 and not dest.exists() and not list(root.glob(dest.name+".partial.*")),
           input_records=600, exit=proc.returncode,published=dest.exists(),
           staging=len(list(root.glob(dest.name+".partial.*"))),
           diagnostic=proc.stderr.decode().splitlines()[:1])
    existing = root / "existing-output"
    existing.mkdir()
    (existing / "sentinel").write_bytes(b"keep")
    proc=run("-","--out",existing,raw=fixture)
    record("occupied_report",proc.returncode!=0 and [p.name for p in existing.iterdir()]==["sentinel"] and
           (existing/"sentinel").read_bytes()==b"keep",exit=proc.returncode)
    readonly = root / "readonly"
    readonly.mkdir()
    readonly.chmod(0o500)
    try:
        p = run("-","--out",readonly/"result",raw=fixture)
        record("read_only_directory",p.returncode!=0 and not list(readonly.iterdir()),exit=p.returncode,
               diagnostic=p.stderr.decode().splitlines()[:1])
    finally:
        readonly.chmod(0o700)
    # Record the output contract at EOF. Six valid fixture events are a valid file prefix.
    for name,payload,valid,errors in [
        ("empty_input",b"",0,0),
        ("valid_file_without_trailing_newline",dataset(1).rstrip(b"\n"),2,0),
        ("cut_mid_row",dataset(1)+b"3,TEST,B,1000",2,1),
        ("clean_prefix_on_input_pipe",b"\n".join(fixture.splitlines()[:8])+b"\n",6,0),
        ("only_invalid_rows",b'"bad"\nmissing,columns\n',0,2)]:
        dest=root/name
        proc=run("-","--out",dest,"--source-id","fixture",raw=payload)
        result=quality(dest) if dest.exists() else {}
        ok=(proc.returncode==0 and result.get("parsed")==valid and result.get("parse_errors")==errors)
        vals=list(csv.DictReader(io.StringIO((dest/"events.csv").read_text()))) if dest.exists() else []
        if name=="cut_mid_row":
            ok = ok and vals[-1]["raw"]=="3,TEST,B,1000" and vals[-1]["reason"]=="column_count"
        record(name,ok,exit=proc.returncode,parsed=result.get("parsed"),parse_errors=result.get("parse_errors"),
               reported_source=result.get("source"),published=dest.exists())
    # Fail-fast config. Malformed input rows go to the ledger; dictionary/group metadata must abort.
    header_b="SECCODE,END_NO\n"
    invalid_meta = {
        "wrong_header":"x,y\n",
        "multiple_dates":meta_header+"SBER,TQBR,2014-09-01,0.01,shares\nGAZP,TQBR,2014-09-02,0.01,shares\n",
        "multiple_boards":meta_header+"SBER,TQBR,2014-09-01,0.01,shares\nGAZP,TQTY,2014-09-01,0.01,shares\n",
        "duplicate_code":meta_header+2*"SBER,TQBR,2014-09-01,0.01,shares\n",
        "bad_date":meta_header+"SBER,TQBR,2014-02-29,0.01,shares\n",
        "bad_step":meta_header+"SBER,TQBR,2014-09-01,0,shares\n",
        "bad_unit":meta_header+"SBER,TQBR,2014-09-01,0.01,undefined\n",
        "no_instruments":meta_header
    }
    invalid_b={
        "incorrect_header":"SEC,END\nSBER,1\n",
        "incorrect_ticker":header_b+"GAZP,3\n",
        "unmatched_tail":header_b+"SBER,100000\n",
        "repeated_no":header_b+"SBER,2\nSBER,2\n",
        "reversed_no":header_b+"SBER,2\nSBER,1\n",
        "malformed_end":header_b+"SBER,2\nSBER,abc\n",
        "parse_error_boundary":header_b+"GAZP,10\n",
    }
    for option,testcases in [("instruments",invalid_meta),("boundaries",invalid_b)]:
        for key,data in testcases.items():
            name=option+"_"+key
            path=root/(name+".csv");path.write_text(data)
            dest=root/name
            p=run("-","--"+option,path,"--out",dest,raw=fixture)
            record(name,p.returncode!=0 and not dest.exists() and not list(root.glob(dest.name+".partial.*")),
                   exit=p.returncode,published=dest.exists(),staging=len(list(root.glob(dest.name+".partial.*"))),
                   diagnostic=p.stderr.decode().splitlines()[:1])
    # stdout is the ONLY requested output in this mode. Check actual error propagation.
    sink=root/"summary-sink.txt"
    with sink.open("wb") as target:
        p=run("-",raw=fixture,stdout=target,preexec_fn=limited_file(32))
    complete_output=run("-",raw=fixture).stdout
    record("summary_stdout_write_error_propagates",p.returncode!=0,
           exit=p.returncode,expected_bytes=len(complete_output),written_bytes=sink.stat().st_size,
           written_matches_prefix=complete_output.startswith(sink.read_bytes()),
           diagnostic=p.stderr.decode().splitlines()[:1])
    return {"platform": platform.platform(),
            "binary_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(), "checks": checks}

def main():
    args=parse_args()
    args.results.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.results.parent,prefix="test-") as work:
        result=run_suite(args.repo,Path(work))
    args.results.write_text(json.dumps(result,indent=2,ensure_ascii=False)+"\n")
    print("checks",len(result["checks"]),"passed",sum(c["expectation_met"] for c in result["checks"]))
    failures = [item for item in result["checks"] if not item["expectation_met"]]
    for item in failures:
        print(item)
    return 1 if failures else 0

if __name__=="__main__":
    sys.exit(main())
