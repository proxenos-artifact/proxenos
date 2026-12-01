#!/usr/bin/env python3
"""Tests of scripts/data/fetch_ranges.py on file:// URLs, whose ranges curl serves: a rerun resumes
only from state that belongs to the download and to its part file, a file with chunks missing is
never published, and an existing output of another size is an error. Standard library and curl
only.

Usage: python3 tests/fetch_ranges_test.py (CTest runs it)
"""

import os
import pathlib
import subprocess
import sys
import tempfile
import unittest

TOOL = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "data" / "fetch_ranges.py"
MIB = 1 << 20
SIZE = 3 * MIB  # three chunks of 1 MiB


class FetchRanges(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)
        self.source = self.root / "source.bin"
        self.output = self.root / "out.bin"
        self.data = self.publish()

    def publish(self):
        """New random data at the URL."""
        data = os.urandom(SIZE)
        self.source.write_bytes(data)
        return data

    def state(self, suffix):
        return self.root / f"out.bin.{suffix}"

    def fetch(self, size=SIZE, chunk_mib=1):
        command = [sys.executable, "-B", str(TOOL), "--workers", "2", "--chunk-mib", str(chunk_mib)]
        command += [self.source.as_uri(), str(self.output), str(size)]
        return subprocess.run(command, check=False, capture_output=True, text=True, timeout=60)

    def fetched(self, **options):
        """Fetches and checks that the tool succeeded; returns its output."""
        result = self.fetch(**options)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def interrupt(self, done):
        """Turns a finished download into one interrupted after the chunks in done: the output
        becomes the part file again, which the state still records, and the done log lists
        them."""
        self.output.rename(self.state("part"))
        self.state("done").write_text("".join(f"{i}\n" for i in done))

    def test_fresh_download(self):
        self.fetched()
        self.assertEqual(self.output.read_bytes(), self.data)
        self.assertFalse(self.state("part").exists())
        self.assertEqual(self.state("prefix").read_text(), f"{SIZE}\n")

    def test_resume(self):
        self.fetched()
        self.interrupt(done=[0])
        new = self.publish()
        self.assertIn("1 already done", self.fetched())
        self.assertEqual(self.output.read_bytes(), self.data[:MIB] + new[MIB:])

    def test_done_log_without_part_file(self):
        # The audit's reproduction: chunk 0 logged as done, no part file.
        self.state("done").write_text("0\n")
        self.assertIn("starting over", self.fetched())
        self.assertEqual(self.output.read_bytes(), self.data)

    def test_deleted_part_file(self):
        self.fetched()
        self.interrupt(done=[0])
        self.state("part").unlink()
        new = self.publish()
        self.assertIn("starting over", self.fetched())
        self.assertEqual(self.output.read_bytes(), new)

    def test_replaced_part_file(self):
        self.fetched()
        self.interrupt(done=[0, 1])
        replacement = self.root / "replacement"
        replacement.write_bytes(bytes(SIZE))  # a file of the right size, another inode
        replacement.replace(self.state("part"))
        self.assertIn("starting over", self.fetched())
        self.assertEqual(self.output.read_bytes(), self.data)

    def test_truncated_part_file(self):
        self.fetched()
        self.interrupt(done=[0])
        os.truncate(self.state("part"), MIB)
        new = self.publish()
        self.assertIn("starting over", self.fetched())
        self.assertEqual(self.output.read_bytes(), new)

    def test_changed_chunk_size(self):
        self.fetched()
        self.interrupt(done=[0])
        new = self.publish()
        self.assertIn("starting over", self.fetched(chunk_mib=2))
        self.assertEqual(self.output.read_bytes(), new)

    def test_changed_size(self):
        self.fetched()
        self.interrupt(done=[0])
        new = self.publish()
        self.assertIn("starting over", self.fetched(size=SIZE - 100))
        self.assertEqual(self.output.read_bytes(), new[: SIZE - 100])

    def test_existing_output(self):
        self.output.write_bytes(bytes(SIZE))
        self.assertIn("already complete", self.fetched())
        self.assertEqual(self.output.read_bytes(), bytes(SIZE))

    def test_existing_output_of_another_size(self):
        self.output.write_bytes(b"partial")
        result = self.fetch()
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn(f"has 7 bytes, not {SIZE}", result.stdout)
        self.assertEqual(self.output.read_bytes(), b"partial")


if __name__ == "__main__":
    unittest.main()
