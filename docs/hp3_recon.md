# HP3NX Technical Reconnaissance & Porting Blueprint

Authoritative binary, asset, HLE, configuration, and Phase-3 override reference for porting *Harry Potter and the Prisoner of Azkaban* (PC, 2004, KnowWonder / EA) to macOS ARM64 & Nintendo Switch via static x86-32→C11 recompilation (patterned after `shrekNX`).

---

## 1. Executive Summary & Engine Fingerprint

| Property | Value |
|---|---|
| **Title / Release** | *Harry Potter and the Prisoner of Azkaban* PC (2004, English / Russian localization) |
| **Game Engine** | Unreal Engine 2 — KnowWonder branch (**`ENGINE_VERSION = 2226` / `0x8B2`**) |
| **Package Format** | UE2 Version **`129`**, LicenseeMode **`0`** (same KnowWonder lineage as Shrek 2 PC) |
| **Build Metadata** | `Version.txt`: `HPPOA / 3 / 544`; `Core.dll` compile string: `Apr 22 2004 09:50:07`; PE timestamps: `2004-05-03` (DLLs) / `2004-05-04` (`hppoa.exe`) |
| **Original PDB Paths** | `c:\Projects\HP2004\Game\<Module>\Lib\Release\<Module>.pdb` |
| **Toolchain / ABI** | x86 32-bit PE (`i386`), MSVC 7.0 (VS.NET 2002, Linker `7.00`, Rich build `9466`), `msvcr70.dll`, `/GR-` (no RTTI), zero TLS, no SafeSEH LoadConfig (classic stack-frame `_except_handler3` / `__CxxFrameHandler`) |
| **Copy Protection** | **Unpacked executable**: `game/system/hppoa.exe` without SafeDisc encryption (plaintext `.text` entropy `5.325`, intact `.idata`, standard `WinMainCRTStartup` at RVA `0x0001adfb`). `DrvMgt.dll` is an unused SafeDisc helper remnant. |
| **Game Logic Split** | **No `HGame.dll`**. All HP3 gameplay/UI/HUD logic is pure UnrealScript in `system/HGame.u` (`11.25 MiB`, 675 classes, 2,240 functions) running on top of `KWGame.dll` (12 native classes). |
| **Compatibility Verdict** | **Exceptionally high parity with `shrekNX`**: exact same 12 runtime PE modules (zero address-map overlap), **441/442** external HLE imports already implemented (only `imm32.dll!ImmDisableIME` missing), and **100% of Phase-3 exports (32/32), non-exported byte signatures (10/10 + 9/9 `memcpy`), and disassembly-verified struct offsets match verbatim**. |

---

## 2. Disc Image & Extracted Game Inventory

### 2.1 Source Disc Layout (Read-Only)
- **Extracted Disc Tree**: `disc/` (local, read-only; not tracked in git).
- **Expected Contents**: ISO9660 + Joliet volume (`HPPoA`) containing `compressed.zip` (764 game entries) and `System/` overrides.

### 2.2 Unpacked Game Tree (Read-Only)
- **Path**: `game/` (**785 files** total: unpacked PC installation layout, read-only at runtime).

| Directory | Files | Total Size | Contents & Porting Notes |
|---|---:|---:|---|
| `game/maps/` | 34 | 113.21 MiB | `.unr` levels (`Entry.unr`, `HP_Preamble.unr`, `HP3_Adv1Express.unr` .. `HP3_Final.unr`, hubs, challenges, bonus/portrait maps), all Ver `129/0`. |
| `game/Animations/` | 5 | 133.51 MiB | `.ukx` skeletal meshes/anims (`HPCharacters.ukx`, `HPCharacters_16.ukx`, `HPCharacters_32.ukx`, `HProps.ukx`, `Joint.ukx`). |
| `game/StaticMeshes/` | 14 | 17.46 MiB | `.usx` static mesh packages (`HP3_*_SM.usx`, `HP3_SkyBoxes.usx`, etc.). |
| `game/textures/` | 42 | 213.82 MiB | `.utx` texture & font packages (`HP3_Menu.utx`, `HPSkybox.utx`, `HPCharTextures.utx`, `UT2003Fonts.utx`, `GUIFONTS.utx`, etc.). |
| `game/sounds/` | 3 | 155.31 MiB | `alldialog.uax` (`108.0 MiB`, 2,596/2,596 Bink `BIKi` audio streams), `soundeffects.uax` (`49.3 MiB`, 1,126 Bink + 18 WAV), `execdemo.uax` (`5.6 MiB`, 51 WAV). All fit inside `FIMG_MAX = 128 MiB`. |
| `game/music/` | 154 | 94.19 MiB | 152 `.ogg` Vorbis music tracks (+ 2 harmless Sound Forge peak files `.sfap0`/`.sfk`). |
| `game/Movies/` | 20 | 31.55 MiB | Bink `BIKi` videos: multi-res EA/WB intros (`EAG_512..1280.bik`, `wb_512..1280.bik`), `KWLogo.bik`, loading icons (`LoadLevel.bik`, `HourGlassBac.bik`), and animated character portraits (`SiriusDog.bik`, `LupinWolf.bik`, `McGonaCat.bik`, `PettiScab.bik`, `PinkLady.bik`, etc.). |
| `game/help/` | 4 | 0.34 MiB | `hppoa.ico`, `Unreal.ico`, `hppoalogo.bmp`, `SafeLogo.bmp`. |
| `game/system/` | 509 | ~33 MiB | 38 PE binaries (`.exe`/`.dll`), 12 `.u` script packages (`HGame.u` `11.25 MiB`, `Engine.u` `2.52 MiB`, `kwGame.u` `1.59 MiB`, `Decorations.u`, `Editor.u`, `UWindow.u`, `AmbientCreatures.u`, `UDebugMenu.u`, `GUI.u`, `GamePlay.u`, `Core.u`, `Fire.u`), INIs, `.int`/`.RUS` localization files, and `Cutscenes/` (398 `.int` cutscene scripts). |

---

## 3. Definitive 12-Module Recompilation Set & `addrmap.json`

### 3.1 Recompiled Runtime Modules
The exact 12-module set matches `shrekNX` (`game.exe` → `hppoa.exe`) and fits cleanly inside the same `addrmap.json` base addresses with **zero overlap** and all mappings strictly `< 0x40000000`:

| Module | CMake Stem | Disk Size | Orig Base | Rebased Base | `SizeOfImage` | `.text` VSize | Exports | Relocs | Notes |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| `Core.dll` | `core` | 720,896 | `0x10100000` | `0x10100000` | `0x182000` | `0x065b40` | 2,401 | 18,315 | Linked **without** ILT (`E9`) thunks; 36 autoclasses. |
| `Fire.dll` | `fire` | 135,168 | `0x10500000` | `0x10500000` | `0x024000` | `0x013a56` | 147 | 1,869 | Procedural textures (7 autoclasses). |
| `IpDrv.dll` | `ipdrv` | 270,336 | `0x10700000` | `0x10700000` | `0x048000` | `0x022a58` | 364 | 6,621 | Networking/HTTP stubs; 26 ordinal `wsock32` imports. |
| `hppoa.exe` | `hppoa_exe` | 262,144 | `0x10900000` | **`0x10900000`** | `0x067889` → **`0x068000`** | `0x02107c` | 1 (`GPackage`) | **0 (stripped)** | **Pinned** to `0x10900000`; page-align `SizeOfImage`; internal export DLL name is `Game.exe`; EP RVA `0x01adfb`. |
| `Window.dll` | `window` | 512,000 | `0x11000000` | `0x11000000` | `0x080000` | `0x03de70` | 1,047 | 12,564 | Win32 windowing wrapper. |
| `WinDrv.dll` | `windrv` | 405,504 | `0x11100000` | `0x11100000` | `0x064000` | `0x01d1b7` | 89 | 6,213 | Viewport/input/DInput8/IME (`ImmDisableIME`). |
| `Engine.dll` | `engine` | 4,980,736 | `0x10300000` | `0x12000000` | `0x6b4000` | `0x350593` | 6,392 | 110,762 | Core UE2 engine; 248 autoclasses; imports `binkw32` + `IFC23`. |
| `D3DDrv.dll` | `d3ddrv` | 651,264 | `0x10000000` | `0x12800000` | `0x139000` | `0x076597` | 38 | 8,380 | Direct3D 8 renderer; hot paths byte-identical to Shrek 2! |
| `GUI.dll` | `gui` | 339,968 | `0x10000000` | `0x12A00000` | `0x065000` | `0x0304d1` | 849 | 7,694 | UE2 GUI framework (48 autoclasses). |
| `KWGame.dll` | `kwgame` | 147,456 | `0x10000000` | `0x12B00000` | `0x028000` | `0x013775` | 167 | 2,823 | KnowWonder native game classes (12 autoclasses). |
| `ALAudio.dll` | `alaudio` | 122,880 | `0x10000000` | `0x12C00000` | `0x01e000` | `0x0102e4` | 49 | 2,148 | OpenAL + Vorbis audio subsystem. |
| `msvcr70.dll` | `msvcr70` | 344,064 | `0x7c000000` | `0x13000000` | `0x054000` | `0x037be8` | 839 | 5,119 | MSVC 7.0 CRT runtime. |

### 3.2 Excluded Binaries & Rationale
- **Dropped UE2 DLLs**:
  - `Vehicles.dll` (`86,016` B): **0 references** across all `.u`/`.unr`/`.ukx`/`.usx`/`.utx`/`.uax`/`.ini` files.
  - `UWeb.dll` (`56,832` B): **0 asset references**; `[UWeb.WebServer] bEnabled=False` in `Default.ini`.
  - `Editor.dll` (`1,163,264` B): UnrealEd only.
  - `OpenGLDrv.dll` (`278,528` B) & `PixoDrv.dll` (`196,608` B): Unused alternate renderers (`D3DDrv` is the active renderer).
- **Replaced by Native HLE**: `binkw32.dll`, `DefOpenAL32.dll`, `ogg.dll`, `vorbis.dll`, `vorbisfile.dll`, `IFC23.DLL`.
- **Unused Tools / Remnants**: `start.exe` (autorun launcher), `UCC.exe`, `UnrealEd.exe`, `binkmake.dll` (UPX), `radutil.dll` (UPX), `pixomatic.dll`, `pixomatic_debug.dll`, `encvag.dll`, `DrvMgt.dll`, `msvcp70.dll`, `mfc70*.dll`.

### 3.3 Core Recompiler Primitives Verification
- **`Core.dll` `GNatives` / `GCasts`**:
  - `?GNatives@@3PAP8UObject@@AEXAAUFFrame@@QAX@ZA` — RVA `0x0db6d8`, VA `0x101db6d8` (exact match to `gen.py`).
  - `?GCasts@@3PAP8UObject@@AEXAAUFFrame@@QAX@ZA` — RVA `0x0db2d8`, VA `0x101db2d8`.
- **`msvcr70.dll` CRT Overrides**: All **35/35** exports from `shrekNX/recomp/overrides.py` (32 math/`strtod` + `rand`/`srand` + `qsort`) plus `_setjmp`, `_setjmp3`, `_ftol`, `_CI*` are present verbatim.
- **Static CRT `memcpy` (`SIGS["memcpy"]`)**: Matches uniquely (**1 hit each**) in the exact 9 non-CRT modules (`0` hits in `Core`, `WinDrv`, `msvcr70`):
  - `Engine.dll`: `0x12019d60` | `D3DDrv.dll`: `0x12801df0` | `ALAudio.dll`: `0x12c01620`
  - `Fire.dll`: `0x105017f0` | `GUI.dll`: `0x12a035a0` | `IpDrv.dll`: `0x107029e0`
  - `KWGame.dll`: `0x12b01900` | `Window.dll`: `0x11020580` | `hppoa.exe`: `0x10906100`
- **Static `_ftol2`**: Matches uniquely (1 hit each in 9 DLLs) with `gen.py`'s existing pattern.

---

## 4. IAT & HLE Import Gap Audit (HP3 vs `shrekNX`)

Exhaustive diff of all **442 unique external DLL imports** across the 12 HP3 runtime modules against every `hle_*` implementation in `shrekNX/runtime/hle/*.c`:

### 4.1 Static IAT Delta
- **441 / 442 imports are already implemented** in `shrekNX/runtime/hle/`.
- **Exact 1 missing static import**: **`imm32.dll!ImmDisableIME`** (imported by `WinDrv.dll`).
  - Signature: `BOOL __stdcall ImmDisableIME(DWORD idThread)` (1 stack argument).
  - Required HLE stub in `runtime/hle/misc.c`:
    ```c
    void hle_imm32_ImmDisableIME(CPU *c) { HLE_ENTER("ImmDisableIME", 1); RET(1, 1); }
    ```

### 4.2 Dynamic `GetProcAddress` / `LoadLibrary` & COM Audit
- **`ALAudio.dll` → `DefOpenAL32.dll` / `OpenAL32.dll`**: All **61** `al*`/`alc*` function names resolved dynamically by `ALAudio.dll` are **100% present** in `hle_openal_fns[]` (`runtime/hle/openal.c`). `EAXGet`/`EAXSet` stay disabled via `alIsExtensionPresent("EAX*") == AL_FALSE`.
- **`Direct3DCreate8` & `VideoCard.ini`**: Both `D3DDrv.dll` (`0x10014f01`) and `hppoa.exe` (`0x109092ce`) pass `D3D_SDK_VERSION = 220` (`0xdc`). `d3d8.c`'s emulated GeForce4 Ti 4600 PCI ID (`0x10DE:0x0250` → `4318.592`) is **not** blacklisted in `game/system/VideoCard.ini`, ensuring full hardware detail without software-renderer fallback.
- **`Core.dll!appUserDir` (`shfolder.dll!SHGetFolderPathW`)**: Checks `LoadLibraryW(L"shfolder.dll") == NULL` and cleanly falls back to `appBaseDir()`, keeping saves inside the VFS overlay (no `shfolder.dll` HLE needed).
- **Other Middleware DLLs**:
  - `wsock32.dll` (`IpDrv.dll`): 26 ordinal imports — identical to `shrekNX` (`wsock32.c`).
  - `binkw32.dll` (`Engine.dll`, `D3DDrv.dll`): 11 APIs — identical to `shrekNX` (`bink.c`).
  - `vorbisfile.dll` (`Core.dll`, `ALAudio.dll`): 7 APIs — identical to `shrekNX` (`vorbis.c`).
  - `IFC23.DLL` (`Engine.dll`): 10 C++ mangled APIs — identical to `shrekNX` (`ifc23.c`).
  - `DINPUT8.dll` (`WinDrv.dll`): `DirectInput8Create` — identical to `shrekNX` (`dinput8.c`).

### 4.3 Minor HLE Cleanups Required When Porting from `shrekNX`
1. **`runtime/hle/kernel32.c`**: Remove the hardcoded Shrek 2 `WinDrv.dll` return-address check (`0x11106a85u`) in `hle_kernel32_Sleep` (HP3's `WinDrv.dll` does not even import `KERNEL32!Sleep`). Rename `"SHREKNX"` → `"HP3NX"` in `GetComputerNameA/W` and `g_env`.
2. **`runtime/hle/bink.c`**: Update `try_upgrade_1024()` if kept — HP3 multi-resolution logos use underscores (`eag_1024.bik`, `wb_1024.bik`, `EAG_640.bik`, `wb_640.bik`), whereas Shrek 2 used `<stem>1024.bik`.
3. **`runtime/loader.c`**: Round `hppoa.exe` `SizeOfImage` (`0x67889`) up to page boundary (`0x68000`) and be aware that its export directory declares DLL name `Game.exe`.

---

## 5. Configuration, Controls, Localization & Switch Mapping Spec

### 5.1 Verified INI Paths (`hppoa.exe` + `Core.dll!appInit`)
Disassembly of `hppoa.exe` (`0x10913627`) and `Core.dll!appInit` (`0x101390a5`) confirms:
- **Main INI**: **`System/hppoa.ini`** (copied from `System/Default.ini` if absent; `hppoa.exe` sets `GPackage = "hppoa"`, `appInit` constructs `%s%s.ini`, and `Engine.dll` also references `%sHPPOA.ini`).
- **User INI**: **`System/User.ini`** (copied from `System/defuser.ini` — lowercase filename on disk; VFS is case-insensitive).
- **Aux INIs**: `Spells.ini`, `VideoCard.ini`, `DefUnrealEd.ini`, `UDNHelpTopics.ini`, `UnrealEdTips.ini`.

### 5.2 Mandatory `boot_config_apply` Overrides
- **`System/hppoa.ini`**:
  - `[Engine.Engine]`: `RenderDevice=D3DDrv.D3DRenderDevice`, `AudioDevice=ALAudio.ALAudioSubsystem`, `Language=int` (retail English default; `*.RUS` CP1251 files overlaid onto `<user>/System/*.int` when Russian is selected).
  - `[D3DDrv.D3DRenderDevice]`: **`ReduceMouseLag=False`** (critical: prevents per-frame backbuffer readback stall).
  - `[WinDrv.WindowsClient]`: `FullscreenViewportX=1280`, `FullscreenViewportY=720` (or active window size), `StartupFullscreen=True`, `UseJoystick=True`.
  - Startup flow in `Default.ini`: `LocalMap=HP_preamble.unr`, `[HGame.HPPageFrontend] FirstLevel=HP3_Adv1Express.unr`.
- **`System/User.ini`**:
  - `[Engine.PlayerInput]`: `MouseSmoothingMode=0`, `MouseAccelThreshold=0.0` (clean analog right-stick camera).
  - `[HGame.HPHeroController]`: `bInvertHippoMouse=true` (present in `defuser.ini`).

### 5.3 HP3 Controls & Critical Deltas from Shrek 2
Verified from `game/system/defuser.ini`, `HGame.u`, and `kwGame.u`:
- **Pause / Menu**: HP3 binds `Escape=ShowMenu` (**`ShowMenu`**, NOT `EscHandler` which does not exist in HP3). `Pause=Pause`.
- **Marauder's Map**: `Tab=ShowMap` (core HP3 feature).
- **Jump / Buckbeak Flight / Care of Magical Creatures Popup**: `Space=Jump | EndCOMCPopup | WingFlap | bWingFlap` and `RightMouse`/`Ctrl`=`Jump | WingFlap | bWingFlap`. **Must include `WingFlap | bWingFlap` and `EndCOMCPopup`** on the jump button so Buckbeak flying segments and COMC popups work.
- **Interact / Skip Cutscene / Exit Possession**: `Enter=Use | BypassCutscene | EndCreaturePossess` (used for Draconifors dragon / Lapifors rabbit exit; `StopMoviePlayback` also exists in `kwGame.u`).
- **Wand / Spells**: `LeftMouse=Fire` (context-sensitive auto-aim & spell cast; **no potion wheel**, keys `0`–`9` are unbound).
- **Camera / Walk**: `MiddleMouse=Zoom`, `Shift=Walking` (`Button bRun`), `Home`/`End`=`CenterView` (`Button bSnapLevel`). Character switching is scripted per level (no manual swap key).
- **`g_game_actions` repair list**: `MoveForward`, `MoveBackward`, `StrafeLeft`, `StrafeRight`, `TurnLeft`, `TurnRight`, `Jump`, `Fire`, `ShowMap`, `BypassCutscene`, `WingFlap`.

### 5.4 Recommended Switch / SDL2 Controller Mapping (`User.ini` `[Engine.Input]`)

| Binding | Switch / Pad Button | HP3 Command | Gameplay Role |
|---|---|---|---|
| `Joy1` | A | `Fire` | Cast spell / wand / Lapifors dig-eat |
| `Joy2` | B | `Jump \| EndCOMCPopup \| WingFlap \| bWingFlap` | Jump / Buckbeak wing flap / dismiss COMC popup |
| `Joy3` | X | `Use \| BypassCutscene \| EndCreaturePossess` | Interact / exit Draconifors & Lapifors |
| `Joy4` | Y | `ShowMap` | Open Marauder's Map |
| `Joy5` | L | `CenterView` | Center camera behind hero |
| `Joy6` | R | `Zoom` | First-person / wand zoom |
| `Joy7` | ZL | `Walking` | Slow walk (`Button bRun`) |
| `Joy8` | ZR | `Fire` | Secondary spell-cast trigger |
| `Joy9` | Minus | `BypassCutscene \| StopMoviePlayback \| ShowMap` | Skip cutscene / movie / map |
| `Joy10` | Plus | `ShowMenu` | Pause menu (or mapped to `Escape` which runs `ShowMenu`) |
| `Joy12` | R-Stick Click | `CenterView` | Center camera |
| `Joy13..16` | D-Pad | `Axis aArrowUp/aArrowRight SpeedBase=0.7/0.9 [Invert=-1]` | Menu / subtle directional input |
| `JoyX` / `JoyY` | Left Stick | `Axis aStrafe` / `Axis aBaseY Invert=-1` | Movement |
| `JoyU` / `JoyV` | Right Stick | `Axis aMouseX` / `Axis aMouseY Invert=-1` | Camera look |

### 5.5 Localization & Key UnrealScript / Native Classes
- **English (`.int`)**: `HpMenu.int`, `HpDialog.int`, `BumpDialog.int`, `SaveTips.int` — untouched retail **UTF-16LE with BOM (`FF FE`)**.
- **Russian (`.RUS`)**: `HpMenu.RUS`, `HpDialog.RUS`, `BumpDialog.RUS`, `SaveTips.RUS` — **8-bit CP1251 (no BOM)**; localized `HGame.u` / `kwGame.u` ink fonts (`HPHugeInkFont` .. `TinyInkFontBold`) contain Cyrillic glyph tables.
- **Key `HGame.u` Classes (for Phase-3 menu/HUD/pad reflection via `uobj.c`)**:
  - Controller: `HGame.HPHeroController`, `kwGame.KWCutController`
  - GUI Controller & Pages: `HGame.HPGUIController`, `HPPageFrontend`, `HPPageMainMenu`, `HPPageNewGame`, `HPPageLoadGame`, `HPPageCredits`, `HPPageExit`, `HPPageAchievements`, `HPPageHippoFlyMenu`, `HPPageHippoFlyPause`
  - HUD: `HGame.HPHud` / `kwGame.KWHud`
- **Key `KWGame.dll` Native Classes (12 total)**:
  - `AContextScriptedSequence`, `ADispatcher`, `AInterpolationManager`, `AKWAIControllerNative`, `AKWBeam`, `AKWBeamSegment`, `AKWInterpolationPoint`, `AKWPawnNative`, `AKWScriptedSequence`, `APathMarker`, `APersistentStore`, `ARoundRobin`.

---

## 6. Phase-3 Performance & Widescreen Override Blueprint

Every exported symbol, non-exported byte signature, floating-point constant, calling convention, and guest struct field offset used by `shrekNX`'s Phase-3 overrides (`recomp/overrides.py`, `runtime/overrides_core.c`, `runtime/overrides_launch.c`, `runtime/overrides_engine.c`, `runtime/ini_cache.h`, `runtime/game/uobj.c`) has been **independently verified via `objdump` disassembly against HP3's binaries**.

> **Key Finding**: **100% of exports (32/32), 100% of byte signatures (10/10 non-exported + 9/9 `memcpy`), and 100% of struct field offsets match `shrekNX` verbatim.** `D3DDrv.dll` even shares the exact same virtual addresses as Shrek 2 (`0x12819eb0`, `0x1281fe80`, `0x12810e70`, `0x12802100`).

### 6.1 Exported Symbols & Globals Table (32 / 32 Verified)

| Module | Exported Symbol | Rebased VA | RVA | Body VA (if ILT) | Consumer / Role |
|---|---|---:|---:|---:|---|
| `Core.dll` | `?CollectGarbage@UObject@@SAXK@Z` | `0x10143090` | `0x043090` | *(direct)* | `ovr_core_collect_garbage` (WRAP) |
| `Core.dll` | `?Link@UStruct@@UAEXAAVFArchive@@H@Z` | `0x1011f6e0` | `0x01f6e0` | *(direct)* | `ovr_core_struct_link` (WRAP) |
| `Core.dll` | `?SaveConfig@UObject@@QAEXKPBG@Z` | `0x10147ab0` | `0x047ab0` | *(direct, len `0x405`)* | `ovr_core_save_config` (WRAP) |
| `Core.dll` | `?LoadConfig@UObject@@QAEXHPAVUClass@@PBG@Z` | `0x10145fa0` | `0x045fa0` | *(direct)* | `ovr_core_load_config` (WRAP) |
| `Core.dll` | `?appMemcmp@@YAHPBX0H@Z` | `0x10118d00` | `0x018d00` | *(direct)* | `ovr_core_memcmp` (OVR) |
| `Core.dll` | `??YFBox@@QAEAAV0@ABVFVector@@@Z` | `0x1010cb90` | `0x00cb90` | *(direct)* | `ovr_core_box_add_vec` (WRAP) |
| `Core.dll` | `?SafeNormal@FVector@@QBE?AV1@XZ` | `0x101337f0` | `0x0337f0` | *(direct)* | `ovr_core_vec_safe_normal` (WRAP) |
| `Core.dll` | `?Normalize@FVector@@QAEHXZ` | `0x10104270` | `0x004270` | *(direct)* | `ovr_core_vec_normalize` (WRAP) |
| `Core.dll` | `?GObjBeginLoadCount@UObject@@0HA` | `0x1026c928` | `0x16c928` | *(global)* | `overrides_core.c` |
| `Core.dll` | `?GIsRunning@@3HA` | `0x101a6a6c` | `0x0a6a6c` | *(global)* | `overrides_core.c` |
| `Core.dll` | `?GConfig@@3PAVFConfigCache@@A` | `0x101a481c` | `0x0a481c` | *(global)* | `overrides_core.c` |
| `Core.dll` | `?Names@FName@@0V?$TArray@PAUFNameEntry@@@@A` | `0x10268908` | `0x168908` | *(global)* | `overrides_core.c` / `uobj.c` |
| `Core.dll` | `?GObjObjects@UObject@@0V?$TArray@PAVUObject@@@@A` | `0x1026f324` | `0x16f324` | *(global)* | `overrides_core.c` / `uobj.c` |
| `Core.dll` | `?PrivateStaticClass@UClass@@0V1@A` | `0x101dad30` | `0x0dad30` | *(global)* | `overrides_core.c` |
| `Core.dll` | `?FindFunction@UObject@@QAEPAVUFunction@@VFName@@H@Z` | `0x1013eb60` | `0x03eb60` | *(direct)* | `uobj.c` |
| `Core.dll` | `?ProcessEvent@UObject@@UAEXPAVUFunction@@PAX1@Z` | `0x1012b600` | `0x02b600` | *(direct)* | `uobj.c` |
| `Core.dll` | `??4FString@@QAEAAV0@PBG@Z` | `0x1010adf0` | `0x00adf0` | *(direct)* | `uobj.c` |
| `Core.dll` | `?GetStateFrame@UObject@@QAEPAUFStateFrame@@XZ` | `0x10102490` | `0x002490` | *(direct)* | `uobj.c` offset ref |
| `Core.dll` | `?execGetStateName@UObject@@QAEXAAUFFrame@@QAX@Z` | `0x10120920` | `0x020920` | *(direct)* | `uobj.c` offset ref |
| `Core.dll` | `?execIsInState@UObject@@QAEXAAUFFrame@@QAX@Z` | `0x10120890` | `0x020890` | *(direct)* | `uobj.c` offset ref |
| `Core.dll` | `?RotateAngleAxis@FVector@@QBE?AV1@HABV1@@Z` | `0x10106780` | `0x006780` | *(direct)* | `overrides_engine.c` ref |
| `Engine.dll` | `?UpdateMatrices@FCameraSceneNode@@UAEXXZ` | `0x120091ce` | `0x0091ce` | `0x12197e50` | `ovr_engine_camera_matrices` (WRAP) |
| `Engine.dll` | `?MasterProcessPostRender@UInteractionMaster@@QAEXPAVUCanvas@@@Z` | `0x1200b5e6` | `0x00b5e6` | `0x1212d4f0` | `ovr_engine_master_post_render` (WRAP) |
| `Engine.dll` | `?DrawTile@UCanvas@@UAEXPAVUMaterial@@MMMMMMMMMVFPlane@@1@Z` | `0x1200a9b6` | `0x00a9b6` | `0x120f8940` | `ovr_engine_canvas_draw_tile` (WRAP) |
| `Engine.dll` | `?WrappedPrint@UCanvas@@AAEXW4ERenderStyle@@AAH1PAVUFont@@MMHPBG@Z` | `0x120020fe` | `0x0020fe` | `0x120faf20` | `ovr_engine_canvas_wrapped_print` (WRAP) |
| `Engine.dll` | `?SaveGame@UGameEngine@@UAEXH@Z` | `0x12008549` | `0x008549` | `0x121191e0` | `ovr_engine_save_game` (WRAP) |
| `Engine.dll` | `?Flush@UEngine@@UAEXH@Z` | `0x12001f05` | `0x001f05` | `0x12104830` | `ovr_engine_flush` (WRAP) |
| `Engine.dll` | `?BoxCheck@FConvexVolume@@QAEEABVFVector@@0@Z` | `0x12001ebf` | `0x001ebf` | `0x121b3a60` | `ovr_engine_box_check` (WRAP) |
| `Engine.dll` | `?SphereCheck@FConvexVolume@@QAEEABVFSphere@@@Z` | `0x12002905` | `0x002905` | `0x121b3760` | `ovr_engine_sphere_check` (WRAP) |
| `Engine.dll` | `?FillVertexBuffer@USpriteEmitter@@UAEHPAVFSpriteParticleVertex@@PAVFLevelSceneNode@@@Z` | `0x1200c450` | `0x00c450` | `0x12203f00` | `ovr_engine_sprite_fill_vb` (WRAP) |
| `Engine.dll` | `?Get@UShadowBitmapMaterial@@UAEPAVUBitmapMaterial@@NPAVUViewport@@@Z` | `0x120027f2` | `0x0027f2` | `0x121e0580` | `ovr_engine_shadow_get` (WRAP) |
| `Engine.dll` | `?DrawTile@FCanvasUtil@@QAEXMMMMMMMMMPAVUMaterial@@VFColor@@@Z` | `0x1200a844` | `0x00a844` | `0x121b6c90` | `ovr_engine_shadow_draw_tile` (WRAP) |

### 6.2 Non-Exported Byte Signatures Table (`SIGS`, 10 / 10 + 9 / 9 Verified)

All `shrekNX/recomp/overrides.py` `SIGS` patterns match **uniquely (1 hit each)** in HP3 without modifying a single byte — only rename `"game.exe"` → `"hppoa.exe"` in `OVERRIDES`/`WRAPS`:

| `SIGS` Key | Module | HP3 Rebased VA | RVA | Orig VA | Override C Symbol | Status |
|---|---|---:|---:|---:|---|---|
| `field_next` | `Core.dll` | `0x1010a0f0` | `0x00a0f0` | `0x1010a0f0` | `ovr_core_field_next` | **1 hit (exact)** |
| `objit_next` | `Core.dll` | `0x10116ad0` | `0x016ad0` | `0x10116ad0` | `ovr_core_objit_next` | **1 hit (exact)** |
| `file_write` | `hppoa.exe` | `0x10907c80` | `0x007c80` | `0x10907c80` | `ovr_launch_file_write` | **1 hit (exact)** |
| `file_read` | `hppoa.exe` | `0x10908680` | `0x008680` | `0x10908680` | `ovr_launch_file_read` | **1 hit (exact)** |
| `cfg_get_string` | `hppoa.exe` | `0x10912b60` | `0x012b60` | `0x10912b60` | `ovr_launch_cfg_get_string` | **1 hit (exact)** |
| `file_size` | `hppoa.exe` | `0x10907da0` | `0x007da0` | `0x10907da0` | `ovr_launch_file_size` | **1 hit (exact)** |
| `skin_verts` | `Engine.dll` | `0x121edb60` | `0x1edb60` | `0x104edb60` | `ovr_engine_skin_verts` | **1 hit (exact)** |
| `d3d_commit_state` | `D3DDrv.dll` | `0x1281fe80` | `0x01fe80` | `0x1001fe80` | `ovr_d3ddrv_commit_state` | **1 hit (exact VA!)** |
| `d3d_set_mat_pass` | `D3DDrv.dll` | `0x12819eb0` | `0x019eb0` | `0x10019eb0` | `ovr_d3ddrv_set_mat_pass` | **1 hit (exact VA!)** |
| `d3d_ehvec_ctor` | `D3DDrv.dll` | `0x12802100` | `0x002100` | `0x10002100` | `ovr_d3ddrv_ehvec_ctor` | **1 hit (exact VA!)** |
| `memcpy` | 9 modules | *(see §3.3)* | — | — | `ovr_memcpy` | **1 hit × 9 (exact)** |

### 6.3 Disassembly-Verified Guest Struct Offset Tables

Every single offset below was verified directly in HP3's `objdump` disassembly; **0 offsets shifted** relative to `shrekNX`.

#### Core Object Model & Math (`Core.dll` — `overrides_core.c`, `uobj.c`)
| Struct / Concept | Field / Macro | Verified HP3 Offset / Value | Verified In |
|---|---|---:|---|
| `UObject` | `OBJ_INDEX` | `+0x04` | `UObject::SaveConfig` (`0x10147af1`) |
| `UObject` | `UO_STATE_FRAME` | `+0x0C` | `UObject::GetStateFrame` (`0x10102490`) |
| `UObject` | `OBJ_OUTER` / `UO_OUTER` | `+0x18` | `UObject::SaveConfig` (`0x10147b15`) |
| `UObject` | `OBJ_NAME` / `UO_NAME` | `+0x20` | `UObject::SaveConfig` (`0x10147b20`), `execGetStateName` (`0x10120952`) |
| `UObject` | `OBJ_CLASS` / `UO_CLASS` | `+0x24` | `field_next` (`0x1010a113`), `objit_next` (`0x10116aec`) |
| `FStateFrame` | `USF_STATE_NODE` | `+0x1C` | `execGetStateName` (`0x1012094b`), `execIsInState` (`0x101208e2`) |
| `FNameEntry` | UTF-16 `Name[]` string | `+0x0C` | `UObject::SaveConfig` (`0x10147b34`) |
| `UField` | `FIELD_SUPER` / `UF_SUPER` | `+0x2C` | `objit_next` (`0x10116af9`), `SaveConfig` (`0x10147db6`) |
| `UField` | `FIELD_NEXT` / `UF_NEXT` | `+0x30` | `field_next` (`0x1010a11e`), `SaveConfig` (`0x10147d8c`) |
| `UStruct` | `STRUCT_CHILDREN` / `US_CHILDREN` | `+0x40` | `field_next` (`0x1010a13a`), `SaveConfig` (`0x10147b41`) |
| `UStruct` vtable | `VT_INHERITANCE_SUPER` | `+0x80` | `field_next` (`0x1010a12e`) |
| `UProperty` | `UP_DIM` / `ElementSize` / `UP_OFFSET` | `+0x38` / `+0x3C` / `+0x4C` | `SaveConfig` (`0x10147d18`, `0x10147c60`), `UBoolProperty::Link` (`0x1014e51c`) |
| `UBoolProperty` | `UBP_MASK` | `+0x70` | `UBoolProperty::Link` (`0x1014e4e7`, `0x1014e511`) |
| `UClass` | `CLASS_FLAGS` / `CLASS_CAST_FLAGS` | `+0x49C` (`CAST_PROPERTY=0x8000`, `CLASS_CONFIG=0x4`) | `field_next` (`0x1010a116`), `SaveConfig` (`0x10147dbd`) |
| `UClass` | `CLASS_DEFAULTS` (`TArray<BYTE>`) | `+0x4EC` (`Data`), `+0x4F0` (`Num`) | `SaveConfig` (`0x10147e14`, `0x10147e3a`) |
| `UObject::SaveConfig` | Body length & call-site guard | `0x10147ab0..0x10147eb4` (`0x405 < 0x600`) | `LoadConfig` ret `+0x39b`, `objit_next` rets `+0x32f`/`+0x3a9` |
| `FBox` / `FVector` | `FBox`: `Min +0x00`, `Max +0x0C`, `IsValid +0x18`; `FVector`: `1e-8` at `0x101675e8` | Exact match (incl. `SafeNormal` float-X/Y / double-Z quirk & `appMemcmp` `-1/0/+1`) | `0x1010cb90`, `0x101337f0`, `0x10104270`, `0x10118d00` |

#### Launcher File I/O & INI Cache (`hppoa.exe` — `overrides_launch.c`, `ini_cache.h`)
| Struct | Field / Macro | Verified HP3 Offset / Value | Verified In |
|---|---|---:|---|
| `FArchiveFileWriter` | `FW_POS` / `FW_COUNT` / `FW_BUF` / `FW_BUF_SIZE` | `+0x48` / `+0x4C` / `+0x50` / `0x1000` (`ret 8`) | `0x10907c80` |
| `FArchiveFileReader` | `FR_POS` / `FR_BUF_BASE` / `FR_BUF_COUNT` / `FR_BUF` / `FR_BUF_SIZE` | `+0x4C` / `+0x50` / `+0x54` / `+0x58` / `0x400` (`eax=new_pos`, `ret 8`) | `0x10908680` |
| `FFileManagerWindows::FileSize` | Convention & missing return | `thiscall`, `ret 4`, `-1` (`0xFFFFFFFF`) | `0x10907da0` |
| `FConfigCacheIni` | `CFG_FILES` / `CFG_SYSTEM_INI` / `CFG_USER_INI` | `+0x04` / `+0x18` / `+0x24` | `FConfigCacheIni::Find` (`0x10911970`) |
| `TMap<FString,FConfigFile>` | `CFG_FILE_SIZE` / `CFG_FILE_SECS` | `0x30` / `+0x10` | `0x10911ba0` (`lea [esi+2*esi]; shl 4`) |
| `FConfigFile` (`TMap<FString,FConfigSection>`) | `CFG_SEC_SIZE` / `CFG_SEC_PAIRS` | `0x24` / `+0x10` | `FConfigFile::Find` (`0x10911f90`) |
| `FConfigSection` (`TMultiMap`) | `CFG_KV_SIZE` / key / value | `0x1C` / `+0x04` / `+0x10` (`GetString`: `ret 0x14`) | `FConfigSection::Find` (`0x10912cc0`), `GetString` (`0x10912b60`) |

#### Engine Widescreen, HUD, Save/Flush, Culling, Skinning, Particles & Shadows (`Engine.dll` — `overrides_engine.c`)
| Struct / Function | Field / Constant | Verified HP3 Offset / Value | Verified In |
|---|---|---:|---|
| `FCameraSceneNode` | `PROJ` / `SCREEN_TO_CAM` / `WORLD_TO_SCREEN` / `SCREEN_TO_WORLD` / `ViewOrigin` / `NODE_DET` / `NODE_FOV` | `+0x94` / `+0xD4` / `+0x114` / `+0x154` / `+0x194` / `+0x1B8` / `+0x1E0` | `UpdateMatrices` (`orig 0x10497e50`) |
| `UCanvas` | `CurX` / `SizeX` / `SizeY` | `+0x48` / `+0x64` / `+0x68` | `UCanvas::Update` (`0x103f99d0`), `WrappedPrint` (`0x103fafb0`) |
| `UCanvas` / `UInteractionMaster` | Stack cleans | `DrawTile`: `ret 0x48`; `WrappedPrint`: `ret 0x20`; `MasterProcessPostRender`: `ret 4` | `0x103f8b6e`, `0x103fb25d`, `0x1042d59b` |
| `UGameEngine::Tick` | `SaveGame` → `Flush(1)` call distance | `0x121234bd` → `0x12123521` (delta **`0x64 < 0x100`**, identical `esp`) | `UGameEngine::Tick` (`orig 0x104234b7..0x10423521`) |
| `FConvexVolume` | `Planes[32]` / `CV_NUM_PLANES` / cleans | `+0x000` (stride `0x10`) / `+0x200` / `BoxCheck` `ret 8`, `SphereCheck` `ret 4` | `0x104b3a60`, `0x104b3760` |
| `MeshSkinVerts` (`USkeletalMesh` / `Inst` / `LOD`) | Mesh `+0x1F0` (stride `0x120`), `+0x2D8`; Inst `+0xBC` (stride `0x30`), `+0xC0`, `+0xF8`, `+0x1A8`; LOD `+0x00`, `+0x0C`, `+0x10`, `+0x110`; `w_scale` | Exact match; `w_scale` @ `orig 0x1067a6b8` = **`0x31800080`** | `orig 0x104edb60..0x104ef0a0` |
| `USpriteEmitter` & `FParticle` | Emitter `+0x10C`, `+0x22C`, `+0x230`, `+0x338`, `+0x33C`, `+0x340`, `+0x344`/`+0x348`, `+0x350`/`+0x354`, `+0x40C`, `+0x418`, `+0x428`, `+0x4B0`, `+0x4C0`; `FParticle` stride `0xC8` (`+0x00`, `+0x0C`, `+0x30`, `+0x3C`, `+0x6C`, `+0x70`, `+0xA8`, `+0xAC`, `+0xB0`, `+0xBC`, `+0xC0`) | Exact match (`ret 8`) | `orig 0x10503f00..0x10505097` |
| `UShadowBitmapMaterial` & `FCanvasUtil` | `RenderTarget +0x54`, `ShadowTexture +0x58`; `UFinalBlend`: `Material +0x3C`, `Mode +0x40 == 8`; `UProxyBitmapMaterial +0x54 == ShadowTexture`; `UViewport +0x14C == RI`; blur step @ `orig 0x1066712c` | Exact match; blur step = **`1.5f`**; `Get`: `ret 0xC`; `FCanvasUtil::DrawTile`: `ret 0x2C` | `orig 0x104e0580..0x104e0de8`, `0x1031e740`, `0x104b6c90` |

#### Direct3D 8 Driver Hot Layer (`D3DDrv.dll` — `overrides_engine.c`)
| Struct / Function | Field / Constant | Verified HP3 Offset / Value | Verified In |
|---|---|---:|---|
| `FD3DRenderInterface` | `RenDev` / `CurrentState` (`cur_state->Pass`) | `+0x04` / `+0x2AA0C` (`cur_state + 0x550`) | `d3d_set_mat_pass` (`0x10019eb0`) |
| `UD3DRenderDevice` | `UseStencil` / `ResourceHash` / `AlphaTestFix` / `DefaultLODBias` / `MaxStages` / `MaxLights` / `MaxStreams` / `D3DDevice8` / `StateCache` | `+0x58` / `+0xC8` / `+0x4114` / `+0x4150` / `+0x41F8` / `+0x4204` / `+0x4220` / `+0x46CC` / `+0x2F6B0` | `0x10010e70`, `0x10019eb0`, `0x1001fe80` |
| `FD3DMaterialState` | Header `+0x00..+0x34` (Stages at `+0x34`), Stage stride `0x84` (`+0x38..+0x7C`), `FD3DTexture` `Tex2D +0x2C` / `Cube +0x30`, LOD bias thresh @ `0x1007974c` = **`-100.0f`** | Exact match (`ret 8`) | `0x10019eb0..0x1001a3f2` |
| `FD3DStateCache` | `D3D_HW_OFF = 0x924`; `RS +0x04..+0x70`; `TSS +0x74` (stride `0x3C`, 15 slots); `Xform +0x254` (stride `0x40`); `DirtyXf +0x514`; `VS +0x518`; `PS +0x51C`; `Streams +0x520` (stride `8`); `IB +0x5A0`; `Textures +0x5A8`; `Lights +0x5C8` (stride `0x68`, flags `+0x908`); total `0x124C` | Exact match (`ret`) | `0x1001fe80..0x10020f72` |
| `FD3DResource` Lookup | Hash `(((lo>>4)&0xFF0)+((lo>>16)&0xF))^(lo&0xFFF)` (`0x10021770`); `CacheID +0x08/+0x0C`, `Next +0x1C`, `Tex2D +0x2C` | Exact match | `0x10010e70`, `0x10021770` |
| `d3d_ehvec_ctor` | `__stdcall(ptr, stride, count, ctor)` `ret 0x10`; empty ctor `8B C1 C3` | Exact match | `0x10002100` |

### 6.4 Phase-3 Deltas & Checklist vs `shrekNX`
Only 4 minor HP3-specific adjustments are needed when activating Phase-3 overrides:
1. **`recomp/overrides.py`**: Change `"game.exe"` → `"hppoa.exe"` for `memcpy`, `file_write`, `file_read`, `cfg_get_string`, and `file_size`. All other keys, exports, and `SIGS` carry over verbatim.
2. **`runtime/overrides_core.c`**: No code changes needed — `ovr_core_save_config` line 281 (`g_mem[ex] == 0xE9 ? ... : ex`) already handles HP3's non-ILT direct export `Core.dll!SaveConfig` (`0x10147ab0`, length `0x405 < 0x600`).
3. **`runtime/game/uobj.c`**: Replace `"ShGUIController"` with `"HPGUIController"` in `uo_explore()`. (All `UO_*` / `UF_*` / `US_*` / `UP_*` / `UBP_*` / `USF_*` offsets are 100% identical.)
4. **`runtime/overrides_engine.c` (Visual Tuning in Phase 3)**: All engine hooks (`FCameraSceneNode::UpdateMatrices`, `UCanvas::DrawTile`, `UCanvas::WrappedPrint`, `UInteractionMaster::MasterProcessPostRender`) work out-of-the-box. Bytecode inspection of `HGame.u` (§7) confirms that all HP3 `GUIPage`s — including `HPPageFrontend` — are pure 2D 800×600 (4:3) screens, so `MenuAspect4x3=True` is enabled by default while 3D gameplay renders in 16:9 Hor+ with 16:9 HUD scaling.

---

## 7. UnrealScript UI, Hero, Camera, Inventory & Rumble Reference (`HGame.u` / `kwGame.u`)

Verified via UnrealScript package & bytecode inspection (`tools/recon/upkg.py` + `HGame.u`, `kwGame.u`, `GUI.u`, `Engine.u`) and `Core.dll` `llvm-objdump` disassembly for `runtime/game/{uobj,menu,rumble}.c`.

### 7.1 `Core.dll` Reflection Offsets (`runtime/game/uobj.c`)
All `Core.dll` struct offsets match `shrekNX` identically (zero shifts):
- `UObject`: `StateFrame +0x0C` (`UObject::GetStateFrame` `0x10102490`), `Outer +0x18`, `Name +0x20`, `Class +0x24`
- `FStateFrame`: `StateNode +0x1C` (`UObject::execGetStateName` `0x10120920`, `UObject::execIsInState` `0x10120890`)
- `UField` / `UStruct`: `SuperField +0x2C`, `Next +0x30`, `Children +0x40`
- `UProperty` / `UBoolProperty`: `ArrayDim +0x38`, `ElementSize +0x3C`, `Offset +0x4C`, `BitMask +0x70` (`UBoolProperty::Link` `0x1014e490`)

### 7.2 GUI Controller & Page Hierarchy (`runtime/game/menu.c`)
- **Controller**: `HGame.HPGUIController -> KWGUIController -> GUIController`. Standard properties (`MenuStack`, `ActivePage`, `MouseX`, `MouseY`, `bHideMouseCursor`, `bForceMouseCheck`, `FocusedControl`, `ActiveControl`) match `GUI.u`.
- **4:3 Menu Aspect**: Every HP3 `GUIPage` uses 800×600 fractional coordinates and 2D textures (`FEBG_11`, `BackgroundTest`, `PopUpHalf`, `Popup`, `CutBorder`). `d3d8_set_menu_active(page != 0)` activates 4:3 menu pillarboxing across all active pages.
- **No `GUITabControl`**: Every pause/options tab subclasses **`HPPageMainMenu -> HPGUIPage -> GUIPage`** (`Tab_Stats`, `Tab_Maps`, `Tab_Portraits`, `Tab_Minigames`, `Tab_Commerce`, `Tab_Shields`, `Tab_Cards` -> `Tab_CardsFolio`/`Tab_CardsDetail`, `Tab_Options` -> `Tab_OptionsInput`/`Tab_OptionsSoundVid`/`Tab_OptionsAdvanced`) and switches via `Controller.ReplaceMenu(...)`.
  - Top bar on `HPPageMainMenu`: `cButtonStatus`, `cButtonMap`, `cButtonQuest`, `cButtonHippoG`, `cButtonCommerce`, `cButtonShields`, `cButtonCards`, `cButtonOptions` + bottom corners `cButtonBack` and `cButtonQuit`.
  - `Tab_Options*` sub-tabs: `cBtnInput`, `cBtnSndVid`, `cBtnAdvanced` (using `OnMousePressed`). When opened from `HPPageFrontend` Options, `HPHeroController.bOptionsMenuOnly == true` disables the 8 top icons and `cButtonQuit`.
- **Clickable vs Decoy/Hover-Only Controls**:
  - Real clickable buttons on several pages (`HPPageFrontend` `cbtnNewGameMask`/`cbtnLoadMask`/`cBtnOptionsMask`/`cBtnQuitMask`, `HPPageLoadLevel` `cBtnLevel0..9`/`cBtnUp`/`cBtnDown`, `HPPageFinalExam` `cBtnYes`/`cBtnNo`, `Tab_CardsFolio` `cBtnCardWZ..BO`, `Tab_CardsDetail` `cBtnCard0..4`/`cBtnLeft`/`cBtnRight`) have **`bNeverFocus = true`** — `menu.c` must NOT reject `bNeverFocus` buttons.
  - Conversely, 10+ pages include an invisible focus-sink button named **`cDecoy`** (`StyleName=""`) plus hover-tooltip-only `*Mask`/`*Frame` buttons (`cBtnGame0..5Frame`, `cBtnCB0..5Mask`, `Tab_CardsFolio` `cBtnCard*Mask`, `HPPageHippoFlyMenu` `cBtnTrack*Mask`/`cBtnHigh*Mask`/`cBtnBest*Mask`/`cBtnCard*Mask`, `HPPageAchievements` `cBtnScroll*Mask`, `Tab_Stats` `cBtn*Mask`, `Tab_Portraits` `cBtnMask0..7`, `Tab_Commerce` `cBtnBean`/`cBtnPaste`/`cBtnCake`).
  - **Universal clickability rule**: A `GUIButton`/`GUIGFXButton` is interactive iff its `__OnClick__Delegate` OR `__OnMousePressed__Delegate` `FScriptDelegate` is non-null (`Object || FunctionName`). On `HPPageFrontend`, also skip `cbtnLoadMask` when `btnLoadDisabled == true`; on `HPPageLoadGame` (not `HPPageNewGame`), skip empty slots (`SlotInfo[i] == -1`).
- **Special Pages & Flags**:
  - `HPPageMainMenu` sets `bIgnoreEscape = true` and `bIgnoreTab = true`; `HPPageHippoFlyPause` sets `bIgnoreEscape = true`. Clear these in `menu.c` so `B`/`Esc` closes on first press.
  - `HPPageCredits` hides the cursor (`bHideMouseCursor = true`) and exits on `Esc`.
  - `HPPageHippoFlyMenu`'s `COMC_OnKeyEvent` consumes all keys (`return true`); cancel must click `cBtnBack`/`cBtnQuit`.
  - Checkboxes use `HPmoCheckBox -> moCheckBox -> GUIMultiComponent` wrapping `MyCheckBox` (`HPGUICheckBoxButton`); comboboxes use `HPGUIComboBox -> GUIComboBox`.
- **Console Options Patching**:
  - `Tab_OptionsSoundVid`: hide PC-only `cCbResolution` (`cLbl4`), `cCbColorDepth` (`cLbl5`), `cBtnApplyVideoChanges`; keep gamma/brightness/contrast/music/effects sliders, `cCkbReverseStereo`, and `cBtnViewCredits`.
  - `Tab_OptionsInput`: hide PC keybind buttons `cBtnKeyForward`..`cBtnKeySkipCutscene` (`cLbl0`, `cLbl1`, `cLbl4..11`) and `cBtnReset` (avoiding `bPolling` / `HPHeroController.bUnAssigned` → `HPPageUnassigned`); keep `cSldMouseSpeedGame` (`cLbl2`) and `cCkbMouseInvert` (`cLbl3`).
- **Back/Cancel Button Names & Localization**:
  - Names: `cButtonBack`, `cBtnBack`, `cBtnNo`, `cBtnCancel`, `cBtnResume`, `cBtnOk`.
  - `HpMenu.RUS` (CP1251): `Обратно`, `Отмена`, `Нет`, `НЕТ`, `Не покупать`, `Отменить изменения`, `Возобновить игру`, `Продолжить`.

### 7.3 Hero, Camera, HUD, Spells, Enemies & Collectibles (`runtime/game/rumble.c`)
- **Controller**: `HPHeroController` (`HarryController`) -> `KWHeroController` -> `PlayerController`. Key fields: `Camera`, `KWPawn`, `myHUD`, `Pawn`, `Player`, `bDoingCutScene`, `bMenuActive`, `bFlap` (wing flap), `bStillPulling` (Carpe Retractum). Key states: `PlayerWalking`, `PlayerClimbing`, `PlayerSliding`, `PlayerFlapping`, `PlayerFlappingHippo`, `PlayerHopping`, `StateRetractum`, `StateBossEncounter`, `StateHWE_DementorEncounter`.
- **Camera (`HPCam -> BaseCam`)**: `ECamMode` enum matches `shrekNX` 1:1 (`7 = CM_CutScene`, `13 = CM_MenuCam`). All `BaseCam` shake properties match (`SimpleShakeTime`, `SimpleShakeTotalTime`, `SimpleShakeMag`, `SimpleShakeDecayTime`, `ShakeOffset*`, `MaxShakeOffset`, `MaxShakeRoll`, `ShakeRollTime`, `bDoTrainShake`, `fTrainRoll`, `fTrainOverallMag`, `vForward`).
- **HUD & Cutscenes**: `HPHud -> KWHud`, `HPCutTextController -> KWCutTextController` (`CutTextController.bCutSceneInProgress`, `HPHud.bShowLoading`, `LevelInfo.Pauser`, `LevelInfo.bInSpecialPauseMode`).
- **Playable Pawns & Physics**: `HPHeroPawn` (`harry`/`HarryPawn`, `Ron`, `Hermione`) -> `HPCharacter -> HPPawn -> KWPawn -> KWPawnNative -> Pawn`, plus controllable creatures `AviforPawn` (`bWingFlap`, `StateFlameshoot`), `LapiforPawn` (`stateDig`/`stateJump`, `HitSpongifyPad`), and `Buckbeak`.
  - Health: `Pawn.Health` / `KWPawn.MaxHealth` (`HPPawn.bIsDoingKnockBack` on damage; states `stateHeroDying`, `DementorEncounterCollapse`).
  - Movement: `Actor.Physics` (`3 = PHYS_Swimming` — no `bInWater` prop), `KWPawn.bIsSliding`, `KWPawn.bDoingDoubleJump`, `HPCharacter.HitSpongifyPad` / `KWPawn.BouncePadHit` (no `bUseBouncePad` prop), states `StateRetractum` / `Mounting`.
- **Spell Casting & Enemy Hits**:
  - Casting: `HPCharacter` states `StateCasting` / `StateCast`, bool `HPCharacter.bJustCast` (flips true on `finalizeSpell`), `WeaponWand` state `StateFiring` (`LastCastedSpell` changes on each cast; `PatronumSpell` `StateCharge` / `fTimeChargingSoFar`).
  - Enemies (`Creatures` / `BossPawn`: `DementorBoss`, `MonsterBook`, `Peeves`, `Poxie`, `Bundimun`, `Imp`, `firecrab`, `Salamander`, `Gnome`, `CharmedSkeleton`): state transitions into `TakeHit`, `StartDying`, `stateKnockBack`, `stateFrozen`, `stateLoseArmor`, `stateShatter`, `stateFallingToDeath`, or `HPPawn.bIsDoingKnockBack` / `Pawn.Health` decrease.
- **Collectibles (`LevelInfo.InventoryCarrierPawn` -> `Actor.Inventory` chain)**:
  - `KWInventoryCollection` (`iNumItems` int; matched by class name): `JellybeanCollection`, `PumpkinPastyCollection`, `CauldronCakeCollection`.
  - Other collectibles: `WizardCardInvItem` / `ChallengeStarInvItem` (and managers `HGame.{WizardCardManager,ChallengeStarManager,SecretManager}` on `LevelInfo.Game`); `ChocolateFrog` heals `Pawn.Health` directly. No potion wheel (`runtime/game/potion.c` remains a stub).

