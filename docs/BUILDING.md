# Сборка и запуск

Все команды выполняются из корня репозитория. Проверенная платформа разработки — macOS arm64. Поддержка сборки на Linux добавлена в CMake (`PkgConfig`, OpenGL 4.1 core, `SNX_PIN` доступен на Linux ARM64 GCC; сборка и запуск на реальном Linux — `[проверить]`). Windows как хост пока не поддерживается.

## Зависимости macOS

Нужны Command Line Tools for Xcode (Apple Clang), Python 3.11+, CMake 3.20+, Ninja, SDL2, libogg/libvorbis, FFmpeg и FreeType. OpenAL берётся из системного framework.

Установите недостающие инструменты:

```sh
xcode-select --install
brew install python cmake ninja sdl2 libogg libvorbis ffmpeg freetype
python3 -m venv tools/.venv
tools/.venv/bin/python -m pip install -r tools/requirements.txt
```

CMake ищет библиотеки в `$HOMEBREW_PREFIX`, `/opt/homebrew`, `/usr/local` и через `PkgConfig` (при наличии). Python-зависимости (`pefile`, `capstone`, `unicorn`, `olefile`, `Pillow`) устанавливаются через pip в `tools/.venv`.

## Зависимости Linux (`[проверить]`)

На Ubuntu/Debian требуются компилятор C/C++, CMake, Ninja, `pkg-config`, Python 3.11+ и dev-пакеты библиотек:

```sh
sudo apt install build-essential cmake ninja-build pkg-config \
    libsdl2-dev libgl-dev libopenal-dev libvorbis-dev libogg-dev \
    libavcodec-dev libavutil-dev libfreetype-dev
```

Сборка без игры (на Linux ARM64 с GCC можно дополнительно включить `-DSNX_PIN=ON`):

```sh
cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/linux
ctest --test-dir build/linux --output-on-failure
```

## Проверка без игры

```sh
tools/build.sh mac
ctest --test-dir build/mac --output-on-failure
tools/.venv/bin/python -I tests/test_recomp.py
python3 -I tests/test_public.py
python3 -I tools/check_public.py --history
build/mac/host/hello/hp3_hello --frames 60
```

CTest запускает 20 синтетических тестов рантайма, HLE, графики, конфигурации, меню и вибрации: `rep_test`, `fist_test`, `crand_test`, `qsort_test`, `perf_ovr_test`, `vmem_test`, `heap_test`, `clock_scale_test`, `nxfps_test`, `d3d8_ps_test`, `d3d8_cs_test`, `d3d8_modes_test`, `camera_aspect_test`, `hud_aspect_test`, `input_ui_test`, `rumble_test`, `wfile_test`, `wfile_no_cache_test`, `bink_test`, `config_test`. `tests/test_recomp.py` проверяет модули рекомпилятора без файлов игры (25 тестов). GL-пример `hp3_hello` открывает окно и проверяет DXT1; он требует графического сеанса и запускается отдельно от CI.

Сборка и прогон CTest под санитайзерами (ASan + UBSan):

```sh
tools/build.sh mac-san
ctest --test-dir build/mac-san --output-on-failure
```

Цели `hp3_boot` и `difftest_*` появляются только после генерации соответствующих модулей (`build/gen/` или `SNX_GEN_DIR`).

## Подготовка своей игры

Нужна установленная **PC-версия KnowWonder *Harry Potter and the Prisoner of Azkaban* (2004)**, а не консольное издание. Поместите её в `game/` (~797 МиБ):

```text
game/
  system/        hppoa.exe, 11 DLL, пакеты .u (HGame.u, kwGame.u, ...), Default.ini, defuser.ini, *.int / *.RUS
  maps/          .unr
  textures/      .utx
  StaticMeshes/  .usx
  Animations/    .ukx
  sounds/        .uax
  music/         .ogg
  Movies/        .bik
  help/          hppoalogo.bmp, иконки
```

Все 12 нативных модулей перечислены в `recomp/addrmap.json`. Проверенная сборка использует DLL от 2004-05-03 и распакованный `hppoa.exe` (база `0x10900000`) без шифрования SafeDisc. Защищённый SafeDisc `hppoa.exe` с диска напрямую не подходит: его код зашифрован и статически не рекомпилируется. Репозиторий не содержит исполняемых файлов игры и не предоставляет способ их получения. Другие издания не считаются совместимыми без проверки.

`game/`, `disc/` и `original/` используются только для чтения; регистр имён каталогов (`system`/`System`, `maps`/`Maps`) значения не имеет благодаря регистронезависимому VFS. Все настройки, логи и сохранения пишутся в отдельный пользовательский каталог (`--user`).

## Перевод модулей и запуск на macOS

Перед генерацией проверьте совместимость каталога игры (наличие 12 модулей, отсутствие шифрования SafeDisc, совпадение всех **91/91** сигнатур и экспортов `recomp/overrides.py`, а также 5 каталогов ассетов):

```sh
tools/.venv/bin/python -I recomp/main.py check --game game/system
```

Перевод и запуск (генерация по умолчанию параллельна на всех ядрах; `-j N` / `--jobs N` задаёт число процессов, `--only Engine.dll` пересобирает один модуль):

```sh
tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen
tools/build.sh mac hp3_boot
build/mac/host/boot/hp3_boot --game game --user build/userdata
```

Генерация и первая сборка занимают несколько минут. `build/gen/` содержит C-код, полученный из локальной копии игры, и никогда не коммитится. При смене исходных DLL или рекомпилятора повторите генерацию и сборку.

Полезные варианты запуска `hp3_boot`:

```sh
# Проверка загрузки всех 12 DLL и DllMain без входа в игру
build/mac/host/boot/hp3_boot --game game --user build/userdata-check --dlls-only

# Запуск конкретной карты на 30 секунд
build/mac/host/boot/hp3_boot --game game --user build/userdata-check --seconds 30 -- HP3_Adv1Express.unr

# Запуск с русским интерфейсом и текстами (если в game/system/ есть *.RUS)
build/mac/host/boot/hp3_boot --game game --user build/userdata --lang rus

# Пакетный прогон карт (headless или с графикой)
tools/.venv/bin/python -I tools/test_maps.py --boot build/mac/host/boot/hp3_boot --game game --user build/test-maps --headless --seconds 20
```

### Основные флаги `hp3_boot`

| Флаг | Назначение |
|---|---|
| `--game <dir>` | Каталог игры только для чтения (по умолчанию `game` на macOS, `sdmc:/switch/hp3/game` на Switch) |
| `--user <dir>` | Пользовательский оверлей для сейвов, логов, `HP3.ini`, `hppoa.ini`, `User.ini` (`build/userdata` / `sdmc:/switch/hp3/user`) |
| `--lang eng\|rus` | Переопределить язык текста (`eng`/`en`/`int` или `rus`/`ru`); приоритетнее `[Port] Language` в `HP3.ini` |
| `--res WxH\|0` | Начальное разрешение (`1280x720` по умолчанию на macOS, нативный экран на Switch; `0` не трогает `hppoa.ini`) |
| `--headless` | Запуск без SDL с `Engine.NullRenderDevice` |
| `--seconds N` | Штатно завершить работу через `N` секунд со сбросом логов |
| `--dlls-only` | Загрузить 12 модулей, выполнить `DllMain` и выйти без входа в `hppoa.exe` |
| `--env NAME=VAL` | Задать переменную окружения внутри процесса (удобно для `nxlink`) |
| `--prof <file>` | Включить сэмплирующий профайлер (`--prof-after S`, `--prof-for S`) |
| `--pgo-dump S` | Сбросить счётчики PGO на Switch через `S` секунд (в сборке `switch-pgo`, по умолчанию `300`) |
| `-- <args...>` | Передать оставшиеся аргументы напрямую в `hppoa.exe` (например, имя карты или `-nosound`) |

## Английский и русский языки

Если ваша копия игры содержит парные файлы локализации в `game/system/` (`BumpDialog.{ENG,RUS}`, `HpDialog.{ENG,RUS}`, `HpMenu.{ENG,RUS}`, `SaveTips.{ENG,RUS}`), порт переключает язык **без изменения `game/`** и без отдельной перегенерации DLL:

- Выбор русского (`--lang rus`, `[Port] Language=rus` в `<user>/System/HP3.ini` или **Quick Menu → Language → `< Русский >`**) копирует `*.RUS` (CP1251) в `<user>/System/*.int` через оверлей VFS, оставляя `[Engine.Engine] Language=int` в `hppoa.ini` (чтобы `Core.int`, `Engine.int` и `Cutscenes/*.int` продолжали загружаться), и переключает оверлей/Quick Menu на русский.
- Выбор английского (`--lang eng` или `< English >`) удаляет оверлейные `*.int` (либо копирует `*.ENG`, если `game/system/*.int` отличается от английского).
- Изменение языка в Quick Menu сохраняется в `<user>/System/HP3.ini` и вступает в силу для игровых меню и диалогов после перезапуска.

## Nintendo Switch

Установите [devkitPro](https://devkitpro.org/wiki/Getting_Started) и пакеты Switch. Команда требует прав администратора:

```sh
sudo dkp-pacman -S switch-dev switch-sdl2 switch-mesa switch-glad switch-libdrm_nouveau switch-openal-soft switch-libvorbis switch-libogg switch-ffmpeg switch-zlib switch-freetype
```

По умолчанию используется `/opt/devkitpro`; для другого каталога задайте `DEVKITPRO`. Для лучшей производительности на Cortex-A57 рекомендуется сгенерировать отдельное float32-дерево `build/gen-f32` (`tools/build.sh switch` подхватывает его автоматически, включает `SNX_PIN=ON`, `-ffixed-x28` и `-fvisibility=hidden`):

```sh
SNX_FPU_FLOAT32=1 tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen-f32
tools/build.sh switch hp3_boot_nro
```

Результат — `build/switch/host/boot/hp3_boot.nro`. Скопируйте локально собранный NRO и данные на SD-карту:

```text
sdmc:/switch/hp3/
  hp3_boot.nro
  game/
    system/...
    maps/...
    textures/...
    sounds/...
    music/...
    Movies/...
    Animations/...
    StaticMeshes/...
    help/...
  user/              # создаётся автоматически (сейвы, HP3.ini, hppoa.ini, User.ini, логи)
```

Запускайте hbmenu в режиме **title override** (удерживайте `R` при запуске установленной игры): applet-режима через Album недостаточно для окна гостевой памяти 1 ГБ. Консоль должна быть настроена для запуска homebrew.

Лог без `nxlink` пишется в `sdmc:/switch/hp3/user/hp3.log`, лог движка — в `user/System/hppoa.log`. Управление и `HP3.ini` описаны в [docs/CONSOLE.md](CONSOLE.md).

Запуск по сети через netloader (кнопка `Y` в hbmenu):

```sh
/opt/devkitpro/tools/bin/nxlink -s -a <SWITCH_IP> build/switch/host/boot/hp3_boot.nro
```

Заливка каталога `game/` через ftpd / sys-ftpd / DBI (пропускает уже залитые файлы того же размера):

```sh
tools/.venv/bin/python -I tools/switch_upload.py --host <SWITCH_IP> game /switch/hp3/game
```

Иконка NRO создаётся локально в `build/icon/hp3.jpg` скриптом `tools/make_icon.sh` из `game/help/hppoalogo.bmp`, если файл есть; иначе используется стандартная иконка libnx. Иконка в репозиторий не добавляется.

### PGO и порядок секций на Switch (необязательно)

```sh
# 1. Инструментированная сборка (build/switch-pgo/host/boot/hp3_boot.nro)
tools/build.sh switch-pgo hp3_boot_nro
# 2. Прогон на Switch до сброса *.gcda в sdmc:/switch/hp3/pgo/ (по умолчанию через 300 с или --pgo-dump <с>)
# 3. Загрузка профиля по FTP в build/pgo/ (создаёт build/pgo/stamp)
python3 -I tools/pgo_fetch.py <SWITCH_IP>
# 4. Пересборка с профилем (SNX_PGO= отключает PGO)
tools/build.sh switch hp3_boot_nro
```

Профиль PGO и `build/hot_order.ld` (`tools/probe/hotorder.py`) локальны и не распространяются вместе с исходниками.

## Частые проблемы

| Симптом | Проверка |
|---|---|
| Нет цели `hp3_boot` | Сначала выполните `recomp/main.py gen`, затем снова `tools/build.sh` |
| `recomp check` сообщает о SafeDisc / высокой энтропии `hppoa.exe` | Зашифрованный SafeDisc `hppoa.exe` с диска не подходит; нужен распакованный `hppoa.exe` с базой `0x10900000` |
| Ошибка CRC модуля | `hp3_boot` и DLL в `game/system/` должны быть из одной копии игры; перегенерируйте код и пересоберите |
| `difftest` расходится по float (> `1e-12`) | Сборка `build/mac` использует `build/gen-f32`; перегенерируйте `build/gen` без `SNX_FPU_FLOAT32=1` |
| Не найден `SDL2` / FFmpeg / FreeType | Проверьте зависимости Homebrew и архитектуру arm64 |
| Ошибка выделения памяти на Switch | Запускайте hbmenu через title override (`R` на игре), а не через Album |
| `--lang rus` показывает английский текст | Проверьте наличие `game/system/{BumpDialog,HpDialog,HpMenu,SaveTips}.RUS` и перезапустите игру |
| Чёрные поля по бокам в меню | Ожидаемо при `MenuAspect4x3=True` (по умолчанию): меню HP3 рассчитаны на 800×600 (4:3), 3D-геймплей идёт в 16:9 Hor+. Переключается в Quick Menu (`ZL+Plus`) |
| Ловушка HLE / неизвестный адрес | Сохраните адрес, имя модуля и фрагмент `hp3.log`/`hppoa.log`; разбор падений Switch — `tools/probe/crash.py` |

Дифф-тесты с Unicorn (`tests/difftest/run_all.sh`) и сверка аудио Bink (`tests/bink/compare.py`) требуют локальных файлов игры и описаны в [AGENTS.md](../AGENTS.md). Они не запускаются публичным CI.
