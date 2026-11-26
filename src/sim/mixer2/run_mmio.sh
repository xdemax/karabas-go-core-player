#!/bin/sh
set -e
cd "$(dirname "$0")"
verilator --cc --exe --build -O2 -Wno-fatal \
  ../../rtl/sound/hw_mixer2/mixer_tdm_bram.v ../../rtl/sound/hw_mixer2/mixer_mmio.v tb_mmio.cpp \
  -o tb_mmio --top-module mixer_mmio >/dev/null
./obj_dir/tb_mmio
