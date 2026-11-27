#!/bin/sh
# Trace of the XM hardware-mixer driver: per tracker tick it records the eight
# state words of all 32 slots and the expanded sample arena, for the Verilator
# playback in src/sim/mixer2/tb_xm_trace.cpp.
#   src/sw/host/run_xm_hw_trace.sh song.xm out.xmt [seconds]
set -e
cd "$(dirname "$0")/.."
cc -O2 -DHOST -DIT_HW_MIX=1 -DXM_HOST_TRACE -w -I. -Ifatfs -o host/xm_hw_trace host/xm_hw_trace.c
./host/xm_hw_trace "$@"
