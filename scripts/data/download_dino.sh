#!/usr/bin/env bash
# download_dino.sh DIR -- the first 100M vectors of DINO-10B's base (big-ann-benchmarks; 1024-d
# uint8 DINOv3 ViT-L/16 patch features of YFCC100M images, CC BY-NC 4.0), its 100K queries and
# the top-100 ground truth of the 10M and 100M prefixes, into DIR, all through
# scripts/data/fetch_ranges.py, the first 10M base vectors first. The base keeps the 1B file's
# header until complete; then its row count becomes 100M. The queries are converted to
# query.100K.u8bin. Rerun to resume. PROXY: an HTTP proxy (default none); WORKERS (6).
# Then, for example: scripts/data/link_dataset.sh dino100M DIR/base.100M.u8bin
# DIR/query.100K.u8bin DIR/GT.100M.ibin.
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 DIR" >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
dir=$1
url=https://dl.fbaipublicfiles.com/large_objects/dino_vitl_10B
mkdir -p "$dir"

get() {  # url file bytes [first]
  python3 "$here/fetch_ranges.py" --workers "${WORKERS:-6}" --first "${4:-0}" \
    --proxy "${PROXY:-}" "$1" "$dir/$2" "$3"
}

get "$url/queries_clean.bvecs" queries_clean.bvecs 102800000
get "$url/gts_bin/gts_dino_patch_10000000_k100.bin" GT.10M.ibin 80000008
get "$url/gts_bin/gts_dino_patch_100000000_k100.bin" GT.100M.ibin 80000008
get "$url/dino_vitl_1B_base.u8bin" base.100M.u8bin 102400000008 10240000008
python3 - "$dir/base.100M.u8bin" <<'PY'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    rows, dim = struct.unpack("<II", f.read(8))
    if rows != 100_000_000:
        f.seek(0)
        f.write(struct.pack("<II", 100_000_000, dim))
    print(f"{sys.argv[1]}: header {rows} x {dim} -> 100000000 x {dim}")
PY
python3 "$here/bvecs_to_u8bin.py" "$dir/queries_clean.bvecs" "$dir/query.100K.u8bin"
