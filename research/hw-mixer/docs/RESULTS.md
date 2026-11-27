# Результаты сравнения HW/софт

## Условия

- 48 кГц, 16 бит, stereo, `out_gain=112`, master volume 64/64.
- `same_state`: один replayer, один и тот же state голосов подаётся в `fm_mix` и в
  C-модель TDM-микшера. Проверяет только арифметику микшера.
- `it_hw_compare`: два независимых replayer (софт и «драйвер HW»), C-модель
  микшера с seek/commit/shadow. Проверяет драйвер и микшер, но без кэша/SDRAM.

## same_state, 10 секунд

| Модуль | corr | diff RMS | сигнал RMS |
|---|---:|---:|---:|
| `4.09K.it` | **1.000000** | 2.8 | 2924.9 |
| `Leo_eml.it` | **0.999995** | 3.9 | 1166.9 |
| `SingDifferent.IT` | **0.999986** | 2.5 | 474.6 |
| `chip_summer_2048.it` | **0.999931** | 5.9 | 442.8 |
| `GRD_TanDan.it` | **0.998114** | 5.6 | 89.6 |

Полный драйвер (`it_hw_compare`, 20 с, `chip_summer`): **corr 0.99979**,
diff RMS 11.4 при сигнале 443.

До фиксов `chip_summer` давал corr 0.34–0.66; причины — PP-направление,
`+step`, retrigger-seek, commit_lost (см. `FINDINGS.md`).

## WAV

`it_hw_compare module.it prefix seconds` пишет:

- `prefix_sw.wav` — софтовый `fm_mix`;
- `prefix_hw.wav` — C-модель TDM.

Слушать в наушниках/колонках; сравнивать уровни и тембр. Для «толстых» модулей
первые секунды могут быть тихими (интро).

## Как воспроизвести

```sh
MP2=/path/to/musicplayer2 ./tools/build.sh /tmp/research_bin
/tmp/research_bin/same_state /path/to/chip_summer_2048.it 10
/tmp/research_bin/it_hw_compare /path/to/chip_summer_2048.it /tmp/chip 20
```

## Ограничения

- Модель не воспроизводит кэш-промахи, hold-last и SDRAM-арбитраж; для них есть
  RTL-тесты `mixer2/run_core_cache.sh`, `run_sdram.sh`.
- `it_hw_compare` не моделирует переходы треков и soft-reset; это проверяется на
  железе.
- Разница в рампах (HW 63 кадра vs fastmix 960) остаётся; на слух/метриках
  после фиксов она мала, но при желании можно собрать `-DNORAMP`.
