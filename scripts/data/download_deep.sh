#!/usr/bin/env bash
# download_deep.sh DIR -- Yandex DEEP-1B in big-ann-benchmarks format (96-d float32, CC BY 4.0),
# into DIR: the 10,000 public queries, the top-100 ground truth of the 1B, 100M and 10M
# prefixes (for 1B the corrected deep_new_groundtruth), and the 384 GB base, its first 100M
# vectors first, all through scripts/data/fetch_ranges.py. Rerun to resume. PROXY: an HTTP proxy
# (default none); WORKERS (6).
# Then cut the 100M prefix, from the .part while the rest of the base is still downloading
# (scripts/data/cut_prefix.py checks that its .prefix file covers the rows), and link it:
#   scripts/data/cut_prefix.py DIR/base.1B.fbin.part 100000000 DIR/base.100M.fbin
#   scripts/data/link_dataset.sh deep100M DIR/base.100M.fbin DIR/query.public.10K.fbin \
#     DIR/GT.public.100M.ibin
# Once complete, the part file becomes DIR/base.1B.fbin, which links as deep1B with
# DIR/GT.public.1B.ibin.
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 DIR" >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
dir=$1
url=https://storage.yandexcloud.net/yandex-research/ann-datasets
subsets=https://dl.fbaipublicfiles.com/billion-scale-ann-benchmarks
mkdir -p "$dir"

get() {  # url file bytes [first]
  python3 "$here/fetch_ranges.py" --workers "${WORKERS:-6}" --first "${4:-0}" \
    --proxy "${PROXY:-}" "$1" "$dir/$2" "$3"
}

get "$url/DEEP/query.public.10K.fbin" query.public.10K.fbin 3840008
get "$url/deep_new_groundtruth.public.10K.bin" GT.public.1B.ibin 8000008
get "$subsets/GT_100M/deep-100M" GT.public.100M.ibin 8000008
get "$subsets/GT_10M/deep-10M" GT.public.10M.ibin 8000008
get "$url/DEEP/base.1B.fbin" base.1B.fbin 384000000008 38400000008
