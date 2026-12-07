// Host input (SDL2) -> guest translation; called from main thread for each event (plat_on_event).
#pragma once

void input_event(const void *sdl_event);
// Main thread, before event loop: loads/creates port settings at <user_dir>/System/HP3.ini.
void input_init(const char *user_dir);
// Main thread, each loop iteration: analog sticks -> DirectInput joystick / menu cursor.
void input_tick(void);
// Controller rumble (HD Rumble 2.0 / SDL; thread-safe, respects RumbleStrength in HP3.ini).
void input_rumble(unsigned short low_freq, unsigned short high_freq, unsigned int duration_ms);
int input_rumble_enabled(void);
void input_set_rumble_enabled(int on);
// Target Switch docked resolution ([Video] DockedResolution: 720p / 900p / 1080p, default 1920x1080).
void input_docked_res(int *w, int *h);
// Active port language from HP3.ini ([Port] Language=eng|rus) or CLI --lang override.
const char *input_language(void);
void input_set_language(const char *lang);
// Window focus change (main thread).
void input_on_focus(int focused);
