# XM: перенос с libopenmpt 0.8.10 — чек-лист

Правило: пункт считается закрытым только когда есть
(1) ссылка на код эталона `файл:строка`, (2) правка, (3) кейс в
`src/sw/host/xm_effects/`, (4) коммит. Метрики треков — контроль, а не источник задач.

Эталон: libopenmpt 0.8.10 через C API (`src/sw/host/ref_render.c`).  Харнесс
берёт библиотеку из системы; другую сборку можно указать через
`LIBOPENMPT_PREFIX=<prefix>` (например, собранный из тега `libopenmpt-0.8.10`).
Версия печатается в начале прогона харнесса.

## Статус (обновлять при закрытии пункта)

Обозначения: `=` совпадает (подтверждено чтением), `≈` совпадает в обычных
случаях и расходится в квирках, `≠` расходится, `—` не реализовано.

### A. Загрузка (Load_xm.cpp, XMTools.cpp)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| A1 | Load_xm.cpp:611-700 | детект трекера (verFT2Clone/verNewModPlug/verPlayerPRO/verConfirmed) | `X.det_*` в `parse_xm` (имя + размер заголовка + null в названии + reserved/pan/finetune сэмплов) | = |
| A2 | Load_xm.cpp:1045-1056 + Sndmix.cpp:2556 | MixLevels: sqrt-пан FT2, линейный пан для Compatible, Original = линейный ×2/3; при Original все FT2-квирки выключены | `X.mix_mode`/`X.ft2` в `chan_update_vol` + гейты квирков | = |
| A3 | Load_xm.cpp:713-716 | пустой список ордеров → ордер 0 | `X.empty_orders` в `parse_xm` | = |
| A4 | Load_xm.cpp:240-330 | rows clamp 1024, packedSize=0 → пустой, усечённые ячейки = 0 | rows clamp + `read_cell` | = |
| A5 | Load_xm.cpp:900-940 | XM < 0x0104: паттерны после инструментов, rows = байт+1 (1.02) | `xm_read_patterns`, `old_xm` в `parse_xm`, `xm_finish_sample` | = |
| A6 | Load_xm.cpp:1045-1100 | extended properties влияют на детект | не читаем | ≠ (через A1/A2) |
| A7 | XMTools.cpp:370-415 | 16-bit/8-bit, stereo split, loop/ping-pong, pan, finetune, relnote | есть | = |
| A8 | XMTools.cpp:419-432 + SampleIO.cpp:142 | ADPCM (0xAD): 16-байтная таблица + нибблы, 4 бита | `xm_adpcm_decode` (скретч 4 КБ; длиннее — сэмпл отбрасывается) | = |
| A9 | XMTools.cpp:126-175 | огибающие: 12 точек, флаги, sustain/loop | есть | = |
| A10 | Sndmix.cpp:1280-1310 | kFT2EnvelopeEscape | `env_value/env_next` (esc) | = |
| A11 | Sndmix.cpp:1290 | kFT2PanSustainRelease | sustain clamp в `env_value/env_next` | = |
| A12 | XMTools.cpp:221-227 | autovibrato type/sweep/depth/rate | есть | = |
| A13 | Load_xm.cpp:760-800 | пустой инструмент 33 байта, isz<29, isz=0→263 | есть | = |
| A14 | XMTools.cpp:259-272 | keymap: невалидный слот после remap = слот 0 | `ins_sample` | = |
| A15 | XMTools.cpp:178-199 | fadeOut, autovib в инструменте | есть | = |

### B. Нота/инструмент (Snd_fx.cpp NoteChange/InstrumentChange)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| B1 | Snd_fx.cpp:6662-6750 | GetPeriodFromNote: linear/Amiga, finetune&~7, clamp | есть | = |
| B2 | Snd_fx.cpp:6752-6790 | GetFreqFromPeriod: XMLinearTable + FT2-октава | есть | = |
| B3 | Sndmix.cpp:2268 | clamp периода 1..31999 (l), 16-bit wrap | есть | = |
| B4 | Snd_fx.cpp:1958-2190 | kFT2Transpose: вне диапазона нота игнорируется | `do_note_cell` | = |
| B5 | Snd_fx.cpp:1560-1660,1830-1950 | InstrumentChange: keymap, vol reload, pan, envelopes | ≈ | ≈ |
| B6 | Snd_fx.cpp:1855-1875 | porta+instr: keyoff/notefade сбросить | `do_note_cell` | = |
| B7 | Snd_fx.cpp:1968-1995 | нота без инструмента: vol/pan/env не трогать | так же | ≈ |
| B8 | Snd_fx.cpp:1972-1990 | инструмент без ноты на пустом канале не стартует | `do_note_cell` | = |
| B9 | Snd_fx.cpp:1663-1680 | nVolume из сэмпла, SMP_NODEFAULTVOLUME | есть | = |
| B10 | Snd_fx.cpp:1692-1705 | pan сэмпла только при bUpdVol | есть | = |
| B11 | Snd_fx.cpp:3024-3065 | K00 глотает ноту; note-off без env = cut, с env = release | ≈ | ≈ |
| B12 | Snd_fx.cpp:3050-3058 | note-off + vol column/instr не режет (+ kFT2ReloadSampleSettings) | `do_note_cell` (has_inst/has_vol) | = |
| B13 | Sndmix.cpp:1380-1400 | fade -= fade*2/тик, тихая точка → stop | есть | = |
| B14 | Snd_fx.cpp:5304 | E1/E2/E5/E6/E9/EA/EB/EC/ED/EE + E3 glissando | E3 нет | ≈ |
| B15 | Snd_fx.cpp:4915 | Vibrato: depth*4, memory, waveform | есть | = |
| B16 | Snd_fx.cpp:5235 + Sndmix.cpp:916 | tremolo depth*4, дельта /32 | `tremolo_tick:791` (/128 в шкале 0..64) | = |
| B17 | Sndmix.cpp:930-950 | kFT2MODTremoloRampWaveform | `tremolo_tick:791` | = |

### C. Эффекты (Snd_fx.cpp ProcessEffects/TickEffects)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| C1 | Sndmix.cpp:1457-1610 | FT2 arpeggio от текущего периода, clamp 108 | `chan_tick:1200`, `note_from_period` | = |
| C2 | Snd_fx.cpp:4337/4410 | 1xx/2xx память ±4*param | есть | = |
| C3 | Snd_fx.cpp:4740-4870 | 3xx: dest, kFT2PortaTargetNoReset, portaTargetReached | `do_note_cell:660`, `tone_porta:700` | = |
| C4 | Snd_fx.cpp:4859 | kFT2PortaResetDirection | `tone_porta:700` | = |
| C5 | Snd_fx.cpp:5034 | VolumeSlide: ниббл-приоритет, память | есть | = |
| C6 | Snd_fx.cpp:5108 | PanningSlide | есть | = |
| C7 | Snd_fx.cpp:4950 | Panning 0..255, Pan4bit для E8 | есть | = |
| C8 | Snd_fx.cpp:6575 | GlobalVolSlide ±4*param | есть | = |
| C9 | Snd_fx.cpp:6379/6333 | KeyOff/NoteCut | ≈ | ≈ |
| C10 | Snd_fx.cpp:6032-6230 | RetrigNote: счётчик, память нибблов, retrigTable | `retrig_xm:762` + память в `run_effect` | = |
| C11 | Sndmix.cpp:971 | ProcessTremor (0x80/0xC0) | есть | = |
| C12 | Snd_fx.cpp:5896-5970 | SampleOffset: param<<8, вне длины → nPeriod=0 | ≈ | ≈ |
| C13 | Snd_fx.cpp:5650-5745 | kFT2OffsetMemoryRequiresNote (vol-col offset) | нет vol-col offset | ≈ |
| C14 | Snd_fx.cpp:5650-5745 | kFT2ST3OffsetOutOfRange | есть | = |
| C15 | Snd_fx.cpp:3186-3200, 6511 | kFT2PatternLoopWithJumps, E6x по каналу, kFT2LoopE60Restart | `xchan_t.loop_row/loop_cnt`, `next_row` | = |
| C16 | Snd_fx.cpp:2911-2945 | kFT2VolColDelay/OutOfRangeDelay/PortaDelay | ≈ | ≈ |
| C17 | Snd_fx.cpp:3400-3540 | volume column + kFT2VolColMemory (D0 с нулём → pan 0) | `apply_volume_column:567` | = |
| C18 | Snd_fx.cpp:3560-3600 | Cxx set volume | есть | = |
| C19 | Snd_fx.cpp:3830-3930 | G/H/L/K/X1x/X2x | есть | = |
| C20 | Snd_fx.cpp:4337-4470 | E1x/E2x/X1x/X2x отдельная память | есть | = |
| C21 | Snd_fx.cpp:3448 | kFT2VolColMemory | есть | = |
| C22 | Snd_fx.cpp:3126 | kFT2Tremor: инструмент сбрасывает tremor | есть | = |
| C23 | Snd_fx.cpp:3024-3035 | kFT2KeyOff: Kxx по тику, K00 | ≈ | ≈ |
| C25 | Sndmix.cpp:2126-2139 | длина тика считается после эффектов строки, Fxx в строке 0 действует на первый тик | `tick_arm()` после `parse_row()` в `fpga_xm_start`, кейс в `xm_test.c` | = |
| C24 | Snd_fx.cpp:3519-3534 | kFT2VolColVibrato | есть | = |

### D. Микшер (Fastmix.cpp, Sndmix.cpp)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| D1 | Fastmix.cpp:79-300 | bidi: точное отражение | есть | = |
| D2 | Fastmix.cpp:79-300 | forward lookahead-заворот | есть | = |
| D3 | Sndmix.cpp:2520-2580 | FT2 pan law, уровень 1.5 | есть | = |
| D4 | Sndmix.cpp:1977-2035 | ProcessRamping: 5 мс, не рамить из тишины | `chan_update_vol:1125` (vramp + fast/tick) | = |
| D5 | Fastmix.cpp:420-560 | интерполяция 8-tap | линейная | ≠ (осознанно) |
| D6 | MixerLoops.cpp:115 (EndChannelOfs), Fastmix.cpp:475 | end-of-sample nLOfs/nROfs: последнее значение затухает, а не обрывается | `ofs_decay` + `ofs_l/ofs_r` в `mix`, `mix_slow` | = |
| D7 | Sndfile.cpp:1875-1883 | Classic tick = muldiv (trunc) | есть | = |
| D8 | Sndfile.cpp:1237-1280 | kFT2VolumeRamping только version>=0x0104 | `X.ramping` в `parse_xm` | = |
| D9 | Fastmix.cpp:360-560 | стерео-сэмплы L/R | есть | = |
| D10 | Sndfile.cpp:604 | панорама канала по умолчанию 128 | есть | = |

## Порядок закрытия

1. A1/A2/A3/A4/A6 (детект + mix levels + мелочи загрузки).
2. A14, B4, B6, B8, B12 (keymap/нота/инструмент).
3. B16, B17, C1, C3, C4, C10, C15, C17 (эффекты).
4. A10, A11, D4, D6, D8 (огибающие-квирки, микшер).
5. Контроль: 6 треков, харнесс, `xm_test`, `xm_hw_test`, обе сборки.

## Как проверять

- Харнесс: `sh src/sw/host/xm_effects/run_effects.sh` (75 кейсов)
- Наш рендер: `host/render_xm song.xm out.wav 15` (`XM_SOLO=<n>`, `XM_TRACE_CH=<n>`)
- Эталон: `host/ref_render song.xm out.wav 15` (libopenmpt API; `REF_IL` — фильтр)
- Корреляция: `corr ours.wav ref.wav <sec> <maxlag>` (сборка — `cc -O2 -o corr
  corr.c -lm`, исходник в `src/sw/host/corr.c` при наличии)
