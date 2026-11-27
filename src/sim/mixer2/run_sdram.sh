#!/bin/sh
# mixer + line cache + arbiter + the REAL player_sdram controller + an SDRAM model
# (CAS latency 2, tRCD/tRP, refresh, CTI 010 = 8 words): frames must still match the
# golden model when the samples come out of the memory through real bursts.
set -e
cd "$(dirname "$0")"
verilator --cc --exe --build -O2 -Wno-fatal \
  ../../../modules/rtl/mem/kg_sdpram.v \
  ../../rtl/sound/hw_mixer2/mixer_tdm_bram.v \
  ../../rtl/sound/hw_mixer2/mixer_mmio.v \
  ../../rtl/sound/hw_mixer2/mixer_line_cache.v \
  ../../rtl/sound/hw_mixer2/mixer_sdram_arbiter.v \
  ../../rtl/sound/hw_mixer2/mixer_with_cache.v \
  ../../rtl/soc/player_sdram.v \
  sdram_model.v tb_sdram_top.v tb_sdram.cpp \
  -o tb_sdram --top-module tb_sdram_top >/dev/null
./obj_dir/tb_sdram
