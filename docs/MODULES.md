# Modules: the player and the formats

## The audio path: one output mixer, one analyzer

Every format is a **source of stereo samples** only. The sources are:

- `mod_fpga.c` / `xm_fpga.c` — their own sample mixers;
- `s3m_fpga.c` / `stm_fpga.c` / `it_fpga.c` — via the fixed-point `fastmix.c` (and the hardware
  voice mixer of `menu_soc` for their sample data);
- `ay_fpga.c` + `ay_engine` — a libayfly replayer followed by the software YM2149
  synthesizer (PT1/PT2/PT3, STC, ASC, PSC, SQT, STP, VTX, PSG);
- `sid_fpga.c` + `sid_cpu.c` — the CPU runs the 6502; the 8580 in the FPGA writes the output FIFO
  on its own tick (as the AY pair does), the CPU only reads the tap for the levels/analyzer;
- `mp3_fpga.c` — the Helix decoder, resampled to 48 kHz by `resample.c`.

They all feed `mixer_write()` (`sw/mixer.c`). The output mixer owns:

- the output low-pass filter (two-pole, 12 kHz at 48 kHz, to remove the square-wave
  "sand" of AY modules);
- the one and only `analysis_push()` feed for the spectrum analyzer;
- the write to the 48 kHz audio FIFO (`audio_write()`).

Format engines must not call `audio_write()` or `analysis_push()` themselves and must
not contain their own level-meter/spectrum code. The UI reads the common `fmt_audio_t`
and draws the common analyzer; it does not know which format is playing. The AY
software synthesizer is driven by the FIFO free space, so its tempo cannot depend on
GUI redraw timing.

The core is split into a player, format modules and playback engines:

```
player.c        the GUI, the file list (SD2), the keys, the progress, the status
  |
  +-- fmt.c     the registry: by extension / by the first bytes -> a fmt_module_t
  |     |
  |     +-- formats/mod.c  -> mod_fpga.c    the ProTracker player on the VexRiscv
  |     +-- formats/xm.c   -> xm_fpga.c     the FastTracker II player on the VexRiscv
  |     +-- formats/pt3.c  -> ay_fpga.c     the YM2149 register stream (PT3)
  |     +-- formats/pt2.c  -> ay_fpga.c     the YM2149 register stream (PT2)
  |     +-- formats/stc.c  -> ay_fpga.c     the YM2149 register stream (STC)
  |     +-- formats/ay_more.c -> ay_fpga.c  PT1/ASC/PSC/SQT/STP/VTX/PSG
  |     +-- formats/s3m.c  -> s3m_fpga.c    the Scream Tracker 3 player
  |     +-- formats/stm.c  -> stm_fpga.c    the Scream Tracker 2 player
  |     +-- formats/it.c   -> it_fpga.c     the Impulse Tracker player
  |     +-- formats/sid.c  -> sid_fpga.c    PSID/RSID: a 6502 (sid_cpu.c) + the 8580 in the FPGA
  |     +-- formats/mp3.c  -> mp3_fpga.c    the Helix fixed-point MP3 decoder (software)
  |     |                     fpga.c        the shared engine dispatcher (which player is active)
  |     |                     fastmix.c     the fixed-point voice mixer of S3M/STM/IT
  |
  +-- src.c     a play_src_t: a FatFs file, or bytes already in memory
  +-- sd1.c     the SD1 file of the stock file loader (menu_soc 0x60 / 0x64 / 0x6c / 0x68);
  |             not used in 1.2: there is no FL item in core.json, SD1 music is off
  +-- mixer.c   the one output mixer: filter + analyzer + FIFO
  +-- analysis.c the spectrum analyzer (bands / VU) of that one feed
  +-- audio.c   the 48 kHz stereo FIFO (menu_soc 0x70 / 0x74)
  +-- playlist.c user playlists (`.ayl`, `.m3u`): a list of track paths shown as a directory
  +-- player_info.c the title, the position and the load progress of the UI
  +-- rpc.c     calls to the firmware over the link v2 RPC mailbox
```

The player does not know a format or an engine: it asks `fmt_by_ext()` (the file name) or
`fmt_by_head()` (the first 1 KB), calls `module->play(&src, size, progress)`, and shows
`module->error()` on a failure. The list is filtered by `fmt_supported()`. The main loop calls
`fmt_service()` (the active engine mixes into the audio FIFO) and `fmt_active()` /
`fmt_finished()` (the song is still playing / played its order list once).

An engine stages its file in the SDRAM itself (`SDRAM_BASE` 0x10000000, up to 32 MB): the SD2
file is read there, or an SD1 file is already there when the loader exists. The small SRAM
buffer at 0x080000 is legacy (`sd1.c`, off in 1.2). All engines mix on the CPU: S3M / STM / IT
share the fixed-point mixer of `fastmix.c` and then call `mixer_write()` like the rest.

## The interfaces (`fmt.h`, `src.h`, `audio.h`)

```c
typedef struct {          // src.h: a FIL on SD2 or the bytes already in memory
  FIL *f;
  const uint8_t *mem;
} play_src_t;             // src_read(): n bytes at an offset

typedef struct {
  const char *id;       // "mod"
  const char *ext;      // "mod" (lowercase, no dot)
  int (*detect)(const uint8_t *head, uint32_t len);
  int (*play)(const play_src_t *src, uint32_t size, play_progress_t progress);
  const char *(*error)(void);
} fmt_module_t;

typedef struct {                  // fmt.h: what the UI shows about the song
  int channels, samples, order, pattern, row, song_len, speed, bpm;
  uint32_t size;
} fmt_info_t;

typedef struct {                  // the one analyzer/level feed of the output mixer
  int32_t level_l, level_r, peak_l, peak_r;
  uint8_t bands[FMT_BANDS];       // 32
  uint8_t vu[FMT_CHANNELS];       // 64
  int volume, paused;
} fmt_audio_t;

typedef struct {
  const char *name;                 // "FPGA"
  int (*init)(void);
  int (*stop)(void);
  const char *(*version)(void);
  const char *(*error)(void);
  void (*service)(void);            // the main loop: mix into the FIFO
  int (*active)(void);              // still playing
  const char *(*title)(void);
  int (*position)(uint32_t *cur, uint32_t *total);
  void (*info)(fmt_info_t *o);
  void (*audio)(fmt_audio_t *o);
  int (*get_volume)(void);
  int (*set_volume)(int v);
  int (*pause)(int on);             // -1 toggles
  const char *(*warning)(void);     // a compatibility note for the panel, or NULL
  int (*seek)(int32_t delta_s);     // relative seek, -1 unsupported
} play_engine_t;
```

`play` starts the playback: the FPGA engine returns at once and mixes in `service`. The output of
`play` is 0 or an error code; the module's `error()` has the text. The registry is `fmt_modules[]`
in `fmt.c`; `fpga.c` is the single engine of 1.2 and dispatches `service` / `active` / `info` to
the player that is running.

## Add a format

1. Write the decoder/mixer like `mod_fpga.c` (a tracker engine) or `mp3_fpga.c` (a decoder on the
   CPU): the file is streamed from the SD2 `FIL` into the SDRAM (`SDRAM_BASE`) by the engine.
2. `formats/foo.c` exposes a `fmt_module_t` with `detect()`, `play()` and `error()`.
3. `fmt.h`: `extern const fmt_module_t fmt_foo;`
4. `fmt.c`: add `&fmt_foo` to `fmt_modules[]`; `fpga.c` gets `active` / `finished` / `service` /
   `info` / `audio` branches for the new player.
5. `src/sw/Makefile`: add the format and its engine sources to `SRCS` (a whole decoder tree like
   Helix goes to its own list, `HELIX_SRCS`).
6. `make -C src/sw`, then `cd src && make go` (and `make minig`); the bitstream is unchanged.
7. When the SD1 `FL` item is back in `src/core.json`, its `extensions` needs the new `foo` too
   (the firmware's file browser filters the list by it). With SD1 off there is nothing to do.

## Add a format on the FPGA

1. Write the decoder/mixer in the SRAM, like `mod_fpga.c`, and stage the file in the SDRAM.
2. The format module's `play` starts it; `fpga_engine.service` mixes into the audio FIFO.
3. Add the format to the registry and the Makefile as above. No firmware change.

## A different engine

Add a `play_engine_t` and the format modules of that engine. Add the engine to `engines[]` in
`fmt.c`; the player initializes all and shows the first one's name / version. The FPGA engine is
the only one in the current build: every player (MOD/XM/S3M/STM/IT/SID/MP3/AY) is a branch of its
dispatcher in `fpga.c`. There is no ESP32-S3 engine any more (removed in 1.2).

## The audio FIFO (`menu_soc` 0x70 / 0x74)

- `0xc0` W: one AY write `{ reset, 3'b0, chip, reg[3:0], data[7:0] }` to the two YM2149s;
  `0xc4` W: bit 0 on (the RTL pair drives the output), bits 15..8 volume 0..64.
- `0x70` W: one stereo sample `{ L[15:0], R[15:0] }`; `0x74` R: the free entries of the FIFO (8191
  usable of the 8192-deep BRAM: the 13-bit pointers cannot tell 8192 from 0, so one slot stays
  empty). The FIFO pops at 48 kHz (`aud_l/r`, `aud_t`); the top syncs them to `clk_sys` and adds
  them to the ADC and the menu sounds for the PCM5102 DAC and HDMI. The AY pair and the SID 8580
  bypass the FIFO and are sampled directly into the same 48 kHz output.
- The active engine's service fills the FIFO in chunks (`MIX_CHUNK`, 256 samples) from the main
  loop; the GUI and the keys keep running between the chunks. The ~8191 samples (171 ms) hide an
  SD read or a redraw.
  **Never** report the FIFO as free when it is full: the mixer would race ahead of the audio and the
  song would play at fast-forward (the first bug of the player).

## What is not dynamic

The modules are compiled into `player.bin` (the ROM of the `.kg`), not loaded from the SD card. A
dynamic loader would need a position-independent ABI and a jump table; the small player does not
need it. A new format is a new `formats/*.c` + a rebuild of the program (the bitstream stays).

## The current formats

| Module | Extension | Engine | Detect |
|---|---|---|---|
| `mod` | `.mod` | **FPGA** (`mod_fpga.c`) | `M.K.` / `M!K!` / `4CHN` ... at 1080 |
| `xm` | `.xm` | **FPGA** (`xm_fpga.c`) | `Extended Module: ` at 0 |
| `pt3` | `.pt3` | **FPGA** (`ay_fpga.c`, two YM2149) | `ProTracker 3.` / `Vortex Tracke` at 0 |
| `pt2` | `.pt2` | **FPGA** (`ay_fpga.c`, two YM2149) | ProTracker 2 header |
| `stc` | `.stc` | **FPGA** (`ay_fpga.c`, libayfly) | Sound Tracker header |
| `pt1` | `.pt1` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `asc` | `.asc` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `psc` | `.psc` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `sqt` | `.sqt` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `stp` | `.stp` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `vtx` | `.vtx` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `psg` | `.psg` | **FPGA** (`ay_fpga.c`, libayfly) | extension |
| `s3m` | `.s3m` | **FPGA native** (`s3m_fpga.c`, `fastmix.c`) | `SCRM` at 0x2c |
| `stm` | `.stm` | **FPGA native** (`stm_fpga.c`, `fastmix.c`) | type 2 at 0x1d, version 2.x at 0x1e |
| `it` | `.it` | **FPGA native** (`it_fpga.c`, `fastmix.c`) | `IMPM` at 0 |
| `sid` | `.sid` | **FPGA** (`sid_fpga.c` + `sid_cpu.c`, 8580) | `PSID` / `RSID` at 0 (else the extension) |
| `mp3` | `.mp3` | **software** (`mp3_fpga.c`, Helix) | ID3 / MPEG sync |

S3M / STM / IT share the fixed-point mixer of
`fastmix.c`; their file and sample memory is the SDRAM. SID runs a 6502 (`sid_cpu.c`, illegal
opcodes and BCD) on the VexRiscv and writes the 8580 registers in the FPGA; a track loop is found
from the register stream, otherwise a 3-minute estimate is used. MP3 is a software Helix decoder
(the file is staged in the SDRAM, decoded frame by frame, resampled to 48 kHz); it is
experimental and hidden from the start screen.
