# «Оконсоливание»: Harry Potter 3 как игра для Switch

Цель: игра целиком проходится с геймпада, из меню нельзя попасть в состояние, которое ломает порт, а поведение системы (HOME, сон, док) — как у обычной игры Switch. Данные игры не меняем (они не наши и не в git): всё реализуется в HLE/рантайме, правками объектов в памяти или файлами-«накладками» в пользовательском каталоге `--user`.

## Что уже есть

* **Геймпад как джойстик.** HLE DirectInput (`runtime/hle/dinput8.c`) отдаёт игре геймпад: WinDrv при `UseJoystick=True` читает `DIJOYSTATE2` — оси `lX..lRz` как `JoyX`/`JoyY`/`JoyZ`/`JoyR`/`JoyU`/`JoyV`, кнопки 0–11 как `Joy1..Joy12`, POV 0 как `Joy13..Joy16`. Левый стик — `JoyX`/`JoyY` (`aStrafe`/`aBaseY`), правый — `JoyU`/`JoyV` (`aMouseX`/`aMouseY`). Привязки пишет `host/boot/config.c` в `<user>/System/User.ini` (только в пустые ключи, с авто-починкой случайно стёртых базовых действий из `defuser.ini`). В `User.ini` также отключаются ПК-искажения камеры (`MouseSmoothingMode=0`, `MouseAccelThreshold=0.0`).
* **Раскладка геймпада в геймплее** (по `defuser.ini` и `HGame.u`):
  - **Левый стик**: движение / стрейф; лёгкий наклон включает аналоговую ходьбу (`[Pad] AnalogWalk=True` через `Joy7=Walking` с гистерезисом);
  - **Правый стик**: камера и прицеливание палочкой (консольная кривая отклика с ускорением на краю, `CameraSpeed=52`);
  - **Крестовина (`Joy13..Joy16`)**: оси `aArrowUp`/`aArrowRight` (наклон/поворот в полёте и камере);
  - **A (`Joy1`)** и **ZR (`Joy8`)**: заклинание / палочка / копание (`Fire`);
  - **B (`Joy2`)**: прыжок / взмах крыльев Клювокрыла / закрытие всплывающих окон (`Jump | EndCOMCPopup | WingFlap | bWingFlap`);
  - **X (`Joy3`)**: взаимодействие / выход из вселения в существ Draconifors и Lapifors (`Use | BypassCutscene | EndCreaturePossess`);
  - **Y (`Joy4`)**: Карта Мародёров (`ShowMap`);
  - **L (`Joy5`)** и **нажатие правого стика (`Joy12`)**: центрировать камеру (`CenterView`);
  - **R (`Joy6`)**: приближение / прицел (`Zoom`);
  - **ZL**: слой аккордов (`ZL+Plus` — Quick Menu, `ZL+Minus` — счётчик FPS);
  - **Minus (`Joy9`)**: пропустить катсцену или ролик (`BypassCutscene | StopMoviePlayback | ShowMap`);
  - **Plus (`+`)**: пауза / главное меню (`Escape` → `ShowMenu`; `Joy10` намеренно очищается, чтобы пауза не срабатывала дважды).
  - При отключении последнего геймпада во время геймплея игра автоматически ставится на паузу (`[проверить]` на Switch).
* **Меню с геймпада (`runtime/game/menu.c`, `host/boot/input.c`).** Каждый кадр в потоке гостя читается `HPGUIController.ActivePage`; пока меню открыто, джойстик заморожен.
  - **Левый стик и крестовина** ведут дискретный фокус по интерактивным элементам меню (с автоповтором, включая ползунки, чекбоксы и выпадающие списки), **правый стик и тачскрин** двигают свободный курсор.
  - Кнопки на страницах HP3 (`HPPageFrontend`, `HPPageMainMenu`, `HPPageLoadGame`, `HPPageNewGame`, `HPPageLoadLevel`, `Tab_Cards*` и др.) работают от наведения (`MSAT_Watched` → `OnWatch`), поэтому на них выставляется позиция курсора + `bForceMouseCheck=1` и рисуется золотая рамка фокуса поверх элемента в режиме геймпада; скрытые фокусо-ловушки `cDecoy` и неактивные подсказки `*Mask`/`*Frame` отсеиваются.
  - **L / R** мгновенно переключают вкладки `HPPageMainMenu` (8 вкладок паузы) и подвкладки `Tab_Options` (`Input` / `Sound & Video` / `Advanced`) прямым вызовом `InternalOnClick`.
  - **A** — выбор/щелчок (для `GUIEditBox` на Switch подключена экранная клавиатура `swkbdShow`, `[проверить]` на консоли), **B** — «Назад» (`cButtonBack`/`cBtnBack`/`cBtnNo`/`cBtnCancel`/`cBtnResume`/`cBtnOk` либо `Escape`, со снятием `bIgnoreEscape` на `HPPageMainMenu` и `HPPageHippoFlyPause`), **Plus** — закрыть меню, **Minus** — пробел.
  - **Патчинг ПК-настроек**: на `Tab_OptionsSoundVid` скрываются выбор разрешения, глубины цвета и кнопка `Apply` (остаются яркость/гамма/контраст, звук, реверс стерео и титры); на `Tab_OptionsInput` скрываются кнопки переназначения клавиш ПК и `Reset` (остаются скорость камеры и инверсия). Кеш классов сбрасывается при каждом `CollectGarbage`.
* **Quick Menu (`ZL+Plus`, `<user>/System/HP3.ini`, `host/boot/input.c`).** Открывается поверх игры и игрового меню, перехватывает ввод геймпада, гасит вибрацию, поддерживает английский и русский язык и атомарно сохраняет настройки через `.tmp` + `rename()`:
  - `Show FPS` (`[Overlay] ShowFPS`) — счётчик кадров;
  - `HUD 16:9` (`[Overlay] HudAspect16x9`, по ум. `True`) — честный 16:9 для игрового 2D HUD без растяжения;
  - `Menu Aspect 4:3` (`[Overlay] MenuAspect4x3`, по ум. `True`) — вывод 2D-меню HP3 (800×600) в пропорциях 4:3 на широком экране;
  - `Docked Res` (`[Video] DockedResolution`, по ум. `1080p`) — разрешение в доке Switch (`720p` / `900p` / `1080p`, применяется при закрытии Quick Menu через живой `SETRES`, `[проверить]` на консоли);
  - `Language` (`[Port] Language`, `eng` / `rus`) — переключение английского/русского через оверлей `<user>/System/*.int` из `game/system/*.RUS` без изменения `game/` (вступает в силу для текстов игры после перезапуска);
  - `Invert Camera Y` (`[Pad] InvertCameraY`) — инверсия вертикальной оси камеры;
  - `Camera Speed` (`[Pad] CameraSpeed`, по ум. `52`) и `Move Speed` (`[Pad] MoveSpeed`, по ум. `1200`);
  - `Stick Deadzone` (`[Pad] DeadZone`, по ум. `0.15`);
  - `Rumble` (`[Pad] RumbleStrength` `0..150%` шаг 10%, совместимость с `[Pad] Rumble`).
* **HD Rumble 2.0 (`runtime/game/rumble.c`, `host/boot/rumble_mix.c`).** 6-слотовый микшер (4 одноразовых по приоритету + 2 непрерывных с TTL 80 мс), ADSR-огибающие, стерео-панорама L/R по `BaseCam.vForward`, профили LRA для Switch (`[проверить]` на консоли), анти-IPC-спам и гарантированное гашение при паузе/HOME/сне/QM/выходе/ловушке. O(1)-детекторы событий HP3: тряска камеры `BaseCam` (включая встречи с Дементорами), применение и заряд заклинаний (`WeaponWand` / `PatronumSpell`), попадания по существам/боссам (`Creatures`), урон/гибель/нокбэк и лечение (`ChocolateFrog`), падение, Spongify/батут, двойной прыжок, взмахи крыльев Клювокрыла / `AviforPawn`, скольжение и вход в воду (`PHYS_Swimming`), подбор бобов, тыквенных пирожков, котелковых кексов, карточек волшебников и звёзд испытаний.
* **Широкий экран, Bink 1024p и оверлей (`runtime/overrides_engine.c`, `runtime/hle/{d3d8*,bink,overlay}.c`).** 3D-геймплей работает в 16:9 Hor+ с нерастянутым 2D HUD (`UCanvas::DrawTile`/`WrappedPrint`/`MasterProcessPostRender`), а 2D-меню выводятся в 4:3 pillarbox (отключается в Quick Menu или `SNX_HUD_ASPECT=0`). Ролики Bink при `bb_h >= 768` автоматически выбирают версии `*1024.bik` (`EAG_640.bik` → `eag_1024.bik`, `wb_640.bik` → `wb_1024.bik`). Оверлей рисуется единым GL-батчем через FreeType (системный шрифт `pl:u` на Switch, `Georgia Bold` / `SNX_FONT` на macOS, ASCII + кириллица): Quick Menu, плашка `Saving...`/`Сохранение...`, FPS-шильдик, подсказка `⊖ Пропустить` и контекстная легенда кнопок Switch.
* **Счётчик кадров и Status Monitor Overlay (SaltyNX / NX-FPS).** Встроенный FPS-шильдик (`ZL+Minus`) + прямая отдача FPS и времён последних 10 кадров в `SharedMemory` `SaltyNX / NX-FPS` (`platform/switch/nxfps.{h,c}`: однократная ленивая инициализация по порту `SaltySD`, 0 IPC/SVC в кадре, мгновенный no-op без SaltyNX; `[проверить]` на консоли).

## Система (Switch: `[проверить]` на консоли)

1. **HOME / потеря фокуса**: `AppletHookType_OnFocusState` на Switch и `SDL_WINDOWEVENT_FOCUS_LOST`/`GAINED` на ПК — гасится вибрация (`rumble_mix_stop_all`), ставятся на паузу часы гостя (`rt_clock_pause`) и OpenAL (`openal_pause`), окну отправляется `WM_ACTIVATEAPP`.
2. **Сон и пробуждение**: `AppletHookType_OnResume` гасит устаревшие слоты вибрации и вызывает `rt_clock_sync()`, ограничивая одиночный скачок часов гостя.
3. **Док ↔ в руках**: `AppletHookType_OnOperationMode` обновляет `plat_screen_size` (`1280×720` ↔ `1920×1080`), уведомляет `user32_set_screen` и с дебаунсом 250 мс запускает живой `SETRES` в безопасной точке между кадрами (`pump_hook`, под `FastLoad`) в разрешении `[Video] DockedResolution` (`720p`/`900p`/`1080p`).
4. **Режим апплета** (запуск из альбома): в самом начале `main`, до SDL и потоков, `rt_platform_preflight()` (`platform/switch/mem.c`) проверяет доступную память процесса; если её меньше окна гостя 1 ГБ, выводится текстовая подсказка консолью libnx с просьбой запустить hbmenu через title override (`R` на игре), выход по `+` или `B`.
5. **Выход и сохранения**: `AppletHookType_OnExitRequest` шлёт `WM_CLOSE`; при выходе дренируется поток рендера (`cs_stop`), закрывается OpenAL и сбрасываются файлы (`hle_file_flush_all`); на Switch процесс завершается через `svcExitProcess`, пока фоновые потоки `kernel32_file.c` и `CreateThread` не имеют кооперативной остановки. Сохранения пишутся в `<user>/System/Save`.
