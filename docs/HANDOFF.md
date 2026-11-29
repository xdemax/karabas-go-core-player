# HANDOFF: текущее состояние (читать первым делом)

Дата: 2026-11-29. Ветка `s3m-hw`, репозиторий `/home/demo/Загрузки/player/musicplayer2`.

## Что залито на плату

`NH26112720-1f0064p`, kg md5 `eeae2c510fc6a1283ff859435339e609`
(`src/musicplayer.kg`, копия в `/home/demo/Загрузки/player/minig_test/`).

Заливка: `AT+KARABAS=msc` → смонтировать `/dev/sdb1` → `cp musicplayer.kg` в корень →
`sync` → `udisksctl unmount` → `Drive.Eject` → `AT+KARABAS=load:musicplayer`.
Инструмент: `/home/demo/Загрузки/c64/karabas-go-core-c64/tools/karabas.py`.

## Сделано (последние коммиты)

- `793f7e5` XM: длина первого тика считается после эффектов строки (Fxx в строке 0).
  Раньше первый ряд был короче на один тик старого темпа: на `symphony sickness ii.xm`
  весь трек шёл на 479 сэмплов раньше эталона (первый ряд 3360 вместо 3840 кадров);
  теперь лаг -1. Кейс в `xm_test.c`. **На плату ещё не залито** (на ней `1f0064d`).
- `1f0064d` XM: почин софт-микшера на широких модулях (интро bidi, «молчащие» голоса,
  модель позиции в децимированных кадрах).
- `b6a15e5` XM: ping-pong на HW через зеркальную копию в арене (an32 и др. → FPGA).
- `7119e60` XM: ADPCM, детект трекера и mix levels (CompatibleFT2 / Compatible / Original).
- `fc47c83` XM 1.02/1.03; `2dc1590` затухание конца сэмпла; `79c7087` E6x по каналу;
  `6fe3793` key-off с инструментом/volume column; `ae12ed7` эффекты; `396110f` рампа/огибающие.
- `fc649c9` UI: Enter на играющем треке = следующий файл (нет отдельной кнопки next).
- `4276885` host: харнесс без путей в `/tmp`, `ref_render --version`, `corr.c` в дереве.

S3M (ранее): таблица периодов ST3, 32.32, луп с дробью, вибрато (тик 0, деление к нулю),
Kxy/Lxy, SC0, SAx/S9x, SBx, SDx+volume column, кламп периода, детект отсутствует (ST3).

## Метрики (эталон — libopenmpt 0.8.10 через C API, 15–20 с)

S3M: 13 треков 0.990–0.999 по каналам.
XM: AUTUMN8B 0.998, Droom 0.993, ABRAND 0.986, AFTER_1 0.967/0.954, adel2 0.949/0.957,
BWAVES 0.986/0.986 (после 1f0064d). HW-путь (RTL, Verilator): an32 0.997, Nebulous 0.998.

## Открыто

1. XM `an32`: секвенсор расходится с эталоном примерно с 9–10 с (одинаково на HW и SW) —
   эффекты/квирки поздних паттернов, не микшер.
2. Пункты «≈» в `docs/XM_PORT.md` (B5, B7, B11, B14, C9, C12, C13, C16, C23).
3. MadTracker-ветки (`mpn-dprt` 0.18): в эталоне для них FT2-квирки сброшены.
4. D5 — линейная интерполяция вместо 8-tap (осознанно).
5. S3M/IT: сэмплы > 65535 кадров дают `r1` и уводят трек в софт; IT требует 16-бит.

## Инструменты

- Наш рендер: `host/render_xm song.xm out.wav 15` (`XM_SOLO=<n>`, `XM_TRACE_CH=<n>`,
  `XM_HW_DIAG=1`); S3M: `host/render_s3m ...` (`S3M_SOLO_CH`, `S3M_TRACE_CH`,
  `S3M_NO_START_DELAY`).
- Эталон: `host/ref_render song out.wav 15` (libopenmpt C API; `REF_IL`, `--version`).
- Корреляция: `corr ours.wav ref.wav <sec> <maxlag>` (`src/sw/host/corr.c`).
- Харнессы: `sh src/sw/host/s3m_effects/run_effects.sh` (60 кейсов),
  `sh src/sw/host/xm_effects/run_effects.sh` (78 кейсов).
- Тесты: `run_xm_test.sh`, `run_xm_hw_test.sh`, `run_s3m_hw_test.sh`, `run_mod_test.sh`.
- RTL-симуляция: тестбенч `verilator` в `/tmp/opencode` (пересобирается по
  `docs/TESTING.md`), эталонные WAV — `/tmp/opencode/ref_api/`.

## Правила работы (не повторять прошлых ошибок)

- Эталон — только libopenmpt через C API; `openmpt123` не использовать.
- Сначала чек-лист по исходникам (`docs/XM_PORT.md`), потом правки по одному пункту,
  с кейсом в харнессе и коммитом. Метрики треков — контроль, не источник задач.
- Перед сборкой kg проверить свободное место в `/tmp` (харнессы пишут много WAV).
- Плата: `/dev/ttyACM0`…`/dev/ttyACM1`; `version` в футере показывает сборку.
