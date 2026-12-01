#!/usr/bin/env python3
"""Convert a .bvecs file (each row: int32 dimension, then that many uint8 values) to .u8bin.

Usage: bvecs_to_u8bin.py INPUT.bvecs OUTPUT.u8bin [ROWS]

DINO-10B's queries come as queries_clean.bvecs; the programs read .u8bin (uint32 rows and
columns, then the rows). ROWS keeps only the first that many rows.
"""

import pathlib
import sys

import numpy as np


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    source, target = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    raw = np.fromfile(source, dtype=np.uint8)
    dim = int(raw[:4].view(np.int32)[0])
    if dim <= 0 or raw.size % (4 + dim):
        sys.exit(f"{source}: not a .bvecs file of dimension {dim}")
    rows = raw.reshape(-1, 4 + dim)
    if np.any(rows[:, :4].copy().view(np.int32)[:, 0] != dim):
        sys.exit(f"{source}: rows of different dimensions")
    if len(sys.argv) == 4:
        rows = rows[: int(sys.argv[3])]
    with open(target.with_suffix(".tmp"), "wb") as out:
        np.array([rows.shape[0], dim], dtype=np.uint32).tofile(out)
        np.ascontiguousarray(rows[:, 4:]).tofile(out)
    target.with_suffix(".tmp").replace(target)
    print(f"wrote {target}: {rows.shape[0]} rows of dimension {dim}")


if __name__ == "__main__":
    main()
