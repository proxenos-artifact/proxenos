#!/usr/bin/env bash
# download_bigann.sh DIR -- BIGANN (SIFT1B) in big-ann-benchmarks format, into DIR: 10,000
# uint8 queries, the top-100 ground truth of the 1B, 100M and 10M prefixes, and the 128 GB
# uint8 base, its first 100M vectors first. Rerun to resume. PROXY: an HTTP proxy (default
# none); WORKERS (6): parallel range requests for the base (scripts/data/fetch_ranges.py).
# Then, for example: scripts/data/cut_prefix.py DIR/base.1B.u8bin 100000000 DIR/base.100M.u8bin and
# scripts/data/link_dataset.sh bigann100M DIR/base.100M.u8bin DIR/query.public.10K.u8bin
# DIR/GT.public.100M.ibin.
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 DIR" >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
dir=$1
proxy=${PROXY:-}
url=https://dl.fbaipublicfiles.com/billion-scale-ann-benchmarks
mkdir -p "$dir"

size_of() { stat -c %s "$1" 2>/dev/null || echo 0; }

fetch() {  # url file expected-bytes
  local file=$dir/$2
  while [ "$(size_of "$file")" -lt "$3" ]; do
    if ! curl -sS ${proxy:+-x "$proxy"} -C - --retry 5 --retry-delay 10 \
      --speed-limit 100000 --speed-time 120 -o "$file" "$1"; then
      echo "$(date -Is) curl failed at $(size_of "$file") bytes of $2; resuming"
      sleep 10
    fi
  done
  [ "$(size_of "$file")" -eq "$3" ] || { echo "$2: $(size_of "$file") bytes, expected $3" >&2; exit 1; }
  echo "$(date -Is) done $2 ($3 bytes)"
}

fetch "$url/bigann/query.public.10K.u8bin" query.public.10K.u8bin 1280008
fetch "$url/bigann/GT.public.1B.ibin" GT.public.1B.ibin 8000008
fetch "$url/GT_100M/bigann-100M" GT.public.100M.ibin 8000008
fetch "$url/GT_10M/bigann-10M" GT.public.10M.ibin 8000008
python3 "$here/fetch_ranges.py" --workers "${WORKERS:-6}" --first 12800000008 \
  --proxy "$proxy" "$url/bigann/base.1B.u8bin" "$dir/base.1B.u8bin" 128000000008
