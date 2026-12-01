#!/usr/bin/env bash
# download_wiki_all.sh DIR -- the wiki-all dataset of RAPIDS cuVS (88M 768-d float32 embeddings
# of 128-token chunks of English and multilingual Wikipedia, with 10K queries and their ground
# truth, in cuvs-bench's binary format): its ten tar parts into DIR/parts, through
# scripts/data/fetch_ranges.py, then extracted into DIR/wiki_all_88M. The parts are kept; remove
# them by hand once the extracted files are checked. Rerun to resume. WORKERS (6); PROXY: an
# HTTP proxy (default none: curl's environment).
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 DIR" >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
dir=$1
url=https://data.rapids.ai/raft/datasets/wiki_all
mkdir -p "$dir/parts"

# Sizes from the server's Content-Length, 2026-11-15 (Last-Modified 2023-10-12).
sizes=(28991029248 28991029248 28991029248 28991029248 28991029248 28991029248 28991029248
  28991029248 28991029248 8105433088)
for i in "${!sizes[@]}"; do
  part=wiki_all.tar.$(printf '%02d' "$i")
  python3 -I "$here/fetch_ranges.py" --workers "${WORKERS:-6}" --proxy "${PROXY:-}" \
    "$url/$part" "$dir/parts/$part" "${sizes[$i]}"
done

out=$dir/wiki_all_88M
if [ ! -e "$out/.extracted" ]; then
  mkdir -p "$out"
  # The archive is data from elsewhere: no owners or permissions from it, nothing outside $out
  # (GNU tar strips leading / and ../ from member names).
  cat "$dir"/parts/wiki_all.tar.0[0-9] | tar -x --no-same-owner --no-same-permissions -C "$out" -f -
  touch "$out/.extracted"
fi
ls -l "$out"
