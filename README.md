# HP3NX

Экспериментальный homebrew-порт **Harry Potter and the Prisoner of Azkaban для PC (KnowWonder, 2004)** на Nintendo Switch. Нативные x86-модули игры статически переводятся в C11 и собираются для ARM64; Win32, Direct3D 8, DirectInput 8, OpenAL и Bink обслуживает слой совместимости. macOS на Apple Silicon используется для разработки и проверки.

В репозитории — код порта, рекомпилятор и инструменты. **Для сборки и запуска нужна собственная совместимая копия PC-игры.** Файлы игры, сгенерированный из них C-код, иконки/обложки и готовые бинарники/NRO здесь не распространяются.

## Состояние

**Версия 0.1.0** ([изменения](CHANGELOG.md)). Игра запускается на настоящей Nintendo Switch и на macOS Apple Silicon: работают меню, уровни, звук, музыка Ogg, ролики Bink, широкий экран 16:9 (Hor+ и нерастянутый 2D HUD при 4:3-меню), управление геймпадом с консольной навигацией меню и Quick Menu (`ZL+Plus`), переключение английского и русского языков, вибрация и сохранения. Полное прохождение, точные замеры FPS на Switch и визуальная сверка с оригиналом ещё не подтверждены; Linux — `[проверить]`.

| Возможность | Что проверено |
|---|---|
| Switch | 0.1.0: сборка `.nro` (`SNX_FPU_FLOAT32=1`, `SNX_PIN=ON`, `-ffixed-x28`) запускается и работает на реальной консоли; снят и применён локальный профиль PGO (`build/pgo`), однако заметного прироста FPS PGO пока не дал. Точные замеры FPS, полное прохождение, живой `SETRES` Док ↔ Портатив, авто-пауза при отсоединении геймпада, HD Rumble 2.0 (LRA/стерео), NX-FPS / Status Monitor, `swkbdShow`, хуки HOME/сон и повторный запуск с кешем бинарников GL — `[проверить]` |
| macOS arm64 | Меню (`HPGUIController`, левый стик/крестовина, 4:3 pillarbox, легенда кнопок, Quick Menu из 10 пунктов), 16:9 Hor+ и 16:9 HUD, ролики Bink (вкл. `1024p`), звук OpenAL и музыка Ogg, переключение EN/RU (`--lang rus` и Quick Menu), уровни (`HP_Preamble.unr`, `HP3_Adv1Express.unr`, `HP3_GroundsHub.unr`, `HP3_InsideHub.unr`); **20 CTest** (включая сборку без игры и ASan+UBSan), **25 тестов рекомпилятора**, **3 теста публикации**, **12/12** модулей и **91/91** оверрайдов, дифф-тесты Unicorn на всех 12 модулях |
| Linux | Поддержка CMake/OpenGL/POSIX и CI `linux-arm64` (`-DSNX_PIN=ON`) добавлены — сборка и запуск на реальном Linux `[проверить]` |
| Русская версия | Поддержано переключение языка на лету (`--lang rus` или Quick Menu → `Language`) через оверлей `<user>/System/*.int` из `game/system/*.RUS` без изменения `game/` (отдельная перегенерация DLL не требуется); кириллица поддержана в игровых шрифтах локализации и оверлее порта |

Остаются фризы при первом появлении материалов (до заполнения кеша программ `Hp3Programs.bin`) и сохранении, дальнейшая оптимизация производительности на Switch (профиль PGO и `build/hot_order.ld` не входят в репозиторий), а также проверка полного прохождения и системных функций Switch.

## Сборка

Пошаговая инструкция: **[docs/BUILDING.md](docs/BUILDING.md)**. Основная среда разработки — macOS arm64 (также добавлена конфигурация для Linux, `[проверить]`); для Switch дополнительно нужен devkitPro.

После установки зависимостей, из корня репозитория:

```sh
python3 -m venv tools/.venv
tools/.venv/bin/python -m pip install -r tools/requirements.txt
tools/build.sh mac
ctest --test-dir build/mac --output-on-failure
```

Без игры собираются GL-пример `hp3_hello`, рантайм, HLE и 20 самостоятельных тестов. Для игрового хоста сначала нужен перевод модулей вашей копии игры (`game/system/`):

```sh
tools/.venv/bin/python -I recomp/main.py check --game game/system
tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen
tools/build.sh mac hp3_boot
build/mac/host/boot/hp3_boot --game game --user build/userdata
```

Запуск с русским текстом (если в `game/system/` есть файлы `*.RUS`):

```sh
build/mac/host/boot/hp3_boot --game game --user build/userdata --lang rus
```

Для Nintendo Switch после настройки devkitPro (рекомендуется сгенерировать дерево `build/gen-f32` с `SNX_FPU_FLOAT32=1`):

```sh
SNX_FPU_FLOAT32=1 tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen-f32
tools/build.sh switch hp3_boot_nro
```

Результат — `build/switch/host/boot/hp3_boot.nro`. Файлы той же копии игры должны находиться в `sdmc:/switch/hp3/game/`. Подробности подготовки данных, локальной генерации иконки NRO, PGO и ошибок CRC — в [docs/BUILDING.md](docs/BUILDING.md).

## Разработка

- [Сборка, запуск и тестирование](docs/BUILDING.md)
- [Управление и интерфейс](docs/CONSOLE.md)
- [Техническая разведка PE32 / UE2 / HGame.u](docs/hp3_recon.md)
- [Изменения по версиям](CHANGELOG.md)
- [Инструкции для ИИ-агентов](AGENTS.md): правила, устройство порта, проверки, состояние
- [Сторонние зависимости](THIRD_PARTY_NOTICES.md)

| Каталог | Назначение |
|---|---|
| `recomp/` | Поиск функций, анализ x86/x87, таблица 91 оверрайда и генерация C11 |
| `runtime/` | Гостевая память, загрузчик, нативные/NEON-замены, HLE Win32/D3D8/OpenAL/Bink и интеграция HP3 (`runtime/game/`) |
| `platform/`, `host/` | SDL2/OpenGL, системные хуки и телеметрия Switch, лаунчеры `hp3_boot` и `hp3_hello` |
| `cmake/` | Правила сборки сгенерированных чанков, упаковки Switch NRO и PGO |
| `tests/` | Самостоятельные тесты CTest, тесты рекомпилятора/публикации, сверка Bink и дифф-тесты Unicorn |
| `tools/` | Сборка, проверка публикации, генерация иконки, прогон карт, профилирование и перенос на Switch |

## Лицензия

Собственный код порта и инструменты распространяются по лицензии **MIT** — см. [LICENSE](LICENSE). Лицензия не распространяется на игру, её файлы и сторонние зависимости ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

Проект не связан с правообладателями *Harry Potter*, оригинальной игры, KnowWonder, Electronic Arts, Warner Bros., Unreal Engine или Nintendo. Названия используются исключительно для обозначения совместимости; права на игру и её материалы остаются у правообладателей.
