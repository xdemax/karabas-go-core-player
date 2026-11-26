#!/bin/sh
# build and run the golden check of the TDM mixer
set -e
cd "$(dirname "$0")"
verilator --cc --exe --build -O2 -Wno-fatal \
  ../../rtl/sound/hw_mixer2/mixer_tdm_bram.v tb_golden.cpp \
  -o tb_golden --top-module mixer_tdm_bram >/dev/null
./obj_dir/tb_golden
