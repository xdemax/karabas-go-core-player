#!/bin/sh
# the host test of the S3M hardware-mixer state words (s3m_fpga.c with IT_HW_MIX=1)
set -e
cd "$(dirname "$0")/.."
cc -O1 -g -DHOST -DIT_HW_MIX=1 -ffunction-sections -fdata-sections -Wl,--gc-sections \
   -Wall -Wno-unused-function -Wno-unused-but-set-variable -I. -Ifatfs -o host/s3m_hw_test host/s3m_hw_test.c
./host/s3m_hw_test
