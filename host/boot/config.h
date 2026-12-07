// Port configuration overrides applied to System/hppoa.ini, System/User.ini, and language overlays.
#pragma once
#include <stddef.h>

// Set [section] key=value in an 8-bit INI file (preserves CRLF/LF); adds key/section if missing.
// Returns 1 if modified, 0 if already equal, -1 on I/O error.
int boot_ini_set(const char *path, const char *section, const char *key, const char *value);

// Read [section] key value (without trailing newline) into out; returns 1 if found, 0 otherwise.
int boot_ini_get(const char *path, const char *section, const char *key, char *out, size_t cap);

// Configure whether boot_config_apply selects Engine.NullRenderDevice (headless=1) or D3DDrv.D3DRenderDevice (0).
void boot_config_set_headless(int headless);

// Set/get active port language ("eng" or "rus", default "eng").
// Accepts "eng"/"en"/"int" -> "eng", "rus"/"ru" -> "rus" (case-insensitive). Returns 1 if valid, 0 otherwise.
int boot_config_set_language(const char *lang);
const char *boot_config_language(void);

// Apply English/Russian localization overlay in <user>/System/ without modifying game/:
// - "rus": copies System/{BumpDialog,HpDialog,HpMenu,SaveTips}.RUS (raw CP1251) into <user>/System/*.int
//          and calls game_menu_set_language("rus").
// - "eng": removes overlay *.int (or copies System/*.ENG if game/system/*.int differs from *.ENG)
//          and calls game_menu_set_language("int").
// Safe to call after vfs_init() (e.g. from boot_config_apply or Quick Menu).
void boot_config_apply_language(const char *lang);

// After vfs_init: ensures <user>/System/hppoa.ini (copied from Default.ini if missing) has
// RenderDevice, AudioDevice, Language=int, ReduceMouseLag=False, UseJoystick=True, and resolution res_w x res_h (> 0);
// ensures <user>/System/User.ini (copied from defuser.ini if missing) has HP3 Joy* controller bindings
// where empty and MouseSmoothingMode=0 / MouseAccelThreshold=0.0; applies language overlay.
void boot_config_apply(int res_w, int res_h);
