# AGENTS.md

Инструкции для ИИ-агентов, работающих в этом репозитории.

HP3NX — статический порт **Harry Potter and the Prisoner of Azkaban для PC (KnowWonder, 2004, Unreal Engine 2)** на Nintendo Switch (homebrew NRO). Нативный x86-32 код игры переводится в C11 (`recomp/`), Win32/Direct3D 8/DirectInput 8/OpenAL/Bink реализует слой HLE (`runtime/`). Основная машина разработки — macOS arm64, цель — Nintendo Switch (devkitA64, libnx, SDL2, Mesa). Архитектура основана на `shrekNX`.

Пользовательские документы — `README.md`, `docs/BUILDING.md`, `docs/CONSOLE.md`, `CHANGELOG.md`. Обновляй их, когда меняется поведение, сборка или управление.

---

## Правила

1. **Не изменяй `game/`, `disc/`, `original/`** — это локальная копия игры. Всё рабочее пиши в `build/`.
2. **Не добавляй в git ничего из игры и ничего, полученного из неё:** файлы игры, образы дисков (`.NRG`/`.iso`), сгенерированный C (`build/gen*`), иконки/скриншоты, дампы пакетов, дизассемблерные листинги, NRO/ELF, портативные сборки (`HP3NX-macOS/`), профили PGO, сейвы, логи. Перед каждым коммитом запускай `python3 -I tools/check_public.py` и просматривай дифф: проверка ловит пути и форматы, но не происхождение текста.
3. **Не используй утёкшие исходники Unreal Engine.** Можно: дизассемблировать бинарники локальной копии, публичные заголовки UT2003/UT2004 для модов, документацию Epic, открытый код с совместимой лицензией — с указанием источника. Wine (`dlls/d3d8`, `wined3d`) и DXVK читай как спецификацию, код не копируй.
4. **Данные игры недоверенные.** Python, который их читает, запускай с `-I`, пути передавай аргументами, скрипты держи вне каталогов с данными. `hppoa.exe` не запускай нативно.
5. **Не выполняй `sudo`, установку системных пакетов и запуск на Switch.** Подготовь точную команду и попроси выполнить её. Не отправляй ничего в удалённые репозитории без явной просьбы.
6. **Не распространяй бинарники и сгенерированный код** ни в коммитах, ни в CI, ни в выпусках: в них переведённый код игры.
7. **Не выдавай догадку за факт.** Непроверенное помечай «`[проверить]`». Результаты macOS и Switch указывай раздельно; поведение консоли по проверке на маке не утверждай.
8. **Адреса пиши с модулем и экспортным именем** по нашей карте: `Engine.dll!0x121191e0 (UGameEngine::SaveGame)`.
9. Код, комментарии, документация и сообщения коммитов — по-русски (для новых/обновляемых файлов).
10. Приоритет — «работает как на ПК»; адаптация под геймпад и широкий экран — после.

---

## Проверка изменений

* **Всегда (без игры, как в CI):**
  ```sh
  tools/build.sh mac && ctest --test-dir build/mac --output-on-failure
  tools/.venv/bin/python -I tests/test_recomp.py
  python3 -I tests/test_public.py && python3 -I tools/check_public.py --history
  ```
  Под санитайзерами (ASan+UBSan): `tools/build.sh mac-san && ctest --test-dir build/mac-san --output-on-failure`.
* **Если есть `game/`** — перегенерируй затронутые модули и запусти сценарий:
  ```sh
  tools/.venv/bin/python -I recomp/main.py check --game game/system
  tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen [модули]
  tools/build.sh mac hp3_boot
  build/mac/host/boot/hp3_boot --game game --user build/userdata --seconds 30 -- HP3_Adv1Express.unr
  tools/.venv/bin/python -I tools/test_maps.py --boot build/mac/host/boot/hp3_boot --game game --user build/test-maps --seconds 20
  ```
  Нет `game/` — явно укажи, что игровое поведение не проверено.
* **Рекомпилятор** — дифф-тесты всех 12 модулей (`tests/difftest/run_all.sh 200 4`). Критерий: отсутствие новых регрессий. Для изменений обмена регистрами — `SNX_REGCHECK=1` при генерации.
* **Новая логика** — тест в `tests/rt` (синтетика, CTest) или сценарий запуска. Каждое исправление закрепляй тестом.
* После заметных изменений обновляй раздел «Состояние» этого файла и, если это видно пользователю, `CHANGELOG.md`.

---

## Карта репозитория

| Путь | Что там |
|---|---|
| `recomp/` | `main.py` (CLI `check`/`discover`/`gen`, `--jobs`), `image.py`, `x86.py`, `x87.py`, `discover.py`, `flags.py`, `regs.py`, `emit.py`, `gen.py`, `overrides.py` (91 оверрайд), `addrmap.json` |
| `runtime/` | `abi.h` (CPU, память, `RT_ICALL`), `gen_rt.h`, `rt.c` (паузируемые/масштабируемые часы), `loader.c`, `vmem.c`, `heap.c`, `process.c`, `icall_pin.c`, `overrides_{crt,core,engine,launch}.c`, `ovr_orig_weak.c`, `ini_cache.h`, `crt_math.h` |
| `runtime/hle/` | `kernel32*.c`, `vfs.c`, `user32.c`, `gdi32.c`, `advapi32.c`, `misc.c` (вкл. `ImmDisableIME`), `wsock32.c`, `com.c`, `ddraw.c`, `d3d8*.c`, `gl_cs.c`, `overlay.c`, `dinput8.c`, `openal.c`, `vorbisfile.c`, `bink*.c` |
| `runtime/game/` | знание о структурах UE2/HP3: `uobj.c`, `menu.c` (`HPGUIController`, вкладки `HPPageMainMenu`/`Tab_Options`, патчинг ПК-настроек, `swkbdShow`), `rumble.c` (HD Rumble 2.0 для HP3), `potion.c` (заглушка, т. к. колеса зелий в HP3 нет) |
| `host/boot/` | `main.c`, `input.c` (SDL → WM/DirectInput, Quick Menu из 10 пунктов, `HP3.ini`, `SNX_KEYS`), `config.c` (`hppoa.ini`, `User.ini`, оверлей EN/RU), `rumble_mix.c`, `prof.c` |
| `host/hello/`, `platform/` | проверка GL/DXT1 (`hp3_hello`); окно SDL, GL и `appletHook` (`window.c`), память Switch (`switch/mem.c`), SaltyNX/NX-FPS (`switch/nxfps.{h,c}`) |
| `cmake/` | `hp3.cmake` (`hp3_add_app`, Switch NACP/NRO), `gen.cmake` (`SNX_PIN`, `SNX_PGO`, `build/gen-f32`, чанки 12 модулей) |
| `tests/` | `rt/` (20 тестов CTest), `bink/` (сверка с ffmpeg), `difftest/` (Unicorn, нужна игра), `test_recomp.py` (25 тестов), `test_public.py` (3 теста) |
| `tools/` | `build.sh`, `check_public.py`, `make_icon.sh`, `test_maps.py`, `switch_upload.py`, `pgo_fetch.py`, `cc_partition.sh`, `probe/` (`prof.py`, `crash.py`, `hotorder.py`, ...), `recon/` (PE, `.u`, архивы) |
| `docs/` | `BUILDING.md`, `CONSOLE.md`, `hp3_recon.md` (подробная карта смещений, экспортов и классов `HGame.u`) |

---

## Игра (HP3)

* UE2, ветка KnowWonder (`ENGINE_VERSION = 2226`, пакеты версии 129, licensee 0). Вся игровая/UI-логика написана на UnrealScript в `HGame.u` (11,25 МиБ, 675 классов) поверх `KWGame.dll` (12 нативных классов); отдельной `HGame.dll` нет.
* Рекомпилируются 12 модулей: `hppoa.exe` (база `0x10900000`, **без `.reloc`**, `SizeOfImage` округляется до `0x68000`, внутреннее имя экспортов `Game.exe`), `Core`, `Engine`, `D3DDrv`, `Window`, `WinDrv`, `GUI`, `IpDrv`, `Fire`, `KWGame`, `ALAudio`, `msvcr70`.
* Заменяются хостом: `ogg`/`vorbis`/`vorbisfile` → `libvorbisfile`, `DefOpenAL32` → OpenAL, `binkw32` → собственный контейнер/аудиодекодер + `libavcodec`, `IFC23` → заглушки, `imm32!ImmDisableIME` → заглушка. Не используются: `Vehicles.dll`, `UWeb.dll`, `Editor.dll`, `OpenGLDrv.dll`, `PixoDrv.dll`, `binkmake`, `radutil`, `DrvMgt.dll`.
* Основные карты: `HP_Preamble.unr`, `HP3_Adv1Express.unr`, `HP3_GroundsHub.unr`, `HP3_InsideHub.unr`, `HP3_DungeonHUB.unr`.
* Конфиги: `<user>/System/hppoa.ini` (из `Default.ini`, `ReduceMouseLag=False`, `UseJoystick=True`), `<user>/System/User.ini` (из `defuser.ini`), `<user>/System/HP3.ini` (настройки порта).
* Русский язык: работает поверх тех же 12 DLL через оверлей `*.RUS` (CP1251) → `<user>/System/*.int` (`boot_config_apply_language` в `host/boot/config.c`); `hppoa.ini` `[Engine.Engine] Language` всегда остаётся `int`.

---

## Архитектура и инварианты

**Карта адресов** (`recomp/addrmap.json`, окно гостя 1 ГБ = `RT_WINDOW`): PEB `0x00010000`, TEB `0x00011000 + 0x1000·i`, трамплины HLE с `0x00100000`, стеки и `VirtualAlloc` `0x01000000–0x0FFFFFFF`, образы `0x10000000–0x1FFFFFFF`, куча `0x20000000–0x3FFFFFFF`. Базы: Core `0x10100000`, Fire `0x10500000`, IpDrv `0x10700000`, `hppoa.exe` `0x10900000`, Window `0x11000000`, WinDrv `0x11100000`, Engine `0x12000000`, D3DDrv `0x12800000`, GUI `0x12A00000`, KWGame `0x12B00000`, ALAudio `0x12C00000`, msvcr70 `0x13000000`.

**Оверрайды (`recomp/overrides.py`, 91 запись):** `Core.dll` (22 — включая NEON `FMatrix`/`FCoords`, поиск полей/функций, `FMemStack::PushBytes`, POD-копию `UStructProperty` и опкоды VM `exec*Variable`), `hppoa.exe` (4 — `FArchiveFile*`, `FConfigCacheIni::GetString`, `FileSize`), `Engine.dll` (18 — Hor+ 16:9, 16:9 HUD, `SaveGame`/`Flush`, NEON `BoxCheck`/`SphereCheck`, `MeshSkinVerts`, `USpriteEmitter::FillVertexBuffer`, 1-проходное GPU-размытие теней, `GetAnimNamed`, `FPoly::*`, `UModel::PointRegion`, `AActor::UpdateTimers`), `D3DDrv.dll` (3 — прямой `d3d8_direct.h`), статический `memcpy` (9), `msvcr70.dll` (35). Подробные смещения и адреса — в [docs/hp3_recon.md](docs/hp3_recon.md).

**Инварианты рекомпилятора и рантайма:**
* Не передавай `&локальная` регистра гостя в хелперы (`grep -rhoE '&(eax|ecx|edx|ebx|ebp|esi|edi)\b' build/gen` должно быть пусто).
* Под `SNX_PIN` (Switch и Linux ARM64 GCC) `eax..edi` закреплены в `x19..x26`, `m` в `x27`, `CPU *c` в `x28` (`-ffixed-x28`); код только без закрепления — в `G_(...)`, только с ним — в `P_(...)`.
* В `runtime/hle/kernel32_file.c` сохраняй 4 КБ-выровненные промежуточные буферы I/O для Horizon OS IPC (`HipcMapAlias` снимает права записи/доступа со страниц буфера на время `fsFileWrite`/`fsFileRead`).
* В `build/hot_order.ld` первая строка должна оставаться `KEEP (*(.crt0))`, иначе `elf2nro` затрёт функцию заголовком NRO.
* Шейдеры в `d3d8_ff.c`/`d3d8_ps.c` держи в рамках GL 4.1 core (macOS), даже если Switch даёт GL 4.3. Кеши программ: `<user>/System/Hp3Programs.bin` и `Hp3ProgramBins.bin`.

---

## Команды

```sh
tools/build.sh mac|mac-san|switch|switch-pgo [цели]
tools/.venv/bin/python -I recomp/main.py check --game game/system
tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen [-j N] [модули]
SNX_FPU_FLOAT32=1 tools/.venv/bin/python -I recomp/main.py gen --game game/system --out build/gen-f32
build/mac/host/boot/hp3_boot [--game game] [--user DIR] [--lang eng|rus] [--dlls-only] [--headless] [--seconds N] [-- карта]
tools/.venv/bin/python -I tools/test_maps.py --boot build/mac/host/boot/hp3_boot --game game --user build/test-maps
tests/difftest/run_all.sh 200 4
tools/.venv/bin/python -I tests/bink/compare.py --dec build/mac/tests/bink/bink_dec --tmp /tmp/bink_cmp game/Movies/*.bik
```

Переменные сверки оверрайдов и отладки: `SNX_FIELD_CHECK=1`, `SNX_MATH_CHECK=1`, `SNX_QSORT_CHECK=1`, `SNX_SKIN_CHECK=1`, `SNX_PARTICLE_CHECK=1`, `SNX_D3D_COMMIT_CHECK=1`, `SNX_AR_CHECK=1`, `SNX_CFG_CHECK=1`, `SNX_CHECK_ABI=1`, `SNX_HUD_ASPECT=0|1`, `SNX_GPU_SHADOW_BLUR=0|1`, `SNX_HLE_TRACE=1`, `SNX_UO_DUMP=<с>`, `SNX_PERF=1`, `SNX_PROF=<файл>`, `SNX_KEYS=...`, `SNX_SHOT=...`.

### Switch (запуск вручную)

```sh
tools/build.sh switch hp3_boot_nro
tools/.venv/bin/python -I tools/switch_upload.py --host <SWITCH_IP> game /switch/hp3/game
/opt/devkitpro/tools/bin/nxlink -s -a <SWITCH_IP> build/switch/host/boot/hp3_boot.nro
```

PGO: `tools/build.sh switch-pgo hp3_boot_nro` → запуск на Switch с `--pgo-dump` → `python3 -I tools/pgo_fetch.py <SWITCH_IP>` → `tools/build.sh switch hp3_boot_nro` (`SNX_PGO=` отключает PGO).

---

## Состояние (0.1.0)

* **Nintendo Switch**: сборка `hp3_boot.nro` (`SNX_FPU_FLOAT32=1`, `SNX_PIN=ON`, `-ffixed-x28`) запускается и работает на реальной консоли; снят и применён локальный профиль PGO (`build/pgo`), однако заметного прироста FPS PGO пока не дал. Точные замеры FPS на сценах, полное прохождение, горячий `SETRES` Док ↔ Портатив, авто-пауза при отсоединении контроллера, HD Rumble 2.0 (LRA/стерео), NX-FPS / Status Monitor, `swkbdShow`, HOME/сон и повторный запуск с кешем бинарников GL — `[проверить]`.
* **macOS arm64**: CTest **20/20** (обычная, без файлов игры и ASan+UBSan), `tests/test_recomp.py` **25/25**, `tests/test_public.py` **3/3**, `tools/check_public.py --history` (0 проблем), `recomp check` **12/12** и **91/91** оверрайдов, дифф-тесты Unicorn на всех 12 модулях (только ожидаемые расхождения CPUID/SSE/MMX/3DNow!/`_inpw`/`_outpd`/`fnstenv` в `msvcr70.dll` и `D3DDrv.dll`), запуск карт и переключение EN/RU.
* **Linux (`linux-arm64` CI)**: сборка без игры с `-DSNX_PIN=ON` и CTest добавлены в CI; проверка на реальном Linux — `[проверить]`.
