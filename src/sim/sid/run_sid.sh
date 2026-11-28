#!/bin/sh
# Build and run the SID 8580 RTL test.  The chip loads its waveform tables with
# $readmemh("rtl/sound/sid_mister8580/*.hex"), so the run happens from src/.
set -e
here=$(cd "$(dirname "$0")" && pwd)
cd "$here/../.."

verilator --cc --exe --build -O2 -Wno-fatal \
  --top-module sid_top -Mdir sim/sid/obj_sid \
  rtl/sound/sid_mister8580/sid_top.v \
  rtl/sound/sid_mister8580/sid_voice.v \
  rtl/sound/sid_mister8580/sid_envelope.v \
  rtl/sound/sid_mister8580/sid_filter.v \
  rtl/sound/sid_mister8580/sid_tables.v \
  sim/sid/tb_sid.cpp -o tb_sid > sim/sid/build.log 2>&1 || {
    tail -30 sim/sid/build.log; exit 1; }
sim/sid/obj_sid/tb_sid "$@"
