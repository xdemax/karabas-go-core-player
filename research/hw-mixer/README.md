# Karabas player — hardware mixer research

Локальный исследовательский слой репозитория `musicplayer2`. Здесь лежат тестовые
патчи, офлайн-модели и результаты экспериментов.

**Правило переноса:** в release-репозиторий `karabas-go-core-player` попадают только
проверенные коммиты с фиксами и дополнениями. Этот каталог и тестовые патчи туда
не переносятся.

## Что внутри

| Путь | Назначение |
|---|---|
| `patches/enable_hw_mixer.patch` | временно включает `HW_MIXER=1` в `karabas_go_top.v` |
| `tools/it_hw_compare.c` | полный трек: софтовый `fm_mix` vs C-модель TDM-микшера, WAV + метрики |
| `tools/same_state.c` | один и тот же state голосов → оба микшера, побитовое сравнение математики |
| `tools/build.sh` | сборка обоих инструментов против локального `musicplayer2` |
| `docs/FINDINGS.md` | найденные баги и их причины |
| `docs/RESULTS.md` | числа, корреляции, WAV, условия замеров |
| `docs/VOICE_CAPACITY.md` | аудит 32/64/128 голосов, такты, BRAM, Timing |

## Красная линия

- Патч `enable_hw_mixer.patch` — **только для тестовой сборки**. Не оставлять его
  применённым в рабочем дереве и не переносить в release-репозиторий.
- Инструменты — офлайн, на хосте; в прошивку не входят.
- В `karabas-go-core-player` переносится **понятая и проверенная логика**, а не эти
  файлы.

## Релизный поток

- `musicplayer2` — локальная экспериментальная ветка: здесь можно свободно
  коммитить исследования, патчи и инструменты.
- Проверенный фикс/дополнение переносится в `karabas-go-core-player` отдельным
  коммитом; `research/hw-mixer` и тестовые патчи туда не входят.
- Тестовый `HW_MIXER=1` в `karabas_go_top.v` — только на время сборки, затем
  `git checkout -- src/rtl/karabas_go_top.v`.

## Быстрый старт

```sh
# 1. тестовый битстрим с микшером
cd /path/to/musicplayer2
git apply research/hw-mixer/patches/enable_hw_mixer.patch
make -C src/sw -j4 HW_MIX=1
make -C src go MAP_T_go=2 PAR_OPT="-ol high -xe c -mt 4"
# ... проверить Timing Score 0, упаковать kg, залить
git checkout -- src/rtl/karabas_go_top.v     # обязательно вернуть

# 2. офлайн-сравнение
cd research/hw-mixer
./tools/build.sh
./it_hw_compare /path/to/module.it /tmp/out 20
./same_state   /path/to/module.it 10
```

`it_hw_compare` пишет `out_sw.wav` и `out_hw.wav` и печатает RMS, diff RMS,
корреляцию и лучший lag. `same_state` проверяет именно математику микшера на
одинаковых состояниях (без расхождения драйвера).

## Что уже проверено

- `Leo_eml.it` (forward): **corr ≈ 0.9996**.
- `chip_summer_2048.it`: после фиксов **corr 0.99979**, diff RMS 11.4 при сигнале ~443.
- `GRD_TanDan.it`: **corr 0.9998** на same-state.
- Golden RTL: `run.sh` 794/0 + PP 320/0; `run_mmio`, `run_cache`, `run_core_cache`,
  `run_sdram` — PASS.
- Железо: Go, `HW_MIXER=1`, 32 голоса, Timing 0 на seed 1/2.

## Ограничения инструмента

- `it_hw_compare` — C-модель микшера, не Verilator. Модель сверена с RTL
  golden-тестами, но кэш/SDRAM-промахи она не моделирует.
- `same_state` не проверяет драйвер (seek/commit/переходы), только арифметику.
- WAV пишутся в 48 кГц, 16 бит, stereo.

## Связанные документы в плеере

- `docs/HW_MIXER_TDM_TZ.md` — ТЗ и формат состояния.
- `docs/HW_MIXER_RESEARCH.md` — история M2/M3, §5e–§5i.
- `docs/TODO.md` — что осталось (info-модуль, 64/128 голосов, S3M).
