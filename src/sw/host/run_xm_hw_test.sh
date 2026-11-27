#!/bin/sh
# the host test of the XM hardware-mixer state words (xm_fpga.c with IT_HW_MIX=1)
set -e
cd "$(dirname "$0")/.."
cc -O1 -g -DHOST -DIT_HW_MIX=1 -ffunction-sections -fdata-sections -Wl,--gc-sections \
   -Wall -Wno-unused-function -I. -Ifatfs -o host/xm_hw_test host/xm_hw_test.c
./host/xm_hw_test
