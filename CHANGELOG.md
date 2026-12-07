# Изменения

Формат — по версиям, новые сверху. Результаты проверок на macOS и Nintendo Switch приводятся раздельно.

## 0.1.0 — 2026-12-07

Первая публичная версия исходников **HP3NX** — экспериментального статического порта **Harry Potter and the Prisoner of Azkaban для PC (KnowWonder, 2004, Unreal Engine 2)** на Nintendo Switch (и macOS Apple Silicon для разработки и проверки). Готовые игровые бинарники и NRO не распространяются — для сборки нужна собственная копия PC-игры.

**Проверено на реальном Switch:** игра запускается и работает на консоли (меню, уровни, звук, ролики, управление геймпадом, Quick Menu); снят и применён локальный профиль PGO (`build/pgo`, 237 файлов `.gcda`), однако заметного прироста FPS PGO пока не дал. Точные замеры FPS, полное прохождение, горячий `SETRES` Док ↔ Портатив, HOME/сон, экранная клавиатура `swkbdShow`, стерео/LRA-калибровка HD Rumble 2.0 и SaltyNX / NX-FPS — `[проверить]`.

**Проверено на macOS arm64:** CTest **20/20** (обычная сборка, сборка без файлов игры и сборка с ASan+UBSan), `tests/test_recomp.py` **25/25**, `tests/test_public.py` **3/3**, `tools/check_public.py --history` (0 проблем), `recomp check` **12/12** модулей и **91/91** оверрайдов, дифф-тесты против Unicorn на всех 12 модулях (без необъяснённых расхождений), сборка Switch `hp3_boot.nro` (`SNX_FPU_FLOAT32=1`, `SNX_PIN=ON`, `-ffixed-x28`, PGO), локальная генерация иконки NRO (`tools/make_icon.sh`) и запуск уровней (`HP_Preamble.unr`, `HP3_Adv1Express.unr`, `HP3_GroundsHub.unr`, `HP3_InsideHub.unr`).

### Реализовано

- **Статический рекомпилятор x86-32 → C11 (`recomp/`)**:
  - полная поддержка всех 12 нативных PE32-модулей игры (`hppoa.exe`, `Core.dll`, `Engine.dll`, `D3DDrv.dll`,
    `WinDrv.dll`, `Window.dll`, `ALAudio.dll`, `Fire.dll`, `GUI.dll`, `IpDrv.dll`, `KWGame.dll`, `msvcr70.dll`)
    в фиксированном окне гостя 1 ГБ (`recomp/addrmap.json`);
  - параллельное обнаружение функций и кодогенерация (`--jobs`), режим `SNX_FPU_FLOAT32=1` для нативных `float`
    в чистых f32-функциях на Switch, закрепление регистров `SNX_PIN` (`-ffixed-x28` для `CPU *c`),
    встраивание коротких листовых функций, C++ EH / SEH и `setjmp`/`longjmp`, команда проверки копии игры
    `recomp/main.py check` (проверка 12 модулей, отсутствия шифрования SafeDisc, 91 оверрайда и 5 каталогов ассетов).
- **Рантайм и 91 нативный оверрайд / обёртка (`runtime/`, `recomp/overrides.py`)**:
  - `Core.dll` (22): кеш `TFieldIterator<UProperty>`, быстрый `TObjectIterator`, пропуск лишнего перечитывания в
    `SaveConfig`/`LoadConfig`, `CollectGarbage`/`UStruct::Link`, `appMemcmp`, геометрия `FBox`/`FVector`,
    NEON `FMatrix::{*,*=}` и `FCoords::*=`, быстрый поиск полей/функций (`FindObjectField`, `FindFunction*`,
    `IsProbing`), `FMemStack::PushBytes`, POD-копия `UStructProperty::CopySingleValue` и быстрые опкоды
    UnrealScript VM (`execInstanceVariable`, `execLocalVariable`, `execDefaultVariable`);
  - `hppoa.exe` (4): `FArchiveFileWriter::Serialize`, `FArchiveFileReader::Serialize`, `FConfigCacheIni::GetString`,
    `FFileManagerWindows::FileSize`;
  - `Engine.dll` (18): Hor+ 16:9 в `FCameraSceneNode::UpdateMatrices`, честный 16:9 для игрового 2D HUD
    (`UInteractionMaster::MasterProcessPostRender`, `UCanvas::DrawTile`, `UCanvas::WrappedPrint`), сохранение
    ресурсов после `SaveGame`/`Flush`, NEON-отсечение `FConvexVolume::{BoxCheck,SphereCheck}`, CPU-скиннинг
    `MeshSkinVerts`, частицы `USpriteEmitter::FillVertexBuffer`, 1-проходное GPU-размытие теней
    (`UShadowBitmapMaterial::Get` + `FCanvasUtil::DrawTile`), а также 6 горячих путей Core 1 HP3
    (`USkeletalMeshInstance::GetAnimNamed`, `FPoly::{FPoly,Init,SplitWithPlaneFast}`, BSP `UModel::PointRegion`,
    `AActor::UpdateTimers`);
  - `D3DDrv.dll` (3): прямой `CommitState`, `SetMaterialPass` и `__ehvec_ctor` поверх `d3d8_direct.h`;
  - статический `memcpy` (9 модулей) и `msvcr70.dll` (35: математика CRT/разбор чисел, `rand`/`srand`, быстрый
    16-байтный `qsort`).
- **Слой HLE для Win32, Direct3D 8, DirectInput 8, OpenAL, Ogg Vorbis и Bink (`runtime/hle/`)**:
  - VFS с регистронезависимым поиском и отдельным оверлеем `--user` (`C:\HP3`, исходная `game/` не изменяется),
    страничная 4 КБ-изоляция буферов I/O для Horizon OS IPC (`kernel32_file.c`), `imm32.dll!ImmDisableIME`;
  - Direct3D 8 → OpenGL (4.1 Core на macOS / 4.3 Mesa Nouveau на Switch) с отдельным потоком рендера (`gl_cs.c`),
    синтезом GLSL-шейдеров фиксированного конвейера, `ps.1.x`, кешами `Hp3Programs.bin` / `Hp3ProgramBins.bin`,
    1-проходным размытием теней, LUT-гаммой 256×1 и 4:3 pillarbox для 2D-меню (`MenuAspect4x3=True` по умолчанию);
  - OpenAL (`OpenAL.framework` / `openal-soft`), `libvorbisfile`, собственный потоковый декодер аудио Bink +
    видео через FFmpeg `libavcodec` с автоматическим выбором `*1024.bik` (включая `eag_1024.bik`/`wb_1024.bik`) в
    высоких разрешениях.
- **Консольный UX, локализация и системная интеграция Switch (`runtime/game/`, `host/boot/`, `platform/`)**:
  - полная адаптация управления HP3 под геймпад (`User.ini` `[Engine.Input]`: заклинания, прыжок/полёт Клювокрыла
    `WingFlap|bWingFlap`, Карта Мародёров `ShowMap`, выход из вселения существ `EndCreaturePossess`, пропуск
    катсцен/роликов, аналоговая ходьба);
  - консольная навигация по меню `HPGUIController` левым стиком и крестовиной, переключение вкладок `HPPageMainMenu`
    и `Tab_Options*` через `L`/`R`, скрытие чисто ПК-настроек на `Tab_OptionsSoundVid` и `Tab_OptionsInput`,
    золотая рамка фокуса и контекстная легенда кнопок Switch, экранная клавиатура `swkbdShow` (`[проверить]`);
  - Quick Menu по `ZL+Plus` (10 пунктов в `<user>/System/HP3.ini`): `Show FPS`, `HUD 16:9`, `Menu Aspect 4:3`,
    `Docked Res` (`720p`/`900p`/`1080p`), переключение языка `English` / `Русский` поверх `--user` без изменения
    `game/` (также `--lang eng|rus`), инверсия Y, скорости камеры и движения, мёртвая зона стиков и сила вибрации;
  - HD Rumble 2.0 (6-слотовый микшер + O(1)-детекторы событий HP3: заклинания, враги/боссы, тряска камеры,
    приземление/Spongify, полёт Клювокрыла, сбор бобов/тыквенных пирожков/котелковых кексов/карточек/звёзд);
  - телеметрия SaltyNX / NX-FPS (`platform/switch/nxfps.{h,c}`), хуки `appletHook` (HOME, сон, док ↔ портатив с
    живым `SETRES`, выход) и текстовая подсказка при запуске в applet-режиме (`platform/switch/mem.c`);
  - проверка чистоты репозитория (`tools/check_public.py`, `tests/test_public.py`), локальная генерация иконки NRO
    (`tools/make_icon.sh`) и CI GitHub Actions (macOS arm64 + ASan/UBSan и Linux ARM64 с `SNX_PIN=ON`).
