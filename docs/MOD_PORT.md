# MOD: перенос с libopenmpt 0.8.10 — чек-лист

Правило: пункт закрывается только когда есть (1) ссылка на код эталона
`файл:строка`, (2) правка в `mod_fpga.c`, (3) кейс в харнессе
`src/sw/host/mod_effects/`, (4) сверка с эталоном через C API (паттерны —
`openmpt_module_get_pattern_row_channel_command`, звук — `ref_render`).

Эталон: libopenmpt 0.8.10 (`/tmp/opencode/lo0810/openmpt-libopenmpt-0.8.10`),
загрузчик `Load_mod.cpp` + `MODTools.cpp`, поведение — `Snd_fx.cpp`,
`Sndmix.cpp`, `Sndfile.cpp`. Старый MOV-плеер (`mod_fpga.c`) — порт из
OpenCubicPlayer `xmlmod.c`; он заменяется целиком, старые эвристики OCP не
сохраняются, если расходятся с эталоном.

## 15-слотовые модули

Эталон их не поддерживает: `Load_mod.cpp:360` всегда читает 31 заголовок и
ищет magic по 1080. Поэтому такие файлы у нас просто не загружаются
(`MOD: unknown signature` — «bad file» в плеере). Задел на будущее: старый
порт OCP умел их читать (magic по 600, 15 заголовков) — код можно вернуть
отдельным форматом (`NST`), если такие файлы встретятся; в текущей матрице
тестов их нет.

## Статус

Обозначения: `—` не сделано, `=` совпадает, `≈` совпадает в обычных случаях,
`≠` расходится.

### A. Проба и детект (Load_mod.cpp)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| A1 | Load_mod.cpp:160-240 | таблица сигнатур `CheckMODMagic`: `M.K.`, `M!K!`, `PATT`, `NSMS`, `LARD` (4 ch); `M&K!`, `FEST`, `N.T.` (NoiseTracker, vblank); `OKTA`/`OCTA` (8); `CD61`/`CD81` (6/8); `M\0\0\0`/`8\0\0\0` (Inconexia, delta); `FA04..FA08` (Digital Tracker, offset 1088); `FLT4/FLT8`, `EXO4/EXO8` (Startrekker, vblank, FLT8-пары); `xCHN`; `xxCH`/`xxCN`; `TDZ1..9`; `.M.K` (byte swap); `WARD` (8) | `check_magic()` — вся таблица, 32 канала | = |
| A1b | Load_mod.cpp:210-228 | `xxCH`/`xxCN` (10..99 каналов) ограничены `MAX_BASECHANNELS`, `MOD_MAX_CH = 32` | `MOD_MAX_CH 32` | = |
| A2 | Load_mod.cpp:247-276 | проба: magic по 1080, 31 заголовок, порог «мусорных» байтов (`GetInvalidByteScore`), нужен размер ≥1084 | свой набор сигнатур | — |
| A3 | MODTools.cpp:302 | `ReadMODSample` → `MODSampleHeader::ConvertToMPT` (MODTools.cpp:180-240) | частично | ≈ |
| A4 | MODTools.cpp:196-240 | длина ×2, finetune-ниббл через `MOD2XMFineTune`, громкость ×4 с клампом 64; петля: слова→байты, фикс «loop как слова, но байты» (`lStart/2 + lLength <= len`), `len == 2 → 0`, `loopStart >= len → len-1`, `loopEnd < 4` или `len < 4` → без петли, правило «крошечная петля в 4-кан. модуле» (`loopEnd <= 8 && loopStart == 0 && len > loopEnd && is4Chn` → без петли) | длина/петля упрощены | ≈ |
| A5 | Load_mod.cpp:322 | HMNT (`M&K!`/`FEST`): `nFineTune = -(int8)(finetune << 3)` | нет | — |
| A6 | Load_mod.cpp:370-420 | ордера: `> 128 → 128`; `== 0` → 128 с обрезкой хвостовых нулей; `restart > realOrders` или (`restart == 0x78` и 4 канала) → 0; FLT8: номер ордера /2 | есть | = |
| A7 | Load_mod.cpp:400-410 | `GetNumPatterns` (MODTools.cpp:384): по всем 128 ордерам, паттерны <128 | по всем 128 | = |
| A8 | MODTools.cpp:480-515 | клетка: period→note по `ProTrackerPeriodTable` с правилом округления ±1, инструмент = `(data[2]>>4) | (data[0]&0x10)`, effect/param | свой разбор (период как есть) | ≠ |
| A9 | Load_mod.cpp:488-508 | FLT8: паттерны — пары 4-кан., чётные в каналы 0-3, нечётные в 4-7 | `pat_cell()` (чтение на лету) | = |
| A10 | Load_mod.cpp:440-470 | эвристики NoiseTracker: только Amiga-ноты, нет команд 7-9/A, `E > 1`, `F > 0x1F`, одна `Dxx` на паттерн; `hasEmptySampleWithVolume`, `hasLongSamples` | скан есть (Amiga-ноты, Fxx-смесь, E0x); строковый детект трекера не нужен для звука | ≈ |
| A11 | Load_mod.cpp:455-470 | детект 7-битной панорамы: `leftPanning && !extendedPanning && maxPanning >= 0x30` → параметр 8xx удваивается; `maxPanning < 0x30` → `kMODIgnorePanning` | `M.pan7`, `M.ignore_pan` в `scan_patterns` | = |
| A12 | Load_mod.cpp:560-600 | PT1x-режим: инструмент без ноты 4 раза подряд → `kMODSampleSwap` (смена сэмпла без перезапуска) | флаг детектится (`M.sample_swap`); поведение у нас всегда «мгновенная смена» = квирк | ≈ |
| A13 | Load_mod.cpp:600-620 | Startrekker: E-команды = макросы (игнор), `Fxx > 0x1F` → 0x1F | нет | — |
| A14 | Load_mod.cpp:600-640 | `E0x` LED-фильтр: считать переходы, при массовых переходах игнорировать E0x | нет | — |
| A15 | Load_mod.cpp:640-660, Snd_fx.cpp:3671 | модель темпа: `M&K!`/`FEST`/`N.T.`/`FLTx` → vblank (любой Fxx = speed), иначе CIA (Fxx < 0x20 = speed). Детект `definitelyCIA` по содержимому (длинные сэмплы, Fxx-tempo, ноты вне Amiga) — не сделан | флаг `M.vblank` + Fxx по нему | ≈ (детект — —) |
| A16 | Load_mod.cpp:660-680, Snd_fx.cpp:1891 | флаги поведения: `kMODOutOfRangeNoteDelay` (EDx за пределы ряда: берётся высота, сэмпл не перезапускается), `kMODOneShotLoops` (**петля** с началом 0 играет весь сэмпл), `kFT2MODTremoloRampWaveform` (не сделан) | `M.tempo2`, `M.oneshot`, EDx-ветка | ≈ |
| A17 | Load_mod.cpp:690-710 | `M.K.` эвристики: Tetramed (`00 11 55 33 22 11`), TakeTracker (XOR-строка) — только для имени трекера | нет (на звук не влияет) | — |
| A18 | Load_mod.cpp:430-440 | преамп `Clamp(256/ch, 32, 128)` | `pre = clamp(256/chn,32,128)` в `mod_service`, уровень совпал (0.03 dB) | ≈ (`m_nMinPeriod/м_nMaxPeriod` — —) |
| A19 | Sndfile.cpp:2130-2145 | панорама LRRL: `0x40`/`0xC0` (флаг `SNDMIX_MAXDEFAULTPAN` в 0.8.10 не используется) | 0x40/0xC0 | = |
| A20 | Load_mod.cpp:1030 | сэмплы подписанные 8-бит; Inconexia — дельта (`M\0\0\0`/`8\0\0\0`) | подписанные | = |

### B. Воспроизведение (Snd_fx.cpp, Sndmix.cpp)

| № | эталон | что | наш код | статус |
|---|---|---|---|---|
| B1 | MODTools.cpp:18-70 | `ConvertModCommand`: 0-9/A-F и BCD-параметр `Dxx` | своя таблица | ≈ |
| B2 | Snd_fx.cpp:3671 | `kMODVBlankTiming`: Fxx — только speed (тик 50 Гц) | нет | — |
| B3 | Sndmix.cpp:714 | `kMODTempoOnSecondTick`: Fxx при speed 1 на втором тике | нет | — |
| B4 | Snd_fx.cpp:679/825 | vblank-модули: Fxx ставит скорость и в ProcessEffects, и в TickEffects | нет | — |
| B5 | Sndmix.cpp:1457-1610 | Amiga-лимиты периода (`SONG_AMIGALIMITS`/PT mode) | нет | — |
| B6 | Snd_fx.cpp:4915, Sndmix.cpp:1658 | vibrato: delta = (-GetVibratoDelta * depth×4)/64 в единицах ×4, PT-режим не вибрирует на тике 0 | `ref_vib_delta()`, `mod_sin/mod_rand` | = |
| B7 | Sndmix.cpp:916-960 | tremolo: vol += (delta * depth×4)/32; ramp-квирк FT2 — не сделан | `ref_vib_delta()` | ≈ |
| B8 | Snd_fx.cpp:4740-4870 | тон-портаменто, `kMODSampleSwap`-режимы | ≈ | ≈ |
| B9 | Snd_fx.cpp:5896 | offset: `9xx` без инструмента применяется (`kMODSampleSwap`/PT) | нет | — |
| B10 | Snd_fx.cpp:6511 | `E6x`-петля, `kFT2PatternLoopWithJumps` | нет | — |
| B11 | Snd_fx.cpp:3400 | `ECx`/`EDx` note cut/delay, `kMODOutOfRangeNoteDelay` | ≈ | ≈ |
| B12 | Snd_fx.cpp:3024 | key-off/note-cut для MOD (нет volume column) | часть | ≈ |

## Тест-матрица (до кода)

Харнесс `src/sw/host/mod_effects/`: генератор `gen_mod.py` (пишет .mod-файлы
побайтово) + `run_effects.sh` (наш `render_mod` против `ref_render`, метрики
как в XM: dB, центы, баланс, посегментно).

1. Сигнатуры: по одному модулю на каждую из A1 (15 вариантов) — проверяется,
   что файл вообще принят и играет (спектр/уровень), и что номеров каналов
   и паттернов совпадают с эталоном (через `get_num_channels`/`get_num_patterns`).
2. Форматы сэмплов: 31/15 слотов, длина 2 → 0, длина 3 (нечётная), петля
   словами/байтами, крошечная петля в 4-кан., `loopEnd < 4`, `loopStart >= len`.
3. FLT8: пары паттернов, порядок ордеров /2.
4. Inconexia (дельта), Digital Tracker (offset 1088), `.M.K` (byte swap).
5. Темп: vblank (`M&K!`, `N.T.`, FLT4, FLT8) против CIA (`M.K.` с Fxx>0x1F
   и без нот вне Amiga), `kMODTempoOnSecondTick`.
6. Эффекты: 0xy, 1xx, 2xx, 3xx, 4xy, 5xy, 6xy, 7xy, 9xx (с/без инструмента),
   Axy, Bxx, Cxx, Dxx (BCD), Exy (E1/E2/E3/E4/E5/E6/E8/E9/EA/EB/EC/ED/EE/E0),
   Fxx (speed/tempo по модели).
7. Панорама: LRRL, 8xx с 7-битной панорамой, игнор панорамы когда детект
   сказал `kMODIgnorePanning`, E8x.
8. Квирки: `kMODSampleSwap` (инструмент без ноты), one-shot петли,
   `kMODOutOfRangeNoteDelay`, растягивание длины сэмпла у M.K.

## Как проверять

- Наш рендер: `host/render_mod song.mod out.wav 15` (собирается
  `host/run_render_mod.sh`).
- Эталон: `host/ref_render song out.wav 15` (libopenmpt C API).
- Корреляция: `corr ours.wav ref.wav <sec> <maxlag>`.
- Клетки паттернов: `openmpt_module_get_pattern_row_channel_command` против
  нашего разбора (как в XM: `ref_pat`).
