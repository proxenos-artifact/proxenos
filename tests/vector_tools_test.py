#!/usr/bin/env python3
"""Tests of scripts/data/cut_prefix.py on small files of each binary format: values are cut by their
width (1 byte for .u8bin and .i8bin, 4 for .fbin), so SPACEV's signed bytes are not read as
floats, and a download's .part is cut only as far as its .prefix says is complete. Standard
library only.

Usage: python3 tests/vector_tools_test.py (CTest runs it)
"""

import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "data"


def binary(rows, cols, body):
    """A big-ann-benchmarks binary file: uint32 rows and columns, then the values."""
    return struct.pack("<II", rows, cols) + body


def run(tool, *args):
    return subprocess.run(
        [sys.executable, "-I", str(TOOLS / tool), *map(str, args)],
        capture_output=True,
        text=True,
        check=False,
    )


class VectorTools(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)

    def write(self, name, data):
        path = self.root / name
        path.write_bytes(data)
        return path

    def test_cut_prefix_reads_signed_bytes_as_bytes(self):
        body = struct.pack("<6b", -128, -1, 0, 1, 127, -7)
        source = self.write("base.1B.i8bin", binary(3, 2, body))
        output = self.root / "base.2.i8bin"
        result = run("cut_prefix.py", source, 2, output)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(output.read_bytes(), binary(2, 2, body[:4]))

    def test_cut_prefix_reads_floats_as_four_bytes(self):
        body = struct.pack("<6f", 1, 2, 3, 4, 5, 6)
        source = self.write("base.fbin", binary(3, 2, body))
        output = self.root / "base.1.fbin"
        self.assertEqual(run("cut_prefix.py", source, 1, output).returncode, 0)
        self.assertEqual(output.read_bytes(), binary(1, 2, body[:8]))

    def test_cut_prefix_waits_for_the_download(self):
        body = bytes(range(12))
        source = self.write("base.1B.u8bin.part", binary(4, 3, body))
        prefix = self.root / "base.1B.u8bin.prefix"
        output = self.root / "base.3.u8bin"
        prefix.write_text(str(8 + 6))  # two rows complete
        result = run("cut_prefix.py", source, 3, output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("try later", result.stderr)
        self.assertFalse(output.exists())
        prefix.write_text(str(8 + 9))  # three rows complete
        self.assertEqual(run("cut_prefix.py", source, 3, output).returncode, 0)
        self.assertEqual(output.read_bytes(), binary(3, 3, body[:9]))

    def test_cut_prefix_refuses_an_unknown_format(self):
        source = self.write("base.u16bin", binary(1, 1, b"\x01\x00"))
        result = run("cut_prefix.py", source, 1, self.root / "out.u16bin")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected .fbin, .u8bin or .i8bin", result.stderr)


if __name__ == "__main__":
    unittest.main()
