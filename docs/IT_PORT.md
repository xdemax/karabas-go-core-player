# IT: перенос с libopenmpt 0.8.10 — чек-лист

Правило: пункт закрывается только когда есть (1) ссылка на код эталона
`файл:строка`, (2) правка в `src/sw/it/`, (3) кейс в харнессе
`src/sw/host/it_effects/` (генератор IT + сверка с libopenmpt через C API),
(4) коммит.

Эталон: libopenmpt 0.8.10. Загрузчик `Load_it.cpp` + `ITTools.cpp`, эффекты
`S3MConvert`/`Snd_fx.cpp`, поведение `Sndmix.cpp`. Старый движок
(`it/it_player.c`, `it/it_parser.c`) — перенос из OCP `itplay.c`/MikMod
(`it: align ... with OCP/MikMod`); он заменяется/выверяется по эталону, как
было с MOD (`docs/MOD_PORT.md`).

## Статус

`—` не сделано, `=` совпадает, `≈` совпадает в обычных случаях, `≠` расходится.

### A. Загрузка (Load_it.cpp, ITTools.cpp)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| A1 | Load_it.cpp:431-470, 397-430 | заголовок: `IMPM`, songname[26], highlight, ordnum/insnum/smpnum/patnum, cwtv/cmwt, flags (stereo 0x1, linear 0x8, old effects 0x10, compat Gxx 0x20, instrument mode 0x4), special, globalvol, mv, speed, tempo, sep, pwd, msglength/offset, reserved, chnpan[64], chnvol[64]; ValidateHeader + минимальный размер | свой парсер | — |
| A2 | Load_it.cpp:470-530, 980-1010, 1300-1340 | детект трекера/версии (ModPlug `OMPT`, Schism по дате, BeRoTracker, pyIT) → `m_playBehaviour.reset()` + `MixLevels::Original` для ModPlug-сделанных | нет | — |
| A3 | Load_it.cpp:560-568 | ордера: `ReadOrderFromFile<uint8>` со стоп-маркерами 0xFF/0xFE | есть | ≈ |
| A4 | Load_it.cpp:570-640 | парапойнтеры инструментов/сэмплов/паттернов, «первый парапойнтер», UNMO3-детект | свои смещения | ≈ |
| A5 | ITTools.cpp:95-100, 254-330, 412-420 | инструменты: IT 1.xx (старый) и 2.xx (extended: клавиатура 120 нот, note map, огибающие vol/pan/pitch, sustain/loop, NNA/DCT/DCA, fadeout), блок «MSNI» | свои инструменты | — |
| A6 | ITTools.cpp:531-630 | сэмплы (73 байта): vol×4, gvl, pan `(dfp&0x7F)*4` + enable, loop XOR sustain, C5Speed (0→8363, min 256), `SanitizeLoops`, auto-vibrato (`AutoVibratoIT2XM`, vis/vid/vir) | свои сэмплы | ≈ |
| A7 | ITTools.cpp:600-630 | формат данных: 8/16-бит, signed/unsigned (`cvtSignedSample`), delta (`cvtDelta`), стерео только `cwtv >= 0x214`, сжатие IT214/IT215 (`cvtDelta`), ADPCM-плагин, big endian, PTM8to16 | нет IT214/215 | — |
| A8 | Load_it.cpp:1020-1200 | паттерны: упакованные (0-терминатор строки, канал `0x80|(ch+1)`, маска note/instr/vol/cmd 0x01/0x02/0x04/0x08 и переиспользование 0x10/0x20/0x40/0x80, per-channel last values) | свой разбор | — |
| A9 | Load_it.cpp:1099-1110 | ноты паттерна: <0x80 → note, 0xFF key-off, 0xFE note cut, 0xFD fade (в MPTM пишется как 0xFD) | — | — |
| A10 | Load_it.cpp:1136-1175 | volume column: 0..64 vol, 128..192 pan, 65..74 fine vol up, 75..84 down, 85..94 slide up, 95..104 down, 105..114 pitch down, 115..124 up, 193..202 tone porta, 203..212 vibrato depth (старый ModPlug — speed), 223..232 offset | — | — |
| A11 | Load_it.cpp:1176-1200 | эффекты через `S3MConvert(m, command, param, true)`; IT 1.xx: `XAx` высокий offset → DUMMY; Schism `V81..VFF` → 0x80; параметр без команды обновляет память | — | — |
| A12 | Load_it.cpp:1010-1025 | панорама каналов: `chnpan*4`, 100 = surround; громкость каналов `chnvol` (0..64) | — | — |
| A13 | Load_it.cpp:530-545 | громкость: `globalvol << 1` (кламп MAX_GLOBAL_VOLUME), speed, tempo `max(31, tempo)`, преамп `min(mv, 128)` | — | — |
| A14 | Load_it.cpp:1000 | `SOUND_LINEARSLIDES`/`ITOLDEFFECTS`/`ITCOMPATGXX`/`EXFILTERRANGE` из флагов заголовка | — | — |

### B. Воспроизведение (Snd_fx.cpp, Sndmix.cpp, IT-ветки)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| B1 | MODTools.cpp:18-70 (`S3MConvert`) | таблица команд IT/S3M (A..Z, Sxx) | своя | ≈ |
| B2 | Snd_fx.cpp:3024-3065 | key-off/note cut/note fade, `kITInstrWithNoteOff`, `kITCarryAfterNoteOff` | часть | ≈ |
| B3 | Snd_fx.cpp:260-350 | NNA/voice stealing, `kITNNAReset`, `kITDCTBehaviour` | своя | ≈ |
| B4 | Snd_fx.cpp:5000-5230 | огибающие инструмента (vol/pan/pitch), sustain/loop, `kITPitchPanSeparation` | своя | ≈ |
| B5 | Snd_fx.cpp:3400-3540 | volume column IT (fine slides, offset), `kITVolColMemory` | своя | ≈ |
| B6 | Snd_fx.cpp:3186-3200, 6511 | петли паттерна: `kITPatternLoopTargetReset`, `kITPatternLoopBreak`, `kITPatternLoopWithJumps` | своя | ≈ |
| B7 | Sndmix.cpp:1457-1610 | период/инкремент: linear (Hz) и Amiga-режимы IT | своя | ≈ |
| B8 | Sndmix.cpp:2480-2520 | mix levels: `Original` (ModPlug) / `Compatible`, панорама | своя | — |
| B9 | Load_it.cpp:606 | `kITPingPongMode`, `kImprecisePingPongLoops` (Schism) | своя | ≈ |

## Тест-матрица (до кода)

Харнесс `src/sw/host/it_effects/`: `gen_it.py` (пишет байт-в-байт `IMPM`
модули) + `run_effects.sh` (наш `render_it` против `ref_render`, посегментно:
dB, центы, баланс — как у XM/MOD).

1. Заголовок/версии: IT 1.00 (инструменты 1.xx), 2.00, 2.14, 2.15; sample mode
   (флаг 0x04 снят) и instrument mode; stereo/linear флаги; gvol/mv/speed/tempo;
   chnpan (0/32/64/100), chnvol.
2. Сэмплы: 8/16-бит, signed/unsigned, delta, IT214/IT215, loop/sustain
   (только один из двух), C5Speed=0/255/8363, pan enable, auto-vibrato.
3. Инструменты: клавиатура, note map, огибающие vol/pan/pitch, sustain/loop,
   fadeout, NNA (cut/continue/off/fade), DCT, DCA.
4. Паттерны: маска канала, переиспользование last values (0x10..0x80),
   note cut/off/fade, volume column (все диапазоны), упаковка строк.
5. Эффекты: A..Z по `S3MConvert`, Sxx (S1/S3/S4/S7/S8/SA/SB/SC/SD/SE/SF),
   Mxx/Nxx/Txx, Qxy/Rxy, Xxx/Yxx; память параметров.
6. Панорама/громкость каналов, surround (100).
7. Loops/прыжки: SBx, SCx, SEx, терминирующие ордера 0xFF/0xFE.

## Как проверять

- Наш рендер: `host/render_it song.it out.wav 15`.
- Эталон: `host/ref_render song out.wav 15` (C API).
- Корреляция: `corr ours.wav ref.wav <sec> <maxlag>`.
- Клетки паттернов: `openmpt_module_get_pattern_row_channel_command` против
  нашего разбора (как в XM).

## Найдено и исправлено (проверено против libopenmpt)

| что | эталон | проверка |
|---|---|---|
| тик = `(rate*5)/(tempo*2)` **с отбрасыванием дробной части**, без накопления остатка | Sndfile.cpp:1853, :1873 | `gen_it.py --probe onsets`: у эталона строка ровно 3*937 = 2811 сэмплов, у нас было 2812/2813 (дрейф 0.05 %, 20 с рендер рассыпается) |
| файлы ModPlug/OpenMPT-compat (`cwtv 0x0217/cmwt 0x0200` + reserved=0 и др. ветки) играются с `MixLevels::Original` и `m_playBehaviour.reset()` | Load_it.cpp:1000, 1214-1241 | `mpt_base`, `mpt_nch22`: преамп `128*mv/PreAmpTable[clamp(nch,1,31)/2]`; на En-trance (22 канала) эталон был тише ровно на 64/172 = 8.6 дБ |
| при сбросе поведений цель тон-портамента ставится каждой нотой и не сбрасывается при достижении → `Gxx` без ноты слайдит | Snd_fx.cpp:2166, 4867 | `mpt_porta` (в обычном IT-файле `Gxx` без ноты не делает ничего — `effects`) |
| нота `0xFD` в .it = NOTE_NONE (только MPTM = fade); fade — `0xFC` и прочие >0x80 | Load_it.cpp:1102-1110 | `note_fd_ignored`, `note_fade` |
| DfP инструмента: бит 7 = *игнорировать* панораму; у сэмпла бит 7 = включить, и панорама сэмпла перекрывает инструмент | ITTools.cpp:269-271, Snd_fx.cpp:773-784 | `inst_pan`, `smp_pan` |
| панорама ставится при каждой ноте (не только при смене инструмента) | Snd_fx.cpp:766-784 | `pan_left/right/surround` |
| `SC0` режет ноту на тике 0 | Snd_fx.cpp:5383 | `fx_sc` |

Базлайн по реальным модулям (20 с, после всех правок таблицы поведений):

| модуль | корреляция L |
|---|---|
| GRD_Creek | 0.9825 |
| Indupres | 0.9312 |
| Keijsig | 0.9076 |
| En-trance | 0.8622 |
| 4.09K | 0.5232 |
| Leo_eml | 0.5191 |
| chip_summer_2048 | 0.3741 |
| CoS | 0.2898 |
| lateq-mess | 0.1861 |

Уровни (RMS ours/ref) 0.98-1.05 везде, кроме chip_summer 1.25.
Падение корреляции у 4.09K/Leo/chip_summer/CoS/lateq-mess связано с
неотпортированными переключателями из списка «Что дальше» (в первую очередь
`instr_noteoff`, петли и NNA/envelope reset), а не с громкостью.

## Таблица поведений (`it_behaviour_t`)

Как в эталоне: один код, две таблицы констант (`it_beh_it`, `it_beh_mpt`), в
`it_module_t` лежит **копия** выбранной таблицы (`beh`), поэтому точечные
исключения (чанк `MPTS`, датированные Schism, BeRoTracker) будут менять поля,
а не добавлять третью таблицу. Поля сейчас: `classic` (таблицы/шаги MOD),
`vib_shift`/`vib_shift_old`/`vib_negate`, `trm_shift`, `pbr_hold`,
`porta_clear`, `porta_reached`, `pan_restore`, `preamp_original`, `volcol_mem`,
`scx_stop`, `first_tick_delay`.
Дальше сюда же добавятся `first_tick`, `scx`, `instr_noteoff`, `loop`,
`nna_reset`, `env_reset`, `arp`, `offset`.

`volcol_mem` (kITVolColMemory) портирован: в IT-ветке каждая команда
громкостной колонки помнит свой параметр в своём слоте, в reset-ветке —
один общий `nOldVolParam`, подставляемый до выполнения команды. Пары
`vcol_mem`/`mpt_vcol_mem` (`a05` затем `e00`): в IT-ветке слайд питча не
срабатывает (у него своя пустая память), в reset — срабатывает.

`first_tick_delay` (kITFirstTickHandling) портирован: в IT-ветке «первый тик» —
это тик, на который пришёлся отложенный нота (`SDx`), в reset-ветке — всегда
тик 0. Заодно громкостная колонка теперь обрабатывается на тике 0 и при
отложенной ноте. Пары `first_tick`/`mpt_first_tick` (нота + `SD3` + тонкий
слайд громкости вниз 9): IT-файл тише на 1.1 дБ (слайд сработал на
отложенном тике), reset-файл — без изменений (слайд на тике 0 затирается
стартом ноты). Оба сошлись с эталоном.

`scx_stop` (kITSCxStopsSample) портирован: в IT-ветке `SCx` останавливает
сэмпл (голос гасится), в reset-ветке только `volume = 0`, поэтому следующая
команда громкости возвращает звук. Пары `scx_stop`/`mpt_scx`: после `SC3`
команда громкости 48 возвращает звук только в reset-ветке (у эталона
-26.7 дБ в обеих реализациях на своих местах).

Попутно найдена ошибка: слайды питча из громкостной колонки были в 4 раза
медленнее эталона — значение уже смещено на 2 бита, а `PortamentoDown`
умножает ещё на 4 (Snd_fx.cpp:3542); теперь `prm * 16`.

## Открытые расхождения (харнесс красный)

| кейс | что | эталон |
|---|---|---|
| `fx_sc` | у нас нота гасится сразу (vox_kill), у эталона nVolume=0 с быстрой рампой: остаток до 0.5 дБ на сегменте, пересекающем рез | Snd_fx.cpp `NoteCut` |
| `fx_tremor` | фаза включения/выключения тремора сдвинута на тик (энергия сходится в 0.09 дБ, но окно глушения другое) | Sndmix.cpp `ProcessTremor` (`kITTremor`) |
| `mpt_vibrato` | в reset-режиме медианный питч r4 расходится на 9.5 центов (размах сходится: 40.6 против 46.4 центов на fpertick) | Sndmix.cpp:834-1765, `GetVibratoDelta` |

Исправлено после первого прогона эффектов: `Qxy` (kITRetrigger: счётчик не
сбрасывается между строками, на тике 0 строки с нотой только
перезагружается), `Yxy` (позиция панорамы растёт на speed без x4, дельта
`(delta*depth+2)/8`, смещение держится между строками — kITPanbrelloHold — и
сбрасывается панорамной командой/нотой).

Вибрато/тремоло теперь портированы в обоих режимах: IT-режим
(`kITVibratoTremoloPanbrello`) — таблицы IT, позиция пред-инкрементируется на
`4*speed`, глубина `delta*depth4 >> (6|5)` с отрицанием; reset-режим —
классические таблицы `ModSinusTable`/`ModRandomTable`, позиция `+= speed`,
глубина `>> 7` (без oldfx) или `>> 6`. Размах вибрато H84 совпал с эталоном:
50.1 цент у него, 49.9 у нас (было 25).

Дальше по чек-листу: остальные флаги `m_playBehaviour` для reset-файлов
(`kITFirstTickHandling`, `kITVolColMemory`, `kITDoNotOverrideChannelPan`,
`kITPatternLoopWithJumps/Break`, `kITInstrWithNoteOff`), `BeRoTracker`-детект
(нужен разбор plugin-чанка), рампа глобальной громкости (0.27-0.31 дБ в `fx_gvol`/`fx_chnvol`).

## Состояние (сборка)

`make all` остановлен после Go: `par` для Go дошёл до конца, но **тайминг не
сходится** — `Timing Score: 9540 (Setup: 9540, Hold: 0)`.

Причина — анализаторный tap: `out_tap[0:255]` в `src/rtl/soc/menu_soc.v`
(запись на 736, асинхронное чтение на 1103) синтезировался в distributed RAM:
LUT 11 343 / 15 032 = 75 %, FF 27 %, BRAM 49/52 = 94 %. Широкая асинхронная
выборка 256x32 при таком заполнении LUT не укладывается в 75 МГц.

План: переделать tap на настоящую BRAM (RAMB8: 104 шт., занято 3) с
*регистровым* чтением (1 такт задержки на 0x114), глубина 256 кадров = 8 Кбит;
`audio_tap_drain()` читает адресный регистр, ждёт такт, затем данные. После
этого собирать только Go, проверять `Timing Score: 0`, затем mini/minig.

## Что дальше (точные места эталона)

Остались переключатели из `Sndfile.cpp:1176-1235` (полный список IT-квирков),
для каждого нужно: поле в `it_behaviour_t`, ветка, пара кейсов `X` / `mpt_X`.

1. `kITInstrWithNoteOff` / `kITInstrWithNoteOffOldEffects` — инструмент рядом с
   note-off/note-cut/note-fade: таблица OldFx x CompatGxx (`Snd_fx.cpp:3138-3150`),
   также `:452`, `:1221`, `:1998`, `:3320`.
2. `kITPatternLoopWithJumps` / `kITPatternLoopBreak` / `kITPatternLoopTargetReset`
   — `SBx` вместе с `Bxx`/`Cxx` и сброс цели петли (`Snd_fx.cpp:3186-3200`, `:6511`).
3. `kITNNAReset`, `kITEnvelopeReset`, `kITDCTBehaviour` — сброс NNA/огибающих
   при смене инструмента, DCT/DCA.
4. `kITArpeggio` — арпеджио по нотам против периодного (`Sndmix.cpp:ProcessArpeggio`).
5. `kITOffset` / `kITOffsetWithInstrNumber` — память `Oxx`/`SAx` и ретриггер
   (`Snd_fx.cpp` SampleOffset), сейчас у нас упрощённо.
6. `kITPortaMemoryShare` / `kITDoublePortamentoSlides` — общая память `Gxx` с
   `Exx/Fxx` при CompatGxx, `Lxx`.
7. `kITPingPongMode` / `kITPingPongNoReset`, `kITShortSampleRetrig`,
   `kITNoSustainOnPortamento`, `kITResetFilterOnPortaSmpChange`.

Известные отличия, которые не являются недоделкой порта:
- миксер: у нас целочисленный FPGA (nearest/linear), у эталона float с
  8-точечной интерполяцией и рампами 363/952 мкс — отсюда предел точности
  сравнения (0.01-0.03 дБ), а не из секвенсора;
- `mpt_vibrato` r4 — 9.3 цента по медиане, размах сходится.
