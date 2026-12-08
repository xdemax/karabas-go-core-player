# Design notes

## The board and the pins (Mini G, rev.G / G2)

The core is built for the **Go**, **Mini** and **Mini G** (`core.json` has all three boards); the Mini bitstream was added in 1.1b but has not been tested on hardware yet. The Mini G top is
the menu core's Mini G top with the SPI bus of the VDAC32 shield taken from the MCU pass-through.
The Go top uses the VGA DAC, the same SPI master for SD2, the 32 MB SDRAM and the PCM5102; it does
not use the FT812 or the ESP32-S3 shield.

| Signal | FPGA pin | In the core |
|---|---|---|
| `ESP32_SPI_CS_N` | K5 (`UBUS_26`) | CS 3 of the SPI master |
| `FT_SPI_SCK` / `FT_SPI_MOSI` / `FT_SPI_MISO` | E11 / B15 / E12 | the shared bus of the FT812 and the ESP32 (the SPI master; the FT812 stays deselected) |
| `FT_SPI_CS_N` | F12 | CS 1 of the SPI master (always high while the player runs; the firmware may take the bus while `FT_SPI_ON`) |
| `SD_CS_N` / `SD_DI` / `SD_DO` / `SD_CLK` | L4 / L7 / M7 / L8 | the SD2 slot: CS 0 and the same SPI master |
| `ESP32_PCM_*` | R2 / R1 / K6 | not used: the module's I2S goes outside the FPGA |

The MCU's SD2 pass-through is disabled (`ENABLE_SD2(0)`): the card's clock, MOSI and CS come from the
SPI master, not from `MCU_SCK`. The MCU keeps its own SPI link (`MCU_*`), the HID/OSD/loader and the
RPC mailbox. This is the TS-Conf way: the core owns the FPGA card; the firmware is not involved.

SD1 (the card of the RP2040) is not wired to the FPGA. The core reaches it through the **stock file
loader** of the firmware (the same `FL` item the C64 / NES / Sega cores use): no firmware change,
no service of our own.

## SPI master (`rtl/spi/spi_master.v`)

Mode 0, MSB first, one byte a write, CS held by a register so a command or a block has no gaps that
matter. SCK = 75 MHz / (2 x (DIV + 1)): 12.5 MHz (`DIV` 2) for the data, 399 kHz (`DIV` 93) for the
SD init. The byte received with the last written one is in `rdat`; `busy` is low when it is valid.

MMIO (`menu_soc`, uncached at 0x80000000):

| Offset | Register |
|---|---|
| 0x50 | W: the byte to send (starts a transfer); R: bit 8 busy, 7..0 the answer |
| 0x54 | W/R: CS, active low: bit 0 SD2, 1 FT812, 2 spare, 3 ESP32 |
| 0x58 | W/R: the half period of SCK in clocks |

## SD2

SD SPI mode 0: CMD0, CMD8 (v2), ACMD41 with HCS, CMD58 (CCS), CMD16 for the byte-addressed cards;
CMD17 / CMD18 for reads (CMD12 ends a multi-block read). FatFs R0.15 (`src/sw/fatfs`, LFN UTF-8,
one volume) with `src/sw/diskio.c`: drive 0 is SD2. The player is read only. `GET_SECTOR_COUNT` is
not implemented (the card's capacity is not read; nothing needs it).

`FF_LBA64` is **1**: GPT-partitioned cards mount (FatFs R0.15 reads the GPT and the protective MBR);
MBR cards are read as before. exFAT is on (`FF_FS_EXFAT` 1). The card is addressed by 32 bits
(`diskio.c` refuses a sector above 0xFFFFFFFF).
CRCs are not checked on the card (`CMD59` is not sent; a read ignores the two CRC bytes), so a card
that refuses the CRC mode still works.

The start (`src/sw/sd.c`, the tolerant one of the firmware's `kg_sd.c`, karabas-go-core-ft2 PR #10,
and the fixes of a 2026-12-08 board report): the init runs at 200 kHz (the spec allows 100..400 kHz;
399 kHz was the edge), every command is preceded by an idle byte (N_CR >= 8 clocks, SD spec 7.5);
`CMD0` up to 10 times, each retry after 64 bytes of clocks with CS high (a card still sending a
block of a previous core ends it); `CMD55` and `CMD41` are separate commands (CS released between
them) and an R1 error from either is retried up to 20 times - a card straight out of another core
answers 0x05 / 0x04 first; `ACMD41` until the card leaves idle, up to 2 s; then the transfers go at
12.5 MHz. Every read block is checked against its CRC16, and a block that fails 3 times is read
again at a lower clock (12.5 -> 9.4 MHz, kept until the next init). The data token waits 100 ms,
the `CMD12` busy up to 500 ms. The player does not reset the divider after the first list, and an
unmounted card keeps its message in the status line (the engine version no longer overwrites it).

## SD1: the stock file loader (`FL` item) — off in 1.2

The item is not in `src/core.json` in 1.2: there is no `FL` entry, SD1 music is disabled. The
code below (`sd1.c`, `menu_soc` 0x60..0x6c) is still in the tree and in the RTL, ready for the
item to come back.

`src/core.json` had one OSD item:

```json
{"type": "FL", "name": "SD1 MUSIC", "slot": 1, "extensions": ".mod,.xm,.s3m",
 "dir": "/mods", "hotkey": "Menu+F5"}
```

Menu+F5 (or the OSD, Menu+Esc, then the item) opens the **firmware's** file browser on SD1. The
selected file is sent to the core by the stock file loader: `LINK_LOAD_IOCTL` (LOAD **kind 2**) with
the real size and the extension in the START, then the bytes with `ld_addr` = the offset from 0, then
END. This is the C64 core's `file_slot` / `ld_kind == 2` path.

The SoC (`menu_soc`):

- kind 0 (the ROMs of the core) holds the CPU and writes at the ROM address, as before;
- kind 1 / 2 (the file loader / FL item) writes at `0x080000 + offset` (the buffer up to 0x280000,
  2.5 MB) **while the CPU keeps running**: the SRAM arbiter gives the loader its bytes and the CPU
  what is left; the CPU is not reset (a reset would restart the program — the C64 core does the
  same, it writes the file into the running machine);
- `0x60` R: bit 0 ready, bit 1 too big, bits 3..2 the kind; `0x64` R: the size; `0x6c` R: the
  extension (`"mod"`, `"xm"`, `"s3m"` as ASCII); `0x68` W: acknowledge.

The program would poll 0x60, take the format from the extension (or the signature if there is no
extension) and stream the file from `0x080000`. In 1.2 `player.c` does not do this: `sd1.c` has
the bare register access and nothing calls it.
The file name is not sent by the loader: the firmware's browser shows it, the core shows the size.

## ESP32-S3 streaming — removed in 1.2

The early design streamed `.mod` / `.xm` / `.s3m` to an ESP32-S3 module (SPI slave, `WRBUF` /
`WRDMA` / `WR_DONE`, `MOD_STREAM_LOAD` 0xAC, `TRACK_PLAY` 0xA1 ...). It is gone: every format now
plays on the VexRiscv and the FPGA. The ESP32 CS (`SPI_CS_ESP`, bit 3 of the SPI master) is still
wired on the Mini G top but the core never asserts it. The old command list, for reference:

| Command | Code | Use |
|---|---|---|
| `WRBUF` | 0x01 | write registers from an address |
| `RDBUF` | 0x02 | read registers |
| `WRDMA` | 0x03 | a chunk to the module (the header is `03 00 FF`) |
| `WR_DONE` | 0x07 | end of the chunk (one byte) |
| `GET_VER` | 0x02 | API and version |
| `MOD_STREAM_LOAD` / `XM` / `S3M` | 0xAC / 0xAB / 0xAD | a stream chunk: `DATA_SIZE` (3..6) and `DATA_OFFSET` (7..10) |
| `TRACK_PLAY` | 0xA1 | play the handle (0x0B) |
| `TRACK_STOP` | 0xA2 | stop |
| `DELETE_OBJECT` | 0xE3 | free the module's PSRAM |

A command is executed when CS is released; the registers from 0 are written in one WRBUF:
`cmd, 0 (STATUS reset), params...`.

Stream load of a 4 KB chunk (the firmware's `tracker_stream_*`):

1. First: `DATA_SIZE` = min(4096, (size + 3) & ~3), `DATA_OFFSET` = the file size. Every next one:
   `DATA_OFFSET` = 0 and `DATA_SIZE` = the same chunk size (or the rounded remainder for the last).
2. The module sets `STATUS = DATA_M2S`; the core reads the requested offset / size from the
   registers (3..10), reads that many bytes of the file (padding the tail to 4 bytes), sends them by
   `WRDMA` and ends with `WR_DONE`.
3. `STATUS = READY` means the next chunk; after the last one `OBJ_HANDLE` has the tracker context.
4. `TRACK_PLAY` with the handle starts it; `STATUS = READY` when the player is running.

The module had no volume / pause / position commands in that firmware (`+++` in its `cmd` list), so
the core had only load / play / stop / delete. This whole path is dead code in 1.2 and is kept only
as a reference for a future hardware module.

## Limits

- Go, Mini and Mini G are built; the Mini bitstream is not hardware-tested yet. The Go has no LED matrix
  and no ESP32-S3 shield. STM, S3M and IT are played by native FPGA engines; SID runs a 6502 in
  the core program and an 8580 in the FPGA. All sample data lives in the 32 MB SDRAM.
- SD2 is read by the core. SD1 is **off** in 1.2 (no `FL` item); when back, it is one file at a
  time through the stock loader, up to 2.5 MB at 0x080000, no file name in the core.
- Read only, tracker / AY / SID / MP3 files, no subdirectory shortcuts or settings.
- The card start is the tolerant one of the firmware (CMD0 x10, ACMD41 2 s, the read clock stepping
  down to 9.4 MHz); MBR and GPT cards both mount (`FF_LBA64` 1).
- The progress bar is drawn between chunks; Esc is not read during the transfer (a future BREAK).
