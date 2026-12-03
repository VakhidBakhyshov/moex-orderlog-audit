"""Verify CLI I/O failures and legitimate file, FIFO and stdin inputs on macOS/Linux."""
import json
import os
from pathlib import Path
import resource
import subprocess
import sys
import tempfile
import unittest


COMMAND = sys.argv[1:-1]
SAMPLE = Path(sys.argv[-1]) / "sample_orderlog.csv"


class CliIO(unittest.TestCase):
    def setUp(self):
        context = tempfile.TemporaryDirectory()
        self.addCleanup(context.cleanup)
        self.root = Path(context.name)

    def invoke(self, *args, **kwargs):
        return subprocess.run(COMMAND + list(map(str, args)), stderr=subprocess.PIPE,
                              timeout=15, **kwargs)

    def assert_unpublished(self, dest):
        self.assertFalse(dest.exists())
        self.assertEqual(list(self.root.glob(dest.name + ".partial.*")), [])

    def test_directory_input(self):
        for redirected in (False, True):
            with self.subTest(stdin=redirected):
                dest = self.root / str(redirected)
                directory_fd = os.open(self.root, os.O_RDONLY)
                try:
                    proc = self.invoke("-" if redirected else self.root, "--out", dest,
                                       stdin=directory_fd, stdout=subprocess.PIPE)
                finally:
                    os.close(directory_fd)
                self.assertNotEqual(proc.returncode, 0)
                self.assertTrue(proc.stderr)
                self.assert_unpublished(dest)

    def test_short_write(self):
        def restrict_file():
            resource.setrlimit(resource.RLIMIT_FSIZE, (32, 32))

        with (self.root / "summary").open("wb") as target:
            proc = self.invoke(SAMPLE, stdout=target, preexec_fn=restrict_file)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn(b"stdout", proc.stderr)
        self.assertLessEqual((self.root / "summary").stat().st_size, 32)
        dest = self.root / "report"
        proc = self.invoke(SAMPLE, "--out", dest, stdout=subprocess.PIPE,
                           preexec_fn=restrict_file)
        self.assertNotEqual(proc.returncode, 0)
        self.assertTrue(proc.stderr)
        self.assertEqual(proc.stdout, b"")
        self.assert_unpublished(dest)

    def test_broken_stdout(self):
        for args in (["--help"], ["--version"], [SAMPLE, "--out", self.root / "report"]):
            with self.subTest(args=args):
                reader, writer = os.pipe()
                os.close(reader)
                try:
                    proc = self.invoke(*args, stdout=writer)
                finally:
                    os.close(writer)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(b"stdout", proc.stderr)
                self.assert_unpublished(self.root / "report")

    def test_fifo_matches_stdin(self):
        fifo = self.root / "feed"
        os.mkfifo(fifo)
        args = ["--source-id", "same-source"]
        stdin_dest, fifo_dest = self.root / "stdin", self.root / "fifo"
        stdin = self.invoke("-", *args, "--out", stdin_dest, input=SAMPLE.read_bytes(),
                            stdout=subprocess.PIPE)
        self.assertEqual(stdin.returncode, 0, stdin.stderr)
        code = ("from pathlib import Path; import sys; "
                "Path(sys.argv[1]).write_bytes(Path(sys.argv[2]).read_bytes())")
        with subprocess.Popen([sys.executable, "-c", code, fifo, SAMPLE]) as writer:
            try:
                replay = self.invoke(fifo, *args, "--out", fifo_dest, stdout=subprocess.PIPE)
                self.assertEqual(replay.returncode, 0, replay.stderr)
                self.assertEqual(writer.wait(timeout=10), 0)
            finally:
                if writer.poll() is None:
                    writer.kill()
        self.assertEqual(stdin.stdout, replay.stdout)
        self.assertEqual(json.loads((fifo_dest / "quality_report.json").read_text())["parsed"], 10)
        for report in stdin_dest.iterdir():
            self.assertEqual(report.read_bytes(), (fifo_dest / report.name).read_bytes())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
