# Host tools

Both tools link the real IT parser/replayer and `fastmix.c` from `musicplayer2`.
They do not need the FPGA, Verilator or the board.

## `same_state`

```
same_state module.it [seconds]
```

Runs one replayer. At every tracker tick it takes the voice state (`pos`, `step`,
gains, loop, ping-pong, ramp) and renders the same `frames` twice:

- `fm_mix` (the software path);
- the C model of `mixer_tdm_bram.v` (16-bit, Q7.8 gains, PP reflection, `s1=s0`).

Prints `corr`, RMS and diff RMS. This is the cleanest check of the mixer maths:
there is no driver, no seek and no commit path.

## `it_hw_compare`

```
it_hw_compare module.it prefix [seconds]
```

Runs two replayers in lockstep:

- software: `fm_mix`;
- hardware: a model of the driver (`it_hw_build`/seek/shadow/commit diff) feeding the
  C model of the mixer.

Writes `prefix_sw.wav` and `prefix_hw.wav` and prints RMS/corr/best lag.

Options:

- `-DNORAMP` — disable ramps on both sides (isolates gain/loop bugs from the
  63-vs-960-frame ramp difference).
- `-DDEBUG_COMPARE` — print the first driver/HW state divergence and a one-shot
  per-voice solo comparison.

## Build

```
MP2=/path/to/musicplayer2 ./build.sh /tmp/research_bin
DEBUG=1 MP2=... ./build.sh /tmp/research_bin   # also builds *_debug
```

## Limits

- No cache/SDRAM stalls; use the RTL tests in `musicplayer2/src/sim/mixer2` for
  those.
- No track transitions or soft-reset.
- The C model is verified against the RTL by `tb_golden.cpp`, including PP, but it is
  not a replacement for synthesis/timing.
