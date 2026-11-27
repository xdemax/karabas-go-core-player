#!/bin/sh
# XM driver trace (src/sw/host/xm_hw_trace.c) through the real mixer:
# MMIO window + TDM core + line cache + arbiter + SDRAM model, all in Verilator.
#   src/sw/host/run_xm_hw_trace.sh song.xm song.xmt 3
#   src/sim/mixer2/run_xm_trace.sh song.xmt song_hw.wav
set -e
cd "$(dirname "$0")"
verilator --cc --exe --build -O2 -Wno-fatal \
  ../../../modules/rtl/mem/kg_sdpram.v \
  ../../rtl/sound/hw_mixer2/mixer_tdm_bram.v \
  ../../rtl/sound/hw_mixer2/mixer_mmio.v \
  ../../rtl/sound/hw_mixer2/mixer_line_cache.v \
  ../../rtl/sound/hw_mixer2/mixer_sdram_arbiter.v \
  ../../rtl/sound/hw_mixer2/mixer_with_cache.v \
  tb_xm_trace.cpp \
  -o tb_xm_trace --top-module mixer_with_cache >/dev/null
./obj_dir/tb_xm_trace "$@"
