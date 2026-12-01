#!/bin/sh
# Build every figure and table of the paper from results/*.csv into figures/: the SVGs and tables
# with the scripts in this directory, then a PDF of each SVG at its printed size.
#
# Needs Python 3 with matplotlib (3.10) and fontTools, a TeX distribution whose kpsewhich finds the
# Linux Libertine/Biolinum (libertine), Inconsolata and Libertinus Math fonts, rsvg-convert
# (librsvg) and pdffonts (poppler). Text is set in those TeX fonts through a private fontconfig
# file, so no system font stands in for them; a glyph none of them has would come out as a Type 3
# font, which this script rejects.
#
# Usage: scripts/figures/make_all.sh   (PYTHON=... selects the interpreter)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(cd "$here/../.." && pwd)/figures
python=${PYTHON:-python3}
mkdir -p "$out"
"$python" "$here/tables.py"
"$python" "$here/xy_table.py"
"$python" "$here/plots.py"
for f in fig_problems fig_layout fig_bounds fig_overview; do
  "$python" "$here/$f.py"
done

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
dirs=""
for font in LinBiolinum_R.otf Inconsolatazi4-Regular.otf LibertinusMath-Regular.otf; do
  path=$(kpsewhich "$font") || { echo "make_all: $font not found by kpsewhich" >&2; exit 1; }
  dirs="$dirs<dir>$(dirname "$path")</dir>"
done
cat > "$tmp/fonts.conf" <<CONF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig>$dirs<cachedir>$tmp/cache</cachedir></fontconfig>
CONF
for svg in "$out"/*.svg; do
  pdf="${svg%.svg}.pdf"
  SOURCE_DATE_EPOCH=0 FONTCONFIG_FILE="$tmp/fonts.conf" rsvg-convert --format=pdf --output="$pdf" "$svg"
  if pdffonts "$pdf" | grep -q 'Type 3'; then
    echo "make_all: $pdf has a Type 3 font (a glyph missing from the TeX fonts)" >&2; exit 1
  fi
  echo "$pdf"
done
