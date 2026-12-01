#!/usr/bin/env bash
# shellcheck source-path=SCRIPTDIR
# datasets.sh <dataset>... -- downloads the paper's datasets (data/datasets.txt) into
# $DOWNLOAD_ROOT and links them into $DATA_ROOT/<dataset>/ (scripts/data/link_dataset.sh), cutting a
# prefix of a larger base where the paper uses one (scripts/data/cut_prefix.py). Datasets: deep100M,
# bigann100M, bigann1B, spacev100M, dino100M, dino10M (the first 10M vectors of DINO-100M, for
# the prefix errors of Figure 7) and wiki88M; "all" names every one. The downloads resume when
# rerun. PROXY and WORKERS as in the download scripts.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib/_params.sh
source "$here/lib/_params.sh"
require_root DOWNLOAD_ROOT
[ $# -gt 0 ] || die "usage: $0 <dataset>... | all"
[ "$*" != all ] || set -- deep100M bigann100M bigann1B spacev100M dino100M dino10M wiki88M

cut_base() {  # base rows output: the output, from the complete base or from its .part
  local source=$1
  [ -e "$3" ] && return 0
  [ -e "$source" ] || source=$source.part
  python3 -I "$here/data/cut_prefix.py" "$source" "$2" "$3"
}

for dataset in "$@"; do
  case $dataset in
    deep100M)
      dir=$DOWNLOAD_ROOT/deep
      "$here/data/download_deep.sh" "$dir"
      cut_base "$dir/base.1B.fbin" 100000000 "$dir/base.100M.fbin"
      "$here/data/link_dataset.sh" deep100M "$dir/base.100M.fbin" "$dir/query.public.10K.fbin" \
        "$dir/GT.public.100M.ibin" ;;
    bigann100M | bigann1B)
      dir=$DOWNLOAD_ROOT/bigann
      "$here/data/download_bigann.sh" "$dir"
      if [ "$dataset" = bigann100M ]; then
        cut_base "$dir/base.1B.u8bin" 100000000 "$dir/base.100M.u8bin"
        "$here/data/link_dataset.sh" bigann100M "$dir/base.100M.u8bin" "$dir/query.public.10K.u8bin" \
          "$dir/GT.public.100M.ibin"
      else
        "$here/data/link_dataset.sh" bigann1B "$dir/base.1B.u8bin" "$dir/query.public.10K.u8bin" \
          "$dir/GT.public.1B.ibin"
      fi ;;
    spacev100M)
      dir=$DOWNLOAD_ROOT/spacev
      "$here/data/download_spacev.sh" "$dir"
      cut_base "$dir/base.1B.i8bin" 100000000 "$dir/base.100M.i8bin"
      "$here/data/link_dataset.sh" spacev100M "$dir/base.100M.i8bin" "$dir/query.public.29K.i8bin" \
        "$dir/GT.public.100M.ibin" ;;
    dino100M | dino10M)
      dir=$DOWNLOAD_ROOT/dino
      "$here/data/download_dino.sh" "$dir"
      if [ "$dataset" = dino100M ]; then
        "$here/data/link_dataset.sh" dino100M "$dir/base.100M.u8bin" "$dir/query.100K.u8bin" \
          "$dir/GT.100M.ibin"
      else
        cut_base "$dir/base.100M.u8bin" 10000000 "$dir/base.10M.u8bin"
        "$here/data/link_dataset.sh" dino10M "$dir/base.10M.u8bin" "$dir/query.100K.u8bin" \
          "$dir/GT.10M.ibin"
      fi ;;
    wiki88M)
      dir=$DOWNLOAD_ROOT/wiki_all
      "$here/data/download_wiki_all.sh" "$dir"
      "$here/data/link_dataset.sh" wiki88M "$dir/wiki_all_88M/base.88M.fbin" \
        "$dir/wiki_all_88M/queries.fbin" "$dir/wiki_all_88M/groundtruth.88M.neighbors.ibin" ;;
    *) die "unknown dataset $dataset" ;;
  esac
done
