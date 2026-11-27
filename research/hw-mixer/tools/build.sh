#!/bin/sh
# Build the two host tools against a local musicplayer2 tree.
#   MP2=/path/to/musicplayer2 ./tools/build.sh [output-dir]
# Set DEBUG=1 to enable the extra per-voice diagnostics of it_hw_compare.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
MP2=${MP2:-$ROOT}
OUT=${1:-${TMPDIR:-/tmp}/hw-mixer-tools}
mkdir -p "$OUT"
CFLAGS="-O2 -I$MP2/src/sw -I$MP2/src/sw/it"

cc $CFLAGS "$HERE/it_hw_compare.c" \
   "$MP2/src/sw/it/it_parser.c" "$MP2/src/sw/it/it_player.c" \
   "$MP2/src/sw/fastmix.c" -lm -o "$OUT/it_hw_compare"
cc $CFLAGS "$HERE/same_state.c" \
   "$MP2/src/sw/it/it_parser.c" "$MP2/src/sw/it/it_player.c" \
   "$MP2/src/sw/fastmix.c" -lm -o "$OUT/same_state"

if [ "${DEBUG:-0}" = 1 ]; then
  cc $CFLAGS -DDEBUG_COMPARE "$HERE/it_hw_compare.c" \
     "$MP2/src/sw/it/it_parser.c" "$MP2/src/sw/it/it_player.c" \
     "$MP2/src/sw/fastmix.c" -lm -o "$OUT/it_hw_compare_debug"
fi
echo "built: $OUT/it_hw_compare $OUT/same_state"
