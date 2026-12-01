#!/usr/bin/env bash
# download_spacev.sh DIR -- Microsoft SPACEV-1B in big-ann-benchmarks format (100-d int8, O-UDA),
# into DIR: the 29,316 public queries, the top-100 ground truth of the 1B, 100M and 10M
# prefixes, and the 100 GB base, its first 100M vectors first, all through
# scripts/data/fetch_ranges.py. Rerun to resume. PROXY: an HTTP proxy (default none); WORKERS (6).
# The programs read the signed bytes of .i8bin as they are. Then cut the 100M prefix, from the
# .part while the rest of the base is still downloading (scripts/data/cut_prefix.py checks that its
# .prefix file covers the rows), and link it:
#   scripts/data/cut_prefix.py DIR/base.1B.i8bin.part 100000000 DIR/base.100M.i8bin
#   scripts/data/link_dataset.sh spacev100M DIR/base.100M.i8bin DIR/query.public.29K.i8bin \
#     DIR/GT.public.100M.ibin
# Once complete, the part file becomes DIR/base.1B.i8bin, which links as spacev1B with
# DIR/GT.public.1B.ibin.
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 DIR" >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
dir=$1
url=https://comp21storage.z5.web.core.windows.net/comp21/spacev1b
mkdir -p "$dir"

get() {  # url file bytes [first]
  python3 "$here/fetch_ranges.py" --workers "${WORKERS:-6}" --first "${4:-0}" \
    --proxy "${PROXY:-}" "$1" "$dir/$2" "$3"
}

get "$url/query.i8bin" query.public.29K.i8bin 2931608
get "$url/public_query_gt100.bin" GT.public.1B.ibin 23452808
get "$url/msspacev-gt-100M" GT.public.100M.ibin 23452808
get "$url/msspacev-gt-10M" GT.public.10M.ibin 23452808
get "$url/spacev1b_base.i8bin" base.1B.i8bin 100000000008 10000000008
