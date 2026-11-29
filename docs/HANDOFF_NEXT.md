# Передача контекста (29.11, вечер)

## Цель
Плеер на Karabas Go: воспроизведение трекерных форматов должно совпадать с
libopenmpt 0.8.10. Эталон — только через C API (`openmpt_module_*`), сверка
рендеров. Правило: портировать код эталона, отклонения документировать.

## Что сделано по IT (главный фронт)

Движок IT доведён до **75/75** кейсов харнесса против libopenmpt. Ключевое:

1. **Таблица поведений** `it_behaviour_t` (аналог `m_playBehaviour`): один
   код, две таблицы `it_beh_it` / `it_beh_mpt` (designated initializers!),
   копия таблицы в `it_module_t.beh`. Поля: `classic, vib_shift,
   vib_shift_old, vib_negate, trm_shift, pbr_hold, porta_share, porta_clear,
   porta_reached, pan_restore, preamp_original, volcol_mem, scx_stop,
   first_tick_delay`.
2. **Длина тика** = `(rate*5)/(tempo*2)` с отбрасыванием дроби, без
   накопления (Sndfile.cpp:1853) — было главной причиной расхождений на
   реальных файлах (дрейф 0.05 %).
3. **Детект трекера**: ModPlug/OpenMPT-compat (`cwtv 0x0217/cmwt 0x0200/
   reserved=0` и ранние ветки) → `MixLevels::Original` + сброс поведений;
   **BeRoTracker** (скан чанка `MODU` после PNAM/CNAM) → остаётся
   `Compatible`; ветки `0x0202/0x0200`, `0x0214/0x0200` дают сброс **только**
   если сработали до него.
4. Эффекты/квирки: `Qxy` (kITRetrigger), `Yxy` (классические таблицы,
   sample-and-hold random, `pbr_hold`), вибрато/тремоло в двух конвенциях
   (таблицы, шаг, сдвиги, old effects), `SCx`/`SC0`=тик 1 + `scx_stop`,
   память vol-колонки (`volcol_mem`), первый тик при `SDx`, фаза волн на
   ноте (`vib=0x10` у MPT), квадрат IT 64/0, `S3x/S4x/S5x` clamp,
   `kITDoNotOverrideChannelPan` (панорама инструмента временная), цель
   тон-портамента, DfP-биты, `0xFD` = «нет ноты».
5. **Харнесс** `src/sw/host/it_effects/`: 75 кейсов + генератор
   `gen_it.py` (пишет IMPM побайтово, `--probe onsets` для длины тика),
   сверка с `host/ref_render` посегментно (дБ/центы/баланс/размах питча).

## Открытые вопросы по IT

- `instr_noteoff`: «инструмент без ноты» перезапускает огибающие — **упирается
  в жизненный цикл голоса**: у нас мастер-голос освобождается после
  fadeout/конца огибающей, в эталоне живёт с нулевой громкостью. План в
  `docs/IT_PORT.md` (раздел «Блокер»).
- Не портированы: петли `SBx` с прыжками, `Oxx`-память, `arp`, NNA/envelope
  reset, DCT.
- Реальные файлы (корреляция за 20 с): GRD_Creek 0.98, Indupres 0.93,
  Keijsig 0.91, En-trance 0.86, 4.09K 0.52, Leo 0.52, chip_summer 0.37,
  CoS 0.34, lateq-mess 0.19. Уровень у всех совпадает (±0.3 дБ).
  По CoS/lateq: позиции и уровень совпадают, расходится **питч части
  голосов** (медиана выше на 77–192 цента) → смотреть note map/transpose
  инструментов. Внимание: `ab.py` печатает аргументы в перепутанном порядке
  (поле «ref» = первый аргумент) — не верить его подписям.

## S3M

`3f6e2a0`: песня, заканчивающаяся прыжком `Bxx` назад (Gba1.s3m), больше не
играет вечно — карта посещённых ордеров, остановка на повторе (как считает
длительность libopenmpt). Проверено: Gba1 звучит до 130 с, тишина на 135 с,
эталон 130.56 с. S3M-харнесс 60/60. Тот же тест длительности стоит прогнать
по IT/XM/STM.

## Железо (в работе)

- Плата: Karabas Go (`HW_ID 1`), `/dev/ttyACM0`, в boot menu / с ядром
  `musicplayer` (build 26112964).
- **Причина отсутствия уровней/спектра**: анализатор читает FPGA-tap
  (`MMIO 0x114/0x118`, `audio.c: audio_tap_drain`), а на плате старый
  битстрим без этих регистров. Программных `analysis_push` у движков больше
  нет (убраны сознательно).
- **Правка RTL сделана** (`src/rtl/soc/menu_soc.v`, не закоммичена):
  кольцо `out_tap[0:255]` разнесено на отдельный always-блок записи +
  регистровый префетч `out_tap_q <= out_tap[out_tap_rd]`, чтение 0x114
  отдаёт `out_tap_q` и двигает указатель — интерфейс и wait-state не
  меняются, но xst должен инферить BRAM вместо 8k LUT.
- **Идёт сборка**: `make go` в фоне, лог `/tmp/opencode/go_bram.log`
  (xst → map → par, ~1.5 ч). Проверить: `Timing Score: 0` в
  `src/karabas_go.par`, LUT не 75 %.
- После успеха: `cd src && python3 make_core.py core.json musicplayer.kg
  --boards go`, копировать kg в корень SD через `AT+KARABAS=msc` (mount
  `/run/media/demo/96F3-2B2B`), `sync`, md5, unmount, power-off, затем
  выбрать ядро в boot menu.

## Как проверять

- IT-харнесс: `sh src/sw/host/it_effects/run_effects.sh [case…]`
- S3M: `sh src/sw/host/s3m_effects/run_effects.sh`
- Длительность: `/tmp/opencode/dur song` (libopenmpt)
- Позиции: `/tmp/opencode/refpos_it` (эталон) против
  `/tmp/opencode/ourpos_it` (наш; для >16 каналов врёт по времени — темп
  24 кГц)
- Гейн: HOST-сборка печатает `GAIN preamp_orig=… nch=… mv=… out_gain=…`
  в stderr.
- Таблица поведений файла: `it_dump` печатает строку `beh : …`.
