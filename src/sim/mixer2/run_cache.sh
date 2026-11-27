#!/bin/sh
# line cache (hit/miss, hold-last, 8-word/32-byte prefetch, fill watchdogs) and
# SDRAM arbiter (audio priority, no CPU starvation, watchdogs) of the TDM mixer, M3a
set -e
cd "$(dirname "$0")"
verilator --cc --exe --build -O2 -Wno-fatal \
  ../../../modules/rtl/mem/kg_sdpram.v \
  ../../rtl/sound/hw_mixer2/mixer_line_cache.v \
  ../../rtl/sound/hw_mixer2/mixer_sdram_arbiter.v \
  tb_cache_top.v tb_cache.cpp \
  -o tb_cache --top-module tb_cache_top >/dev/null
./obj_dir/tb_cache
