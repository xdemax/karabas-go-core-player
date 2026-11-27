#!/bin/sh
# core + line cache + SDRAM arbiter as the synthesis top mixer_with_cache (M3b-0):
# golden frames through the cache (cold forward, preloaded loop/reverse) and a
# hold-last frame on a mid-sample demand miss.
set -e
cd "$(dirname "$0")"
verilator --cc --exe --build -O2 -Wno-fatal \
  ../../../modules/rtl/mem/kg_sdpram.v \
  ../../rtl/sound/hw_mixer2/mixer_tdm_bram.v \
  ../../rtl/sound/hw_mixer2/mixer_mmio.v \
  ../../rtl/sound/hw_mixer2/mixer_line_cache.v \
  ../../rtl/sound/hw_mixer2/mixer_sdram_arbiter.v \
  ../../rtl/sound/hw_mixer2/mixer_with_cache.v \
  tb_core_cache.cpp \
  -o tb_core_cache --top-module mixer_with_cache >/dev/null
./obj_dir/tb_core_cache
