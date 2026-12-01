#!/usr/bin/env python3
"""Write the first N vectors of a big-ann-benchmarks .fbin, .u8bin or .i8bin file as a file of
its own.

big-ann-benchmarks' BIGANN-10M and -100M are the first 10M and 100M vectors of base.1B.
While fetch_ranges.py is still downloading, pass the .part file: the script then checks
that its .prefix file (bytes complete from the start) covers the N vectors.

Usage: cut_prefix.py INPUT N OUTPUT
"""

import os
import struct
import sys

# Bytes per value, by extension: float32, uint8, int8.
WIDTH = {".fbin": 4, ".u8bin": 1, ".i8bin": 1}


def value_width(path):
    """The width of a file's values, by its extension, also for the .part of a download."""
    name = path.removesuffix(".part")
    for suffix, width in WIDTH.items():
        if name.endswith(suffix):
            return width
    sys.exit(f"{path}: expected .fbin, .u8bin or .i8bin (or its .part)")


def main():
    source, count, output = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    item = value_width(source)
    with open(source, "rb") as f:
        rows, dim = struct.unpack("<II", f.read(8))
        if count > rows:
            sys.exit(f"{source} has only {rows} rows")
        need = 8 + count * dim * item
        if source.endswith(".part"):
            prefix_file = source[: -len(".part")] + ".prefix"
            with open(prefix_file) as p:
                complete = int(p.read())
            if complete < need:
                sys.exit(f"only {complete} of {need} bytes complete; try later")
        with open(output + ".tmp", "wb") as out:
            out.write(struct.pack("<II", count, dim))
            f.seek(8)
            remaining = need - 8
            while remaining:
                block = f.read(min(remaining, 64 << 20))
                if not block:
                    sys.exit(f"{source}: unexpected end of file")
                out.write(block)
                remaining -= len(block)
    os.replace(output + ".tmp", output)
    print(f"wrote {output}: {count} rows of dimension {dim}")


if __name__ == "__main__":
    main()
