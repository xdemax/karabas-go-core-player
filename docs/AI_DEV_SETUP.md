# Среда разработки с ИИ для FPGA/железа (руководство для новичка)

Практическая схема «OpenCode + агенты/субагенты» для абстрактной платы: что поставить,
как подключить модель, как главный агент зовёт помощников и — главное — **какой контекст
ему давать**, чтобы он не угадывал.

---

## 1. Из чего состоит среда

```
[ты] → OpenCode (TUI/CLI) → модель (API или локальная)
                              ├─ инструменты: shell, read/write/edit, grep, web
                              ├─ субагенты: explore / general / reviewer / ...
                              └─ MCP-серверы: документация, базы, железо
```

OpenCode — «ханесс»: он даёт модели инструменты, сессии, права и контекст.
Модель — любая: Anthropic, OpenAI, OpenRouter, DeepSeek, Google, локальная через
Ollama/LM Studio.

Ключевая мысль: **качество результата ≈ качество контекста**, а не «ум» модели.
Модель не знает твою плату, карту регистров и почему в прошлый раз сборка падала —
это надо положить в файлы и в постановку задачи.

---

## 2. Система и зависимости

**ОС:** Linux (Ubuntu 24.04 удобнее всего), macOS или Windows + WSL2.
Вендорные FPGA-тулы (Vivado/Quartus/ISE) — Linux x86_64.

**Железо:** 16 ГБ RAM минимум (32 ГБ для Vivado), 100+ ГБ диска, SSD.

**Базовые пакеты (Ubuntu/Debian):**

```sh
sudo apt update
sudo apt install -y git curl wget jq ripgrep fd-find build-essential cmake ninja-build \
    python3 python3-venv python3-pip gtkwave
```

**Node.js LTS или Bun** — если ставишь OpenCode через npm:

```sh
sudo apt install -y nodejs npm
# или
curl -fsSL https://bun.sh/install | bash
```

**Редактор:** VS Code или Neovim — не обязателен, но удобно смотреть диффы.

**GitHub CLI (опционально):** `gh` — issue/PR/release из терминала.

**Для RTL (по желанию, но сильно помогает):**

```sh
sudo apt install -y verilator iverilog yosys
# Verible, SymbiYosys, cocotb — по мере надобности
```

---

## 3. Установка OpenCode

Официальные способы (V2):

```sh
curl -fsSL https://opencode.ai/v2/install | bash
# или
brew install anomalyco/tap/opencode-v2
npm install -g @opencode/cli
```

Проверка и запуск:

```sh
opencode --version
cd my-fpga-project
opencode
```

---

## 4. Подключение ИИ (ключи — только вне репозитория)

Внутри TUI:

```text
/connect     # выбрать провайдера и вставить ключ
/models      # выбрать модель
```

Ключи сохраняются в конфигурации OpenCode (вне проекта), а не в `opencode.jsonc`.

**Провайдеры:** Anthropic, OpenAI (в т.ч. вход через ChatGPT-план), Google, OpenRouter,
DeepSeek, OpenCode Go, Azure, Bedrock. Локальные модели — Ollama/LM Studio через
OpenAI-совместимый провайдер.

**Свой OpenAI-совместимый провайдер** — ключ через переменную окружения:

```jsonc
{
  "$schema": "https://opencode.ai/config.json",
  "providers": {
    "local": {
      "name": "Local",
      "env": ["LOCAL_API_KEY"],
      "package": "@opencode/ai/providers/openai-compatible",
      "settings": { "baseURL": "http://127.0.0.1:11434/v1" },
      "models": { "qwen3-coder": { "name": "Qwen 3 Coder" } }
    }
  },
  "model": "local/qwen3-coder"
}
```

**Гигиена ключей:**

- ключи — только через `/connect` или `{env:...}`, никогда в git;
- `.gitignore`: `.env`, `*.key`, локальные конфиги с секретами;
- отдельный ключ на проект/машину, лимиты на провайдере;
- не вставлять ключи в промпты, логи и скриншоты.

**MCP-серверы** (доступ к внешней документации/базам/железу):

```sh
opencode mcp add <name> --global --url <remote-url>
opencode mcp list
```

Если сервер требует OAuth — вход через `/mcps`, токен не вставлять в конфиг.

---

## 5. Файлы проекта, которые читает ИИ

```
my-board/
  AGENTS.md            # правила, команды сборки/тестов, «что нельзя»
  opencode.jsonc       # модель, права, агенты
  Makefile             # lint / sim / synth — единые точки входа
  docs/
    board.md           # клоки, пины, память, карта адресов, загрузка
    registers.md       # карта MMIO: адрес/биты/сброс/доступ
    interfaces.md      # AXI/Wishbone/SPI, разрядности, тайминги, CDC
    formats.md         # форматы файлов/данных, эталонные значения
    TESTING.md         # как проверять, что считается «зелёным»
  rtl/
    top.v
    bus/
  sim/
    tb_*.v
    models/            # golden-модели, поведенческие модели
  constraints/         # .xdc / .sdc / .qsf / .lpf / .cst
  scripts/
  sw/
  third_party/         # не редактировать
```

`AGENTS.md` читается автоматически (глобальный — `~/.config/opencode/AGENTS.md`,
проектный — в корне). Это **постоянный контекст**: то, что должно действовать всегда.

---

## 6. Какой контекст надо правильно указывать (главное)

Контекст делится на три слоя. Если хотя бы один пуст — ИИ начинает угадывать.

### 6.1. Постоянный контекст (файлы в репозитории)

| Файл | Что фиксирует | Почему критично |
|---|---|---|
| `AGENTS.md` | команды сборки/тестов, правила, запреты, стиль | ИИ не изобретает свои команды и не трогает чужое |
| `docs/board.md` | клоки, сброс, пины, память, карта адресов, загрузка | Без него RTL «логически верен», но не работает на плате |
| `docs/registers.md` | MMIO: смещение, биты, доступ, значение после сброса | Драйвер и RTL не расходятся |
| `docs/interfaces.md` | протоколы, разрядности, latency, handshake, CDC | Ошибки стыковки ловятся до синтеза |
| `docs/TESTING.md` | что считается проверкой, эталон, допуски | «Готово» = тест зелёный, а не «выглядит правильно» |
| `docs/*_TZ.md` / `*_DESIGN.md` | ТЗ и принятые решения | Чтобы не переизобретать и не спорить заново |

**Что писать в `docs/board.md` (минимум):**

- имя платы, ревизия, FPGA и корпус, скорость;
- все клоки: источник, частота, домен, чем генерируется;
- сбросы: источник, полярность, синхронный/асинхронный, длительность;
- память: тип, объём, разрядность, тайминги, адресное окно;
- периферия: аудио-ЦАП, SD, видео, кнопки — адреса/пины/протокол;
- карта адресов CPU и MMIO (или ссылка на `registers.md`);
- пины и ограничения (или ссылка на `constraints/`);
- как загружается прошивка/битстрим, что видно на экране при старте;
- известные эрраты и «так не делать».

**Что писать в `docs/interfaces.md`:**

- имя интерфейса и направление;
- сигналы, разрядность, полярность, клок;
- handshake: `valid/ready`, `req/ack`, таймауты, что делать при отмене;
- latency и пропускная способность (такт/байт), burst-правила;
- CDC: какие домены, где синхронизаторы, какие сигналы квазистатические;
- поведение при reset и при ошибке.

**Правило:** если факт нельзя вывести из кода — он должен быть в `docs/`.
Если факт изменился — обнови `docs/` в том же коммите.

### 6.2. Контекст задачи (в сообщении)

Шаблон постановки — 6 пунктов, иначе ИИ додумает:

```text
Цель:        что должно измениться в поведении (одно предложение).
Где:         файлы/модули/ветка, которые точно относятся к делу.
Ограничения: что нельзя менять, какие бюджеты (площадь, такты, RAM, latency).
Критерий:    как понять, что готово (тест, число, Timing Score, звук).
Проверка:    какие команды запустить и что в выводе считается успехом.
Отчёт:       что вернуть (файлы, коммит, известные ограничения).
```

Пример плохого и хорошего задания:

```text
Плохо: «сделай микшер быстрее»

Хорошо:
Цель: убрать 97% CPU из fastmix для IT, звук не хуже openmpt.
Где: src/sw/it_fpga.c, src/rtl/sound/hw_mixer2/, docs/HW_MIXER_TDM_TZ.md §5.
Ограничения: 32 голоса, 1562.5 такта/сэмпл, не трогать SID/AY,
             сборка по умолчанию не меняется.
Критерий: golden-тест 794/0, Timing Score 0, CPU < 20% на chip_summer.
Проверка: sh src/sim/mixer2/run.sh; make -C src go.
Отчёт: файлы, коммит, что осталось, допущения.
```

### 6.3. Оперативный контекст (по ходу работы)

- вывод команд — **фильтрованный**: `... 2>&1 | tail -40`, `grep -iE "error|warning"`;
- diff — `git diff --stat`, потом точечно нужные файлы;
- чтение — диапазонами (`sed -n 'A,Bp'`), поиск — `rg -n`;
- ошибку давать целиком, но без мегабайт лога: первые/последние строки + код;
- при смене темы — **новая сессия**, длинную — `/compact`.

### 6.4. Чего в контекст НЕ давать

- весь репозиторий целиком «на всякий случай» — это шум и деньги;
- устаревшие доки и чужие TODO без пометки «устарело»;
- сгенерированные файлы, бинарники, `third_party/`;
- секреты, ключи, токены, персональные данные;
- несколько противоречащих задач в одном сообщении.

### 6.5. Бюджет контекста

- одна задача — одна сессия; не тащить вчерашний лог;
- 5–10 файлов — норма; 50 — уже плохо;
- большой файл — не целиком, а нужный диапазон + описание;
- если задача длинная — `/compact` на логических границах;
- субагенту давать **самодостаточное** задание: у него чистый контекст.

---

## 7. Агенты и субагенты: как главный ИИ зовёт помощников

Встроенные:

| Агент | Роль |
|---|---|
| **Build** | основной: пишет код, запускает команды |
| **Plan** | исследует и планирует без правок |
| **General** | субагент для многошаговых задач |
| **Explore** | только чтение/поиск |

Свои агенты — Markdown в `.opencode/agents/` (проект) или
`~/.config/opencode/agents/` (глобально).

**Ревьюер без права править и запускать:**

```md
---
description: Reviews RTL changes for correctness and regressions
mode: subagent
model: anthropic/claude-sonnet-5-5#high
permissions:
  - action: edit
    resource: "*"
    effect: deny
  - action: shell
    resource: "*"
    effect: deny
---

Review the current changes. List findings in severity order with file/line.
```

**Реализатор одной задачи:**

```md
---
description: Implements one small RTL task and commits it
mode: subagent
model: anthropic/claude-sonnet-5-5
steps: 12
---

Implement the task. Add a test. Commit with a clear message.
```

Главный агент запускает их обычной фразой:

```text
Use the reviewer subagent to audit the changes since the last commit.
Use the general subagent to add a UART testbench and commit it.
```

Права на запуск субагентов:

```jsonc
{
  "agents": {
    "build": {
      "permissions": [
        { "action": "subagent", "resource": "*", "effect": "allow" },
        { "action": "subagent", "resource": "reviewer", "effect": "allow" }
      ]
    }
  }
}
```

Практика:

- ревьюеру — `edit: deny`, `shell: deny`;
- реализатору — `shell: ask` для `git push`, `rm`, `make`;
- каждому агенту — своя модель и `steps`;
- субагент получает **чистый контекст** и возвращает отчёт — лучший способ аудита;
- родитель может ограничить, каких субагентов разрешено звать;
- параллельные субагенты — только на непересекающихся файлах.

**Цикл:** задание → код → тест → аудит свежим контекстом → правки → коммит.
Аудит «тем же взглядом» почти не ловит ошибки.

---

## 8. Где брать описания плат и ядер

**Плата (board support):**

- сайт производителя: schematic PDF, BOM, pinout, clock tree, reference designs;
- репозиторий платы: файлы ограничений (`.xdc` Xilinx, `.qsf/.sdc` Intel,
  `.lpf` Lattice, `.cst` Gowin), примеры;
- даташиты микросхем: SDRAM/DDR, PHY, аудио-ЦАП, flash, питание.

**Стандарты интерфейсов:**

- Arm AMBA AXI4 / AXI-Stream / APB (спецификации Arm);
- Wishbone (OpenCores);
- JTAG, SPI, I2C — даташиты и app notes.

**Открытые ядра и примеры:**

- <https://opencores.org> — старые, но полезные ядра;
- <https://github.com/alexforencich/verilog-axi> — AXI/Wishbone, Ethernet, UART;
- <https://github.com/ZipCPU/wb2axip> — мосты и верификация;
- <https://github.com/pulp-platform> — SoC-компоненты;
- <https://github.com/chipsalliance> — стандарты и инфраструктура;
- <https://github.com/enjoy-digital/litex> — SoC-генератор и экосистема ядер;
- <https://github.com/fusesoc/fusesoc> — пакетный менеджер ядер (CAPI);
- <https://github.com/lowRISC> — примеры SoC;
- MiSTer-ядра — практические примеры для старых систем.

**Инструменты:**

- симуляция: **Verilator**, **Icarus Verilog**, **cocotb**, **GTKWave/Surfer**;
- линт: Verilator `--lint-only`, **Verible**;
- формальные: **SymbiYosys** (yosys + sby);
- синтез: вендорные (Vivado, Quartus, Diamond, Gowin EDA) или
  открытые **Yosys + nextpnr** для Lattice/Gowin;
- сборка: Make/CMake, **FuseSoC**, LiteX.

---

## 9. Рабочий цикл

1. **Plan:** «прочитай `docs/board.md`, `docs/registers.md`, `docs/interfaces.md`,
   предложи шаги, ничего не меняй».
2. **Build:** маленькая задача → код → тест.
3. **Проверка:** `make lint`, `make sim`, при возможности синтез/тайминг.
4. **Аудит:** отдельный субагент-ревьюер с чистым контекстом.
5. **Коммит:** что изменено, какие тесты, какие ограничения.

Экономия:

- не запускать полную сборку без нужды (сначала линт/симулятор);
- маленькие диффы и точные задания;
- аудит — всегда свежим контекстом;
- ключи и секреты — вне репозитория.

---

## 10. Чек-лист новичка

- [ ] Linux/WSL2, git, Python, Node/Bun;
- [ ] OpenCode установлен, `/connect` + `/models` работают;
- [ ] `opencode.jsonc` с `$schema`, моделью и правами;
- [ ] `AGENTS.md` с командами сборки/тестов и правилами;
- [ ] `docs/board.md`, `docs/registers.md`, `docs/interfaces.md`;
- [ ] симулятор (Verilator/Icarus) и `make sim`;
- [ ] ревьюер-субагент без правок;
- [ ] ключи только через `/connect`/env, `.gitignore` настроен;
- [ ] первая задача: «прочитай docs, предложи план, добавь тест к модулю X».

---

## 11. Готовые шаблоны

Рядом лежит каталог `docs/ai_dev_setup/`:

- `AGENTS.md.example` — правила и команды;
- `opencode.jsonc.example` — модель, права, агенты;
- `board.md` — паспорт платы;
- `registers.md` — карта MMIO;
- `interfaces.md` — контракты интерфейсов;
- `TASK.md.example` — шаблон постановки задачи.

Скопировать в свой проект:

```sh
cp docs/ai_dev_setup/AGENTS.md.example ./AGENTS.md
cp docs/ai_dev_setup/opencode.jsonc.example ./opencode.jsonc
mkdir -p docs && cp docs/ai_dev_setup/{board,registers,interfaces}.md docs/
```

Архив всей документации: `AI_DEV_SETUP_2026-11-27.zip` (и `.tar.gz`), см. отчёт в чате.
