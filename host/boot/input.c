// Host input (SDL events, main thread) -> guest: Win32 messages (WM_KEY*, WM_CHAR, WM_MOUSE*),
// GetKeyState key table, DirectInput mouse & joystick, and HP3NX Quick Menu overlay.
// Gamepad settings live in <user>/System/HP3.ini (g_hp3_default).
#include <SDL.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

#include "host/boot/config.h"
#include "host/boot/input.h"
#include "host/boot/rumble_mix.h"
#include "platform/platform.h"
#include "runtime/game/menu.h"
#include "runtime/game/rumble.h"
#include "runtime/hle/bink.h"
#include "runtime/hle/d3d8.h"
#include "runtime/hle/dinput8.h"
#include "runtime/hle/overlay.h"
#include "runtime/hle/user32.h"
#include "runtime/rt.h"

extern void (*hle_rumble_hook)(u16 low, u16 high, u32 ms);   // runtime/hle/misc.c
extern void (*hle_rumble_ev_hook)(const snx_rumble_ev *ev);  // runtime/hle/misc.c

enum {
    WM_CLOSE = 0x10, WM_KEYDOWN = 0x100, WM_KEYUP = 0x101, WM_CHAR = 0x102, WM_SYSKEYDOWN = 0x104,
    WM_SYSKEYUP = 0x105, WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202,
    WM_RBUTTONDOWN = 0x204, WM_RBUTTONUP = 0x205, WM_MBUTTONDOWN = 0x207, WM_MBUTTONUP = 0x208,
    WM_MOUSEWHEEL = 0x20A,
};

static u32 vk_of(SDL_Scancode sc)
{
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z)
        return 'A' + (u32)(sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
        return '1' + (u32)(sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12)
        return 0x70 + (u32)(sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9)
        return 0x61 + (u32)(sc - SDL_SCANCODE_KP_1);
    switch (sc) {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0D;
    case SDL_SCANCODE_ESCAPE: return 0x1B;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_PERIOD: return 0x6E;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
    default: return 0;
    }
}

static u32 g_buttons;                   // MK_LBUTTON 1, MK_RBUTTON 2, MK_MBUTTON 0x10
static float g_cu = 0.5f, g_cv = 0.5f;  // normalized cursor position inside window

static u32 cursor_lparam(void)
{
    int x, y;
    if (!d3d8_window_to_target(g_cu, g_cv, &x, &y)) {
        x = (int)(g_cu * 1280.0f);
        y = (int)(g_cv * 720.0f);
    }
    user32_set_cursor_pos(x, y);
    return (u32)(u16)x | (u32)(u16)y << 16;
}

static u32 mouse_lparam(int wx, int wy)
{
    SDL_Window *w = SDL_GetMouseFocus();
    int ww = 1, wh = 1;
    if (w)
        SDL_GetWindowSize(w, &ww, &wh);
    g_cu = (float)wx / (float)ww;
    g_cv = (float)wy / (float)wh;
    return cursor_lparam();
}

static void key(u32 vk, int down)
{
    u32 hwnd = user32_focus();
    if (!hwnd)
        return;
    user32_set_key(vk, down);
    user32_post(hwnd, down ? WM_KEYDOWN : WM_KEYUP, vk, 1u | (down ? 0 : 3u << 30));
}

// Inside UE2 menus, GUI.dll!UGUIController::NativeKeyEvent (0x12a19437) overwrites State=3 (WM_KEYUP)
// to State=1 (IST_Press) before dispatching to ActivePage->NativeKeyEvent. Posting WM_KEYUP(0x1B)
// while a menu is open would fire a SECOND Escape press on button release (closing nested pages twice).
// Because UGUIController consumes WM_KEYDOWN, UInput::KeyDown[0x1B] stays 0, so posting WM_KEYDOWN(0x1B)
// alone (without user32_set_key or WM_KEYUP) delivers exactly one clean Escape press.
static void key_menu_escape(void)
{
    u32 hwnd = user32_focus();
    if (!hwnd)
        return;
    user32_post(hwnd, WM_KEYDOWN, 0x1B, 1u);
}

static void mouse_button(int idx, int down, u32 lparam)
{
    static const u32 mk[3] = {1, 2, 0x10}, vk[3] = {1, 2, 4};
    static const u32 msg[3][2] = {{WM_LBUTTONUP, WM_LBUTTONDOWN},
                                  {WM_RBUTTONUP, WM_RBUTTONDOWN},
                                  {WM_MBUTTONUP, WM_MBUTTONDOWN}};
    u32 hwnd = user32_focus();
    g_buttons = down ? g_buttons | mk[idx] : g_buttons & ~mk[idx];
    dinput8_mouse_button(idx, down);
    user32_set_key(vk[idx], down);
    if (hwnd)
        user32_post(hwnd, msg[idx][down], g_buttons, lparam);
}

static void wheel(int clicks)
{
    u32 hwnd = user32_focus();
    dinput8_mouse_move(0, 0, clicks * 120);
    if (hwnd)
        user32_post(hwnd, WM_MOUSEWHEEL, g_buttons | (u32)(u16)(s16)(clicks * 120) << 16, 0);
}

// ---------------------------------------------------------------- gamepad
static float g_axis[SDL_CONTROLLER_AXIS_MAX];
static int g_trig[2];
enum { PB_ZL = SDL_CONTROLLER_BUTTON_MAX, PB_ZR, PB_N };
enum {
    T_LMB = 0x1000, T_RMB, T_MMB, T_WHEEL_UP, T_WHEEL_DOWN, T_FPS, T_JOY, T_NAV, T_SELECT, T_BACK, T_TAB_PREV,
    T_TAB_NEXT, T_QUICKMENU, T_MENU_ESC
};
static const char *const g_pb_name[PB_N] = {
    [SDL_CONTROLLER_BUTTON_A] = "A", [SDL_CONTROLLER_BUTTON_B] = "B", [SDL_CONTROLLER_BUTTON_X] = "X",
    [SDL_CONTROLLER_BUTTON_Y] = "Y", [SDL_CONTROLLER_BUTTON_BACK] = "Minus", [SDL_CONTROLLER_BUTTON_START] = "Plus",
    [SDL_CONTROLLER_BUTTON_LEFTSTICK] = "LStick", [SDL_CONTROLLER_BUTTON_RIGHTSTICK] = "RStick",
    [SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = "L", [SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = "R",
    [SDL_CONTROLLER_BUTTON_DPAD_UP] = "DPadUp", [SDL_CONTROLLER_BUTTON_DPAD_DOWN] = "DPadDown",
    [SDL_CONTROLLER_BUTTON_DPAD_LEFT] = "DPadLeft", [SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = "DPadRight",
    [PB_ZL] = "ZL", [PB_ZR] = "ZR",
};
static const u8 g_pb_joy[PB_N] = {
    [SDL_CONTROLLER_BUTTON_A] = 1, [SDL_CONTROLLER_BUTTON_B] = 2, [SDL_CONTROLLER_BUTTON_X] = 3,
    [SDL_CONTROLLER_BUTTON_Y] = 4, [SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = 5, [SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = 6,
    [PB_ZL] = 7, [PB_ZR] = 8, [SDL_CONTROLLER_BUTTON_BACK] = 9, [SDL_CONTROLLER_BUTTON_START] = 10,
    [SDL_CONTROLLER_BUTTON_LEFTSTICK] = 11, [SDL_CONTROLLER_BUTTON_RIGHTSTICK] = 12,
};
static const struct {
    const char *name;
    u32 t;
} g_key_names[] = {
    {"LeftMouse", T_LMB}, {"RightMouse", T_RMB}, {"MiddleMouse", T_MMB}, {"MouseWheelUp", T_WHEEL_UP},
    {"MouseWheelDown", T_WHEEL_DOWN}, {"Enter", 0x0D}, {"Escape", 0x1B}, {"Space", 0x20}, {"Tab", 0x09},
    {"Backspace", 0x08}, {"Shift", 0x10}, {"Ctrl", 0x11}, {"Alt", 0x12}, {"Pause", 0x13}, {"CapsLock", 0x14},
    {"PageUp", 0x21}, {"PageDown", 0x22}, {"End", 0x23}, {"Home", 0x24}, {"Left", 0x25}, {"Up", 0x26},
    {"Right", 0x27}, {"Down", 0x28}, {"Insert", 0x2D}, {"Delete", 0x2E}, {"Semicolon", 0xBA}, {"Equals", 0xBB},
    {"Comma", 0xBC}, {"Minus", 0xBD}, {"Period", 0xBE}, {"Slash", 0xBF}, {"Tilde", 0xC0}, {"LeftBracket", 0xDB},
    {"Backslash", 0xDC}, {"RightBracket", 0xDD}, {"SingleQuote", 0xDE}, {"ToggleFPS", T_FPS},
    {"QuickMenu", T_QUICKMENU},
};

#define HP3_INI_VERSION 2
static const char g_hp3_default[] =
    "; HP3NX port settings. Editable here or in-game via Quick Menu (ZL+Plus).\n"
    "[Port]\n"
    "Version=2\n"
#ifdef SNX_VARIANT_RUS
    "Language=rus        ; UI & game text language: eng or rus (takes effect in game on restart)\n"
#else
    "Language=eng        ; UI & game text language: eng or rus (takes effect in game on restart)\n"
#endif
    "\n"
    "[Overlay]\n"
    "ShowFPS=False       ; corner FPS counter (also toggleable via ZL+Minus)\n"
    "HudAspect16x9=True  ; unstretched 16:9 HUD scaling\n"
    "MenuAspect4x3=True  ; pillarbox 4:3 menus on widescreen displays (3D gameplay stays 16:9 Hor+)\n"
    "\n"
    "[Video]\n"
    "DockedResolution=1080p ; Switch docked resolution: 720p, 900p, or 1080p\n"
    "\n"
    "; Gamepad: exposed to HP3 as a DirectInput joystick (Joy1..Joy12 = A..RStick, Joy13..16 = D-Pad,\n"
    "; JoyX/JoyY = Left Stick, JoyU/JoyV = Right Stick). In-game actions live in System/User.ini [Engine.Input].\n"
    "[Pad]\n"
    "Layer=ZL            ; chord layer modifier (None disables chords)\n"
    "Plus=Escape         ; Escape=ShowMenu in HP3 defuser.ini\n"
    "MoveSpeed=1200      ; full left-stick run speed (matches W=MoveForward)\n"
    "CameraSpeed=52      ; right-stick camera turn rate\n"
    "InvertCameraY=False\n"
    "DeadZone=0.15       ; circular stick deadzone\n"
    "AnalogWalk=True     ; gentle left-stick tilt toggles Joy7=Walking\n"
    "Rumble=True\n"
    "RumbleStrength=100  ; 0..150%% (step 10%%, 0 = off)\n"
    "ZL+Minus=ToggleFPS\n"
    "ZL+Plus=QuickMenu\n";

static char g_cfg_path[1100];
static char g_user_dir[1024];
static u32 g_map[2][PB_N];  // [layer][button] -> VK or T_*; 0 = joystick (none in chord layer)
static u32 g_held[PB_N];
static u32 g_joy_frozen;
static int g_layer_btn = -1, g_layer, g_menu;
static float g_move_speed = 1200.0f, g_cam_speed = 52.0f, g_dead = 0.15f;
static int g_invert_y, g_analog_walk = 1;
#ifdef SNX_VARIANT_RUS
static int g_lang_rus = 1;
#else
static int g_lang_rus = 0;
#endif
static int g_docked_res = 2;  // 0: 720p, 1: 900p, 2: 1080p (atomic)
static int g_docked_res_changed;
static float g_cam_boost_t;
static int g_walk_state;
static int g_lstick_dir = -1;
static u32 g_lstick_next;
#ifdef __SWITCH__
static u32 g_nx_prev_pad_mask;
#endif

static const int g_docked_dims[3][2] = {{1280, 720}, {1600, 900}, {1920, 1080}};
static const char *const g_docked_names[3] = {"720p", "900p", "1080p"};

void input_docked_res(int *w, int *h)
{
    int idx = __atomic_load_n(&g_docked_res, __ATOMIC_RELAXED);
    if (idx < 0 || idx > 2)
        idx = 2;
    if (w)
        *w = g_docked_dims[idx][0];
    if (h)
        *h = g_docked_dims[idx][1];
}

static void release_all(int freeze_joy);
static int qm_is_open(void);

void input_on_focus(int focused)
{
    if (!focused) {
        g_layer = 0;
        g_walk_state = 0;
        g_cam_boost_t = 0.0f;
    }
}

// ---------------------------------------------------------------- controllers & rumble
#define MAX_PADS 8
static SDL_GameController *g_pads[MAX_PADS];
static pthread_mutex_t g_pad_lock = PTHREAD_MUTEX_INITIALIZER;

static int sdl_rumble_sink(u16 low, u16 high, u32 ms, void *ctx)
{
    (void)ctx;
    static int logged;
    int n = 0, ok = 0;
    pthread_mutex_lock(&g_pad_lock);
    for (int i = 0; i < MAX_PADS; i++)
        if (g_pads[i]) {
            n++;
            ok += SDL_GameControllerRumble(g_pads[i], low, high, ms) == 0;
        }
    pthread_mutex_unlock(&g_pad_lock);
    if ((low || high) && logged < 3) {
        logged++;
        fprintf(stderr, "[pad] rumble %04x/%04x %u ms: %d of %d pads%s%s\n", low, high, ms, ok, n,
                ok < n ? ", " : "", ok < n ? SDL_GetError() : "");
    }
    return ok;
}

static void on_pad_added(int which)
{
    SDL_GameController *gc = SDL_GameControllerOpen(which);
    if (!gc)
        return;
    SDL_JoystickID id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
    pthread_mutex_lock(&g_pad_lock);
    int free_i = -1, dup = 0;
    for (int i = 0; i < MAX_PADS; i++) {
        if (g_pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i])) == id)
            dup = 1;
        else if (!g_pads[i] && free_i < 0)
            free_i = i;
    }
    if (!dup && free_i >= 0)
        g_pads[free_i] = gc;
    else
        SDL_GameControllerClose(gc);
    pthread_mutex_unlock(&g_pad_lock);
#ifndef __SWITCH__
    if (!dup && free_i >= 0)
        fprintf(stderr, "[pad] %s connected, rumble %s\n",
                SDL_GameControllerName(gc) ? SDL_GameControllerName(gc) : "?",
                SDL_GameControllerHasRumble(gc) ? "yes" : "no");
#endif
}

static void on_pad_disconnected_autopause(void)
{
    memset(g_axis, 0, sizeof g_axis);
    g_trig[0] = g_trig[1] = 0;
    g_layer = 0;
    g_walk_state = 0;
    g_cam_boost_t = 0.0f;
    release_all(0);
    g_joy_frozen = 0;
    rumble_mix_stop_all(0);
    if (!g_menu && !qm_is_open()) {
        fprintf(stderr, "[pad] controller disconnected during gameplay -> auto-pause\n");
        key(0x1B, 1);
        key(0x1B, 0);
    }
}

static void on_pad_removed(SDL_JoystickID id)
{
    int had = 0, left = 0;
    pthread_mutex_lock(&g_pad_lock);
    for (int i = 0; i < MAX_PADS; i++) {
        if (g_pads[i]) {
            had++;
            if (SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pads[i])) == id) {
                SDL_GameControllerClose(g_pads[i]);
                g_pads[i] = NULL;
            } else {
                left++;
            }
        }
    }
    pthread_mutex_unlock(&g_pad_lock);
#ifndef __SWITCH__
    if (had > 0 && left == 0)
        on_pad_disconnected_autopause();
#else
    (void)had;
    (void)left;
#endif
}

void input_rumble(unsigned short low_freq, unsigned short high_freq, unsigned int duration_ms)
{
    rumble_mix_push_legacy((u16)low_freq, (u16)high_freq, (u32)duration_ms);
}

int input_rumble_enabled(void) { return rumble_mix_enabled(); }
void input_set_rumble_enabled(int on) { rumble_mix_set_enabled(on); }

static int pad_button_of(const char *n)
{
    for (int b = 0; b < PB_N; b++)
        if (g_pb_name[b] && !strcasecmp(g_pb_name[b], n))
            return b;
    return -1;
}

static u32 key_of(const char *n)
{
    size_t len = strlen(n);
    if (len == 1 && isalnum((unsigned char)n[0]))
        return (u32)toupper((unsigned char)n[0]);
    if ((n[0] == 'F' || n[0] == 'f') && len <= 3 && atoi(n + 1) >= 1 && atoi(n + 1) <= 12)
        return 0x6F + (u32)atoi(n + 1);
    if (!strncasecmp(n, "NumPad", 6) && len == 7 && isdigit((unsigned char)n[6]))
        return 0x60 + (u32)(n[6] - '0');
    for (size_t i = 0; i < sizeof g_key_names / sizeof g_key_names[0]; i++)
        if (!strcasecmp(g_key_names[i].name, n))
            return g_key_names[i].t;
    return 0;
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    for (char *t = s + strlen(s); t > s && isspace((unsigned char)t[-1]);)
        *--t = 0;
    return s;
}

static int is_true(const char *v) { return !strcasecmp(v, "True") || !strcmp(v, "1"); }

static int write_cfg_default(void)
{
    if (!g_cfg_path[0])
        return -1;
    if (g_user_dir[0]) {
        char sysdir[1100];
        mkdir(g_user_dir, 0755);
        snprintf(sysdir, sizeof sysdir, "%s/System", g_user_dir);
        mkdir(sysdir, 0755);
    }
    char tmp[1200];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", g_cfg_path);
    if (n < 0 || (size_t)n >= sizeof tmp)
        return -1;
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return -1;
    size_t len = sizeof g_hp3_default - 1;
    int ok = fwrite(g_hp3_default, 1, len, f) == len && fflush(f) == 0;
#ifndef __SWITCH__
    if (ok)
        (void)fsync(fileno(f));
#endif
    if (fclose(f) != 0 || !ok) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, g_cfg_path) != 0) {
#ifdef __SWITCH__
        if (errno == EEXIST && remove(g_cfg_path) == 0 && rename(tmp, g_cfg_path) == 0)
            return 0;
#endif
        remove(tmp);
        return -1;
    }
    return 0;
}

static void qm_draw(int w, int h);
static void qm_sync_snapshot(void);

const char *input_language(void) { return g_lang_rus ? "rus" : "eng"; }

void input_set_language(const char *lang)
{
    if (!lang || !*lang)
        return;
    if (!strcasecmp(lang, "rus") || !strcasecmp(lang, "ru"))
        g_lang_rus = 1;
    else if (!strcasecmp(lang, "eng") || !strcasecmp(lang, "en") || !strcasecmp(lang, "int"))
        g_lang_rus = 0;
    else
        return;
    qm_sync_snapshot();
}

static int load_settings(const char *text, const char *src)
{
    memset(g_map, 0, sizeof g_map);
    g_layer_btn = -1;
    g_cam_speed = 52.0f;
    g_move_speed = 1200.0f;
    g_dead = 0.15f;
    g_invert_y = 0;
    g_analog_walk = 1;
#ifdef SNX_VARIANT_RUS
    g_lang_rus = 1;
#else
    g_lang_rus = 0;
#endif
    __atomic_store_n(&g_docked_res, 2, __ATOMIC_RELAXED);
    d3d8_set_menu_aspect(1);  // HP3 menus are 4:3 by default; 3D gameplay uses 16:9 Hor+
    d3d8_set_hud_aspect(1);
    int rmb_bool = 1, rmb_has_str = 0, rmb_str = 100;
    g_map[1][SDL_CONTROLLER_BUTTON_START] = T_QUICKMENU;
    enum { SEC_OTHER, SEC_PAD, SEC_VIDEO };
    int sec_id = SEC_OTHER, version = 0;
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char ln[256];
        snprintf(ln, sizeof ln, "%.*s", (int)(n < sizeof ln ? n : sizeof ln - 1), p);
        p += n + (e ? 1 : 0);
        char *c = strchr(ln, ';'), *eq = strchr(ln, '=');
        if (c)
            *c = 0;
        char *sec = trim(ln);
        if (*sec == '[') {
            sec_id = !strncasecmp(sec, "[Pad]", 5)     ? SEC_PAD
                     : !strncasecmp(sec, "[Video]", 7) ? SEC_VIDEO
                                                       : SEC_OTHER;
            continue;
        }
        if (!eq || (c && c < eq))
            continue;
        *eq = 0;
        char *k = trim(ln), *v = trim(eq + 1);
        if (sec_id == SEC_VIDEO) {
            if (!strcasecmp(k, "DockedResolution")) {
                int idx = !strcasecmp(v, "720p") || !strcmp(v, "720")    ? 0
                          : !strcasecmp(v, "900p") || !strcmp(v, "900")  ? 1
                          : !strcasecmp(v, "1080p") || !strcmp(v, "1080") ? 2
                                                                          : 2;
                __atomic_store_n(&g_docked_res, idx, __ATOMIC_RELAXED);
            }
            continue;
        }
        if (sec_id == SEC_OTHER) {
            if (!strcasecmp(k, "ShowFPS"))
                d3d8_set_fps_overlay(is_true(v));
            else if (!strcasecmp(k, "MenuAspect4x3"))
                d3d8_set_menu_aspect(is_true(v));
            else if (!strcasecmp(k, "HudAspect16x9"))
                d3d8_set_hud_aspect(is_true(v));
            else if (!strcasecmp(k, "Language"))
                g_lang_rus = (!strcasecmp(v, "rus") || !strcasecmp(v, "ru")) ? 1 : 0;
            else if (!strcasecmp(k, "Version"))
                version = atoi(v);
            continue;
        }
        if (!strcasecmp(k, "Layer")) {
            g_layer_btn = strcasecmp(v, "None") ? pad_button_of(v) : -1;
            continue;
        }
        if (!strcasecmp(k, "MoveSpeed") || !strcasecmp(k, "CameraSpeed") || !strcasecmp(k, "DeadZone")) {
            float f = (float)atof(v);
            *(!strcasecmp(k, "MoveSpeed") ? &g_move_speed : !strcasecmp(k, "CameraSpeed") ? &g_cam_speed : &g_dead) = f;
            continue;
        }
        if (!strcasecmp(k, "InvertCameraY")) {
            g_invert_y = is_true(v);
            continue;
        }
        if (!strcasecmp(k, "AnalogWalk")) {
            g_analog_walk = is_true(v);
            continue;
        }
        if (!strcasecmp(k, "Rumble")) {
            rmb_bool = is_true(v);
            continue;
        }
        if (!strcasecmp(k, "RumbleStrength")) {
            rmb_str = atoi(v);
            rmb_has_str = 1;
            continue;
        }
        char *plus = strchr(k, '+');
        int b = pad_button_of(plus ? plus + 1 : k);
        u32 t = *v ? key_of(v) : 0;
        if (b < 0 || (*v && !t))
            fprintf(stderr, "[input] %s: cannot parse '%s=%s'\n", src, k, v);
        else
            g_map[plus != NULL][b] = t;
    }
    if (g_dead < 0.0f || g_dead > 0.9f)
        g_dead = 0.15f;
    rumble_mix_set_strength(rmb_has_str ? rmb_str : (rmb_bool ? 100 : 0));
    return version == HP3_INI_VERSION;
}

void input_init(const char *user_dir)
{
    char old[1100];
    snprintf(g_user_dir, sizeof g_user_dir, "%s", user_dir ? user_dir : "");
    snprintf(g_cfg_path, sizeof g_cfg_path, "%s/System/HP3.ini", g_user_dir);
    ov_set_draw_hook(qm_draw);
    rumble_mix_set_sdl_sink(sdl_rumble_sink, NULL);
    hle_rumble_ev_hook = rumble_mix_push;
    hle_rumble_hook = rumble_mix_push_legacy;
    FILE *f = fopen(g_cfg_path, "rb");
    if (f) {
        char *text = calloc(1, 64 << 10);
        int ok = 0;
        if (text) {
            text[fread(text, 1, (64 << 10) - 1, f)] = 0;
            ok = load_settings(text, g_cfg_path);
        }
        free(text);
        fclose(f);
        if (ok) {
            qm_sync_snapshot();
            return;
        }
        snprintf(old, sizeof old, "%s.old", g_cfg_path);
        remove(old);
        rename(g_cfg_path, old);
        fprintf(stderr, "[input] %s: old format, saved as %s\n", g_cfg_path, old);
    }
    load_settings(g_hp3_default, "default");
    qm_sync_snapshot();
    write_cfg_default();
}

static u32 g_joy_buttons;  // Joy1..Joy12 (bits 0..11) + D-Pad (bits 16..19)

static int g_click_state;
static int g_click_up;
static unsigned g_click_ticket;

static void sync_cursor(float x, float y)
{
    float u, v;
    if (d3d8_target_to_window(x, y, &u, &v)) {
        g_cu = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
        g_cv = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
    }
}

static void click_at(float x, float y)
{
    if (g_click_state == 2)
        mouse_button(0, 0, cursor_lparam());
    sync_cursor(x, y);
    g_click_ticket = game_menu_point(x, y);
    g_click_state = 1;
    g_click_up = 0;
}

static void click_release(void)
{
    if (g_click_state == 2) {
        mouse_button(0, 0, cursor_lparam());
        g_click_state = 0;
    } else if (g_click_state == 1)
        g_click_up = 1;
}

static void click_tick(void)
{
    if (g_click_state == 1 && game_menu_point_done(g_click_ticket)) {
        mouse_button(0, 1, cursor_lparam());
        g_click_state = 2;
    } else if (g_click_state == 2 && g_click_up) {
        mouse_button(0, 0, cursor_lparam());
        g_click_state = 0;
    }
}

static void touch(float u, float v)
{
    int x, y;
    if (d3d8_window_to_target(u, v, &x, &y))
        click_at((float)x, (float)y);
}

static void back(int down)
{
    game_rect r;
    if (!down) {
        click_release();
        return;
    }
    if (game_menu_is_deleting()) {
        game_menu_cancel_delete();
        return;
    }
    if (game_menu_back(&r)) {
        if (getenv("SNX_LOG_MENU"))
            fprintf(stderr, "[menu] back: click (%.0f,%.0f)\n", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2);
        click_at((r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2);
        return;
    }
    key_menu_escape();
}

static u32 g_nav_key;
static int g_nav_dir = -1;
static u32 g_nav_next;

static void nav(int dir, int down)
{
    static const u32 arrows[4] = {0x26, 0x28, 0x25, 0x27};
    int kind = GM_NONE;
    if (!down) {
        if (g_nav_key)
            key(g_nav_key, 0);
        g_nav_key = 0;
        if (dir == g_nav_dir)
            g_nav_dir = -1;
        return;
    }
    if (dir != g_nav_dir) {
        g_nav_dir = dir;
        g_nav_next = SDL_GetTicks() + 400;
    }
    game_menu_open(&kind);
    if (dir >= 2 && (kind == GM_SLIDER || kind == GM_COMBO)) {
        key(g_nav_key = arrows[dir], 1);
        return;
    }
    game_menu_nav(dir);
}

static void select_(int down)
{
    int kind = GM_NONE;
    static int pressed;
    game_menu_open(&kind);
    if (down && kind == GM_SLIDER)
        return;
    if (down && kind == GM_EDIT)
        game_menu_edit_activate();
    if (down || pressed)
        mouse_button(0, down, cursor_lparam());
    pressed = down;
}

static void qm_toggle(void);
static void qm_adjust(int dir);
static int qm_is_open(void);

static void send_target(int b, u32 t, int down)
{
    switch (t) {
    case 0: break;
    case T_LMB: case T_RMB: case T_MMB: mouse_button((int)(t - T_LMB), down, cursor_lparam()); break;
    case T_WHEEL_UP: if (down) wheel(1); break;
    case T_WHEEL_DOWN: if (down) wheel(-1); break;
    case T_FPS: if (down) d3d8_set_fps_overlay(!d3d8_fps_overlay()); break;
    case T_QUICKMENU: if (down) qm_toggle(); break;
    case T_MENU_ESC: if (down) key_menu_escape(); break;
    case T_NAV: nav(b - SDL_CONTROLLER_BUTTON_DPAD_UP, down); break;
    case T_SELECT: select_(down); break;
    case T_BACK: back(down); break;
    case T_TAB_PREV: case T_TAB_NEXT: if (down) game_menu_tab(t == T_TAB_NEXT ? 1 : -1); break;
    case T_JOY: {
        u32 bit = g_pb_joy[b] ? 1u << (g_pb_joy[b] - 1) : 1u << (16 + b - SDL_CONTROLLER_BUTTON_DPAD_UP);
        g_joy_buttons = down ? g_joy_buttons | bit : g_joy_buttons & ~bit;
        break;
    }
    default: key(t, down);
    }
}

// Switch SDL reports face buttons by Xbox position; remap to Switch printed labels (A/B/X/Y).
static int by_label(int b)
{
#ifdef __SWITCH__
    switch (b) {
    case SDL_CONTROLLER_BUTTON_A: return SDL_CONTROLLER_BUTTON_B;
    case SDL_CONTROLLER_BUTTON_B: return SDL_CONTROLLER_BUTTON_A;
    case SDL_CONTROLLER_BUTTON_X: return SDL_CONTROLLER_BUTTON_Y;
    case SDL_CONTROLLER_BUTTON_Y: return SDL_CONTROLLER_BUTTON_X;
    default: break;
    }
#endif
    return b;
}

static int is_dpad(int b) { return b >= SDL_CONTROLLER_BUTTON_DPAD_UP && b <= SDL_CONTROLLER_BUTTON_DPAD_RIGHT; }

static u32 target_of(int b)
{
    if (g_layer && (g_map[1][b] == T_QUICKMENU || g_map[1][b] == T_FPS))
        return g_map[1][b];
    if (!g_layer && (g_map[0][b] == T_QUICKMENU || g_map[0][b] == T_FPS))
        return g_map[0][b];
    if (g_menu) {
        switch (b) {
        case SDL_CONTROLLER_BUTTON_A: return T_SELECT;
        case SDL_CONTROLLER_BUTTON_B: return T_BACK;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return T_TAB_PREV;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return T_TAB_NEXT;
        case SDL_CONTROLLER_BUTTON_START: return T_MENU_ESC;
        case SDL_CONTROLLER_BUTTON_BACK: return 0x20;
        default: return is_dpad(b) ? T_NAV : 0;
        }
    }
    if (b == g_layer_btn)
        return 0;
    if (g_layer)
        return g_map[1][b];
    return g_map[0][b] ? g_map[0][b] : g_pb_joy[b] || is_dpad(b) ? T_JOY : 0;
}

static int g_qm_dir = -1;
static u32 g_qm_next;

static void pad_button(int b, int down)
{
    if (b < 0 || b >= PB_N)
        return;
    if (b == g_layer_btn)
        g_layer = down;
    if (qm_is_open()) {
        if (down) {
            if (b == SDL_CONTROLLER_BUTTON_B || b == SDL_CONTROLLER_BUTTON_START ||
                (g_layer && g_map[1][b] == T_QUICKMENU) || (!g_layer && g_map[0][b] == T_QUICKMENU))
                qm_toggle();
            else if (b == SDL_CONTROLLER_BUTTON_A)
                qm_adjust(4);
            else if (is_dpad(b)) {
                int dir = b - SDL_CONTROLLER_BUTTON_DPAD_UP;
                g_qm_dir = dir;
                g_qm_next = SDL_GetTicks() + 350;
                qm_adjust(dir);
            }
        } else if (is_dpad(b) && (b - SDL_CONTROLLER_BUTTON_DPAD_UP) == g_qm_dir) {
            g_qm_dir = -1;
        }
        return;
    }
    if (down && !g_menu && b != SDL_CONTROLLER_BUTTON_BACK && (bink_is_playing() || game_rumble_in_cutscene()))
        ov_notify_skip_activity();
    if (down) {
        if (g_held[b])
            return;
        g_held[b] = target_of(b);
        send_target(b, g_held[b], 1);
    } else {
        send_target(b, g_held[b], 0);
        g_held[b] = 0;
    }
}

static void release_all(int freeze_joy)
{
    u32 joy = g_joy_buttons;
    for (int b = 0; b < PB_N; b++)
        if (g_held[b]) {
            send_target(b, g_held[b], 0);
            g_held[b] = 0;
        }
    g_joy_buttons = 0;
    if (freeze_joy)
        g_joy_frozen = joy;
}

// ---------------------------------------------------------------- Quick Menu overlay
enum {
    QM_FPS, QM_HUD_ASPECT, QM_MENU_ASPECT, QM_DOCKED_RES, QM_LANG, QM_INVERT_Y,
    QM_CAM_SPEED, QM_MOVE_SPEED, QM_DEADZONE, QM_RUMBLE, QM_COUNT
};

static pthread_mutex_t g_qm_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int open, sel;
    int invert_y, rumble_pct, docked_res, lang_rus;
    float cam_speed, move_speed, dead;
} g_qm;

static int qm_is_open(void)
{
    pthread_mutex_lock(&g_qm_lock);
    int open = g_qm.open;
    pthread_mutex_unlock(&g_qm_lock);
    return open;
}

static void qm_sync_snapshot(void)
{
    int rmb = rumble_mix_strength();
    int dres = __atomic_load_n(&g_docked_res, __ATOMIC_RELAXED);
    pthread_mutex_lock(&g_qm_lock);
    g_qm.invert_y = g_invert_y;
    g_qm.cam_speed = g_cam_speed;
    g_qm.move_speed = g_move_speed;
    g_qm.dead = g_dead;
    g_qm.rumble_pct = rmb;
    g_qm.docked_res = dres;
    g_qm.lang_rus = g_lang_rus;
    pthread_mutex_unlock(&g_qm_lock);
}

static void qm_save_key(const char *sec, const char *k, const char *val)
{
    if (!g_cfg_path[0])
        return;
    if (boot_ini_set(g_cfg_path, sec, k, val) < 0) {
        if (write_cfg_default() == 0)
            boot_ini_set(g_cfg_path, sec, k, val);
    }
}

static void qm_save_one(int item)
{
    char buf[32];
    switch (item) {
    case QM_FPS:
        qm_save_key("Overlay", "ShowFPS", d3d8_fps_overlay() ? "True" : "False");
        break;
    case QM_HUD_ASPECT:
        qm_save_key("Overlay", "HudAspect16x9", d3d8_hud_aspect() ? "True" : "False");
        break;
    case QM_MENU_ASPECT:
        qm_save_key("Overlay", "MenuAspect4x3", d3d8_menu_aspect() ? "True" : "False");
        break;
    case QM_DOCKED_RES: {
        int idx = __atomic_load_n(&g_docked_res, __ATOMIC_RELAXED);
        if (idx < 0 || idx > 2)
            idx = 2;
        qm_save_key("Video", "DockedResolution", g_docked_names[idx]);
        break;
    }
    case QM_LANG:
        qm_save_key("Port", "Language", g_lang_rus ? "rus" : "eng");
        break;
    case QM_INVERT_Y:
        qm_save_key("Pad", "InvertCameraY", g_invert_y ? "True" : "False");
        break;
    case QM_CAM_SPEED:
        snprintf(buf, sizeof buf, "%.0f", g_cam_speed);
        qm_save_key("Pad", "CameraSpeed", buf);
        break;
    case QM_MOVE_SPEED:
        snprintf(buf, sizeof buf, "%.0f", g_move_speed);
        qm_save_key("Pad", "MoveSpeed", buf);
        break;
    case QM_DEADZONE:
        snprintf(buf, sizeof buf, "%.2f", g_dead);
        qm_save_key("Pad", "DeadZone", buf);
        break;
    case QM_RUMBLE: {
        int pct = rumble_mix_strength();
        snprintf(buf, sizeof buf, "%d", pct);
        qm_save_key("Pad", "RumbleStrength", buf);
        qm_save_key("Pad", "Rumble", pct > 0 ? "True" : "False");
        break;
    }
    default: break;
    }
}

static void qm_toggle(void)
{
    int now_open;
    pthread_mutex_lock(&g_qm_lock);
    now_open = !g_qm.open;
    g_qm.open = now_open;
    pthread_mutex_unlock(&g_qm_lock);
    g_qm_dir = -1;
    g_lstick_dir = -1;
    if (now_open) {
        g_docked_res_changed = 0;
        rumble_mix_stop_all(1);
        release_all(!g_menu);
        g_nav_dir = -1;
        qm_sync_snapshot();
    } else {
        if (!g_menu)
            g_joy_frozen = 0;
        if (g_docked_res_changed) {
            g_docked_res_changed = 0;
            if (plat_is_docked())
                plat_mark_mode_dirty();
        }
    }
}

static void qm_adjust(int dir)
{
    int sel, changed = 0, play_ui_tick = 1;
    pthread_mutex_lock(&g_qm_lock);
    if (dir == 0)
        g_qm.sel = (g_qm.sel + QM_COUNT - 1) % QM_COUNT;
    else if (dir == 1)
        g_qm.sel = (g_qm.sel + 1) % QM_COUNT;
    sel = g_qm.sel;
    pthread_mutex_unlock(&g_qm_lock);
    if (dir < 2) {
        rumble_mix_ui_tick(0);
        return;
    }
    switch (sel) {
    case QM_FPS:
        d3d8_set_fps_overlay(!d3d8_fps_overlay());
        changed = 1;
        break;
    case QM_HUD_ASPECT:
        d3d8_set_hud_aspect(!d3d8_hud_aspect());
        changed = 1;
        break;
    case QM_MENU_ASPECT:
        d3d8_set_menu_aspect(!d3d8_menu_aspect());
        changed = 1;
        break;
    case QM_DOCKED_RES: {
        int cur = __atomic_load_n(&g_docked_res, __ATOMIC_RELAXED);
        int nxt = dir == 2 ? (cur + 2) % 3 : (cur + 1) % 3;
        if (nxt != cur) {
            __atomic_store_n(&g_docked_res, nxt, __ATOMIC_RELAXED);
            g_docked_res_changed = 1;
            changed = 1;
        }
        break;
    }
    case QM_LANG:
        g_lang_rus = !g_lang_rus;
        boot_config_apply_language(g_lang_rus ? "rus" : "eng");
        changed = 1;
        break;
    case QM_INVERT_Y:
        g_invert_y = !g_invert_y;
        changed = 1;
        break;
    case QM_CAM_SPEED:
        if (dir == 2 || dir == 3) {
            float v = g_cam_speed + (dir == 3 ? 4.0f : -4.0f);
            v = v < 20.0f ? 20.0f : v > 160.0f ? 160.0f : v;
            if (v != g_cam_speed) {
                g_cam_speed = v;
                changed = 1;
            }
        }
        break;
    case QM_MOVE_SPEED:
        if (dir == 2 || dir == 3) {
            float v = g_move_speed + (dir == 3 ? 50.0f : -50.0f);
            v = v < 600.0f ? 600.0f : v > 1800.0f ? 1800.0f : v;
            if (v != g_move_speed) {
                g_move_speed = v;
                changed = 1;
            }
        }
        break;
    case QM_DEADZONE:
        if (dir == 2 || dir == 3) {
            float v = roundf((g_dead + (dir == 3 ? 0.05f : -0.05f)) * 20.0f) / 20.0f;
            v = v < 0.05f ? 0.05f : v > 0.50f ? 0.50f : v;
            if (fabsf(v - g_dead) > 1e-4f) {
                g_dead = v;
                changed = 1;
            }
        }
        break;
    case QM_RUMBLE: {
        int prev = rumble_mix_strength();
        if (dir == 4) {
            rumble_mix_set_enabled(prev == 0);
        } else {
            int nxt = prev + (dir == 3 ? 10 : -10);
            nxt = nxt < 0 ? 0 : nxt > 150 ? 150 : nxt;
            rumble_mix_set_strength(nxt);
        }
        int cur = rumble_mix_strength();
        if (cur != prev) {
            changed = 1;
            play_ui_tick = 0;
            if (cur > 0)
                rumble_mix_push_legacy(0x4000u, 0x7000u, 90u);
        }
        break;
    }
    default: break;
    }
    if (changed) {
        if (play_ui_tick)
            rumble_mix_ui_tick(1);
        qm_sync_snapshot();
        qm_save_one(sel);
    }
}

static float qm_clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static void qm_draw(int w, int h)
{
    if (w <= 0 || h <= 0)
        return;
    int open, sel, invert_y, rumble_pct, docked_res, lang_rus;
    float cam_speed, move_speed, dead;
    pthread_mutex_lock(&g_qm_lock);
    open = g_qm.open;
    sel = g_qm.sel;
    invert_y = g_qm.invert_y;
    cam_speed = g_qm.cam_speed;
    move_speed = g_qm.move_speed;
    dead = g_qm.dead;
    rumble_pct = g_qm.rumble_pct;
    docked_res = g_qm.docked_res;
    lang_rus = g_qm.lang_rus;
    pthread_mutex_unlock(&g_qm_lock);
    if (!open)
        return;

    int fps = d3d8_fps_overlay();
    int hud_aspect = d3d8_hud_aspect();
    int menu_aspect = d3d8_menu_aspect();
    int rus = game_menu_is_rus();
    static const char *const labels[QM_COUNT][2] = {
        [QM_FPS] = {"Show FPS", "Счётчик кадров"},
        [QM_HUD_ASPECT] = {"HUD 16:9", "HUD 16:9"},
        [QM_MENU_ASPECT] = {"Menu Aspect 4:3", "Меню 4:3"},
        [QM_DOCKED_RES] = {"Docked Res", "Разрешение в доке"},
        [QM_LANG] = {"Language", "Язык"},
        [QM_INVERT_Y] = {"Invert Camera Y", "Инверсия камеры Y"},
        [QM_CAM_SPEED] = {"Camera Speed", "Скорость камеры"},
        [QM_MOVE_SPEED] = {"Move Speed", "Скорость бега"},
        [QM_DEADZONE] = {"Stick Deadzone", "Мёртвая зона"},
        [QM_RUMBLE] = {"Rumble", "Вибрация"},
    };

    float sc = qm_clamp((float)h / 720.0f, 0.65f, 1.55f);
    float pad_x = 28.0f * sc, pad_y = 18.0f * sc;
    float hdr_h = 46.0f * sc, row_h = 35.0f * sc, ftr_h = 40.0f * sc;
    float title_h = 22.5f * sc, text_h = 18.0f * sc, val_h = 16.5f * sc, icon_h = 18.5f * sc;
    float cw = qm_clamp((float)w * 0.50f, 440.0f * sc, 640.0f * sc);
    if (cw > (float)w - 28.0f)
        cw = (float)w - 28.0f;
    float ch = pad_y * 2.0f + hdr_h + QM_COUNT * row_h + ftr_h;
    if (ch > (float)h - 24.0f) {
        float k = ((float)h - 24.0f) / ch;
        pad_x *= k;
        pad_y *= k;
        hdr_h *= k;
        row_h *= k;
        ftr_h *= k;
        title_h *= k;
        text_h *= k;
        val_h *= k;
        icon_h *= k;
        ch = (float)h - 24.0f;
    }
    float cx = ((float)w - cw) * 0.5f, cy = ((float)h - ch) * 0.5f;
    float mid_x = cx + cw * 0.5f;

    // Hogwarts / Prisoner of Azkaban / Marauder's Map palette:
    // deep midnight-indigo (#101320..#181D30), antique gold (#D4AF5A / #E8C97A),
    // Gryffindor crimson active highlight (#7A1E24 / #9E2A2B), warm parchment ivory (#F4EAD5).
    ov_rect(0.0f, 0.0f, (float)w, (float)h, OV_RGBA(8, 10, 18, 148));
    ov_vignette(w, h, 96.0f * sc, OV_RGBA(6, 8, 16, 142), 0, 1.0f);
    ov_wood_panel(cx, cy, cw, ch, 14.0f * sc, 1.0f, OV_RGBA(212, 175, 90, 248), 1);

    const char *title = rus ? "HP3NX \xE2\x80\x94 Быстрое меню" : "HP3NX \xE2\x80\x94 Quick Menu";
    float title_cy = cy + pad_y + hdr_h * 0.44f;
    float title_w = ov_text_width(title_h, title);
    ov_glow(mid_x, title_cy, title_w * 0.65f, hdr_h * 0.55f, OV_RGBA(212, 175, 90, 38));
    ov_text_storybook_centered(mid_x, title_cy, title_h, OV_RGBA(232, 201, 122, 255), 1.0f, title);
    float d_off = title_w * 0.5f + 16.0f * sc;
    if (d_off + 8.0f * sc < cw * 0.5f - pad_x) {
        ov_diamond(mid_x - d_off, title_cy, 4.4f * sc, OV_RGBA(92, 68, 26, 240));
        ov_diamond(mid_x - d_off, title_cy, 2.7f * sc, OV_RGBA(232, 201, 122, 255));
        ov_diamond(mid_x + d_off, title_cy, 4.4f * sc, OV_RGBA(92, 68, 26, 240));
        ov_diamond(mid_x + d_off, title_cy, 2.7f * sc, OV_RGBA(232, 201, 122, 255));
    }
    float div1_y = cy + pad_y + hdr_h - 4.0f * sc;
    ov_rect(cx + pad_x, div1_y, cw - 2.0f * pad_x, 1.5f, OV_RGBA(212, 175, 90, 175));
    ov_rect(cx + pad_x, div1_y + 1.5f, cw - 2.0f * pad_x, 1.0f, OV_RGBA(8, 10, 18, 210));
    ov_diamond(mid_x, div1_y + 0.8f, 3.8f * sc, OV_RGBA(232, 201, 122, 240));

    float y0 = cy + pad_y + hdr_h + 2.0f * sc;
    float pill_h = row_h - 8.0f * sc;
    float min_bool_w = 72.0f * sc;
    float min_num_w = 104.0f * sc;
    for (int i = 0; i < QM_COUNT; i++) {
        float ry = y0 + (float)i * row_h;
        float rcy = ry + row_h * 0.5f;
        int is_sel = (i == sel);
        float row_x = cx + pad_x * 0.58f;
        float row_w = cw - pad_x * 1.16f;
        float row_y = ry + 2.0f * sc;
        float rh = row_h - 4.0f * sc;
        float rr = 7.0f * sc;
        if (is_sel) {
            ov_rrect(row_x, row_y + 1.0f, row_w, rh, rr, OV_RGBA(6, 8, 16, 130));
            ov_rrect(row_x, row_y, row_w, rh, rr, OV_RGBA(122, 30, 36, 224));
            ov_rrect_border(row_x, row_y, row_w, rh, rr, 1.5f, OV_RGBA(232, 201, 122, 244));
            // Gold left accent bar + diamond indicator inside active Gryffindor crimson row
            ov_rrect(row_x + 4.5f * sc, row_y + 5.0f * sc, 3.5f * sc, rh - 10.0f * sc, 1.7f * sc,
                     OV_RGBA(232, 201, 122, 255));
            ov_diamond(row_x + 15.0f * sc, rcy, 3.1f * sc, OV_RGBA(246, 222, 148, 255));
        } else if ((i & 1) == 1) {
            ov_rrect(row_x, ry + 2.5f * sc, row_w, row_h - 5.0f * sc, rr, OV_RGBA(28, 34, 58, 92));
        }
        u32 col_lbl = is_sel ? OV_RGBA(250, 242, 223, 255) : OV_RGBA(244, 234, 213, 235);
        ov_text_storybook(row_x + 23.5f * sc, ov_text_vcenter_y(rcy, text_h), text_h, col_lbl, 1.0f,
                          labels[i][rus]);

        char val[32];
        u32 b_fill = is_sel ? OV_RGBA(92, 23, 29, 236) : OV_RGBA(30, 36, 60, 228);
        u32 b_rim = is_sel ? OV_RGBA(232, 201, 122, 250) : OV_RGBA(196, 160, 80, 205);
        u32 col_val = is_sel ? OV_RGBA(250, 242, 223, 255) : OV_RGBA(244, 234, 213, 248);
        int is_bool = (i == QM_FPS || i == QM_HUD_ASPECT || i == QM_MENU_ASPECT || i == QM_INVERT_Y);
        if (is_bool) {
            int on = i == QM_FPS ? fps : i == QM_HUD_ASPECT ? hud_aspect : i == QM_MENU_ASPECT ? menu_aspect : invert_y;
            snprintf(val, sizeof val, "%s", on ? (rus ? "Вкл" : "On") : (rus ? "Выкл" : "Off"));
            if (on) {
                // Burnished antique gold when selected (on crimson row), Gryffindor crimson when unselected
                b_fill = is_sel ? OV_RGBA(154, 116, 40, 240) : OV_RGBA(140, 35, 42, 232);
                b_rim = is_sel ? OV_RGBA(242, 214, 138, 255) : OV_RGBA(212, 175, 90, 238);
                col_val = OV_RGBA(255, 248, 232, 255);
            } else {
                b_fill = OV_RGBA(22, 27, 44, 228);
                b_rim = is_sel ? OV_RGBA(176, 148, 96, 225) : OV_RGBA(96, 98, 122, 185);
                col_val = OV_RGBA(182, 176, 162, 225);
            }
        } else if (i == QM_DOCKED_RES) {
            int idx = docked_res < 0 || docked_res > 2 ? 2 : docked_res;
            snprintf(val, sizeof val, "< %s >", g_docked_names[idx]);
        } else if (i == QM_LANG) {
            snprintf(val, sizeof val, "< %s >", lang_rus ? "Русский" : "English");
        } else if (i == QM_CAM_SPEED) {
            snprintf(val, sizeof val, "< %.0f >", cam_speed);
        } else if (i == QM_MOVE_SPEED) {
            snprintf(val, sizeof val, "< %.0f >", move_speed);
        } else if (i == QM_DEADZONE) {
            snprintf(val, sizeof val, "< %.0f%% >", dead * 100.0f);
        } else {
            if (rumble_pct <= 0) {
                snprintf(val, sizeof val, "< %s >", rus ? "Выкл" : "Off");
                b_fill = OV_RGBA(22, 27, 44, 228);
                b_rim = is_sel ? OV_RGBA(176, 148, 96, 225) : OV_RGBA(96, 98, 122, 185);
                col_val = OV_RGBA(182, 176, 162, 225);
            } else {
                snprintf(val, sizeof val, "< %d%% >", rumble_pct);
                b_fill = is_sel ? OV_RGBA(154, 116, 40, 240) : OV_RGBA(140, 35, 42, 232);
                b_rim = is_sel ? OV_RGBA(242, 214, 138, 255) : OV_RGBA(212, 175, 90, 238);
                col_val = OV_RGBA(255, 248, 232, 255);
            }
        }
        float vw = ov_text_width(val_h, val);
        float bw = vw + 22.0f * sc;
        float min_bw = is_bool ? min_bool_w : min_num_w;
        if (bw < min_bw)
            bw = min_bw;
        float bx = cx + cw - pad_x - bw;
        ov_pill_badge(bx, rcy - pill_h * 0.5f, bw, pill_h, b_fill, b_rim, 1.0f);
        ov_text_storybook_centered(bx + bw * 0.5f, rcy, val_h, col_val, 1.0f, val);
    }

    float fy = y0 + QM_COUNT * row_h + 2.0f * sc;
    ov_rect(cx + pad_x, fy, cw - 2.0f * pad_x, 1.2f, OV_RGBA(212, 175, 90, 145));
    ov_rect(cx + pad_x, fy + 1.2f, cw - 2.0f * pad_x, 1.0f, OV_RGBA(8, 10, 18, 185));
    float fcy = fy + ftr_h * 0.54f;
    float fth = text_h * 0.80f, fgap = icon_h * 0.34f, fitem = icon_h * 1.05f;
    const char *h_dpad = rus ? "Изменить" : "Adjust";
    const char *h_a = rus ? "Перекл." : "Toggle";
    const char *h_b = rus ? "Закрыть" : "Close";
    float fw = ov_icon_width(icon_h, OV_DPAD) + fgap + ov_text_width(fth, h_dpad) + fitem +
               ov_icon_width(icon_h, OV_A) + fgap + ov_text_width(fth, h_a) + fitem +
               ov_icon_width(icon_h, OV_B) + fgap + ov_text_width(fth, h_b);
    if (fw > cw - 2.0f * pad_x && fw > 1.0f) {
        float k = (cw - 2.0f * pad_x) / fw;
        icon_h *= k;
        fth *= k;
        fgap *= k;
        fitem *= k;
        fw = cw - 2.0f * pad_x;
    }
    float fx = mid_x - fw * 0.5f;
    float fty = ov_text_vcenter_y(fcy, fth);
    u32 col_ftr = OV_RGBA(244, 234, 213, 245);
    fx += ov_icon(fx, fcy - icon_h * 0.5f, icon_h, OV_DPAD) + fgap;
    fx += ov_text_storybook(fx, fty, fth, col_ftr, 1.0f, h_dpad) + fitem;
    fx += ov_icon(fx, fcy - icon_h * 0.5f, icon_h, OV_A) + fgap;
    fx += ov_text_storybook(fx, fty, fth, col_ftr, 1.0f, h_a) + fitem;
    fx += ov_icon(fx, fcy - icon_h * 0.5f, icon_h, OV_B) + fgap;
    ov_text_storybook(fx, fty, fth, col_ftr, 1.0f, h_b);
}

static void stick(float x, float y, int curve, float *ox, float *oy)
{
    float m = sqrtf(x * x + y * y);
    if (m <= g_dead) {
        *ox = *oy = 0.0f;
        return;
    }
    float k = (m - g_dead) / (1.0f - g_dead);
    k = k > 1.0f ? 1.0f : k;
    if (curve)
        k *= k;
    *ox = x / m * k;
    *oy = y / m * k;
}

// SNX_KEYS=<sec>:<VK hex>|@<u>/<v>|%<btn>+/-|~<axis>=<val>,... for automated input tests
static void scripted_keys(void)
{
    static const char *p;
    static int init;
    static u32 t0, held, clicked;
    if (!init) {
        init = 1;
        t0 = SDL_GetTicks();
        p = getenv("SNX_KEYS");
    }
    if (held) {
        key(held, 0);
        held = 0;
    }
    if (clicked && SDL_GetTicks() - clicked >= 300) {
        click_release();
        clicked = 0;
    }
    double at;
    unsigned vk;
    float u, v;
    int n;
    if (!p || sscanf(p, "%lf:%n", &at, &n) != 1 || (double)(SDL_GetTicks() - t0) < at * 1000)
        return;
    p += n;
    if (sscanf(p, "@%f/%f%n", &u, &v, &n) == 2) {
        fprintf(stderr, "[input] scripted touch %.3f %.3f\n", u, v);
        touch(u, v);
        clicked = SDL_GetTicks();
    } else if (*p == '%' || *p == '~') {
        char name[16], op = 0;
        float val = 0;
        if (*p == '%' && sscanf(p + 1, "%15[A-Za-z]%c%n", name, &op, &n) == 2) {
            fprintf(stderr, "[input] scripted pad %s%c\n", name, op);
            pad_button(pad_button_of(name), op == '+');
        } else if (*p == '~' && sscanf(p + 1, "%2s=%f%n", name, &val, &n) == 2) {
            static const char *const ax[4] = {"LX", "LY", "RX", "RY"};
            for (int i = 0; i < 4; i++)
                if (!strcasecmp(name, ax[i]))
                    g_axis[i] = val;
            fprintf(stderr, "[input] scripted stick %s=%.2f\n", name, val);
        } else {
            p = NULL;
            return;
        }
        n++;
    } else if (sscanf(p, "%x%n", &vk, &n) == 1) {
        fprintf(stderr, "[input] scripted key %02x\n", vk);
        key(vk, 1);
        held = vk;
    } else {
        p = NULL;
        return;
    }
    p += n;
    p = *p == ',' ? p + 1 : NULL;
}

static int lstick_discrete_dir(float ax, float ay, int prev)
{
    float axa = fabsf(ax), aya = fabsf(ay);
    float mag = axa > aya ? axa : aya;
    float thr = prev >= 0 ? 0.30f : 0.50f;
    if (mag < thr)
        return -1;
    if (aya >= axa)
        return ay < 0.0f ? 0 : 1;
    return ax < 0.0f ? 2 : 3;
}

static void camera_stick(float x, float y, float dt, float *ox, float *oy)
{
    float m = sqrtf(x * x + y * y);
    if (m <= g_dead) {
        g_cam_boost_t = 0.0f;
        *ox = *oy = 0.0f;
        return;
    }
    float k = (m - g_dead) / (1.0f - g_dead);
    k = k > 1.0f ? 1.0f : k;
    float resp = 0.25f * k + 0.75f * k * k;
    if (m > 0.92f) {
        g_cam_boost_t += dt;
        if (g_cam_boost_t > 0.25f)
            g_cam_boost_t = 0.25f;
    } else {
        g_cam_boost_t = 0.0f;
    }
    float boost = 1.0f + 0.35f * (g_cam_boost_t / 0.25f);
    *ox = x / m * resp * boost;
    *oy = y / m * resp * boost;
}

void input_tick(void)
{
    scripted_keys();
    rumble_mix_tick(rt_ticks_ns());
#ifdef __SWITCH__
    {
        u32 st = hidGetNpadStyleSet(HidNpadIdType_Handheld) | hidGetNpadStyleSet(HidNpadIdType_No1);
        if (g_nx_prev_pad_mask != 0 && st == 0)
            on_pad_disconnected_autopause();
        g_nx_prev_pad_mask = st;
    }
#endif
    static u64 last;
    static float fx, fy;
    u64 now = SDL_GetPerformanceCounter();
    float dt = last ? (float)(now - last) / (float)SDL_GetPerformanceFrequency() : 0.0f;
    last = now;
    if (dt > 0.1f)
        dt = 0.1f;
    click_tick();
    int menu = game_menu_open(NULL);
    if (menu != g_menu) {
        release_all(menu);
        g_menu = menu;
        g_nav_dir = -1;
        g_lstick_dir = -1;
        g_walk_state = 0;
        g_cam_boost_t = 0.0f;
        if (!menu)
            g_joy_frozen = 0;
    }
    for (int i = 0; i < 2; i++) {
        int on = g_axis[SDL_CONTROLLER_AXIS_TRIGGERLEFT + i] > (g_trig[i] ? 0.3f : 0.5f);
        if (on != g_trig[i])
            pad_button(PB_ZL + i, g_trig[i] = on);
    }
    float raw_lx = g_axis[SDL_CONTROLLER_AXIS_LEFTX], raw_ly = g_axis[SDL_CONTROLLER_AXIS_LEFTY];
    float raw_rx = g_axis[SDL_CONTROLLER_AXIS_RIGHTX], raw_ry = g_axis[SDL_CONTROLLER_AXIS_RIGHTY];
    if (qm_is_open()) {
        static const float zero[6];
        dinput8_joy(zero, g_menu ? (g_joy_frozen & 0xFFF) : 0, -1);
        if (g_qm_dir >= 0 && (s32)(SDL_GetTicks() - g_qm_next) >= 0) {
            g_qm_next = SDL_GetTicks() + 120;
            qm_adjust(g_qm_dir);
        }
        int ldir = lstick_discrete_dir(raw_lx, raw_ly, g_lstick_dir);
        if (ldir != g_lstick_dir) {
            g_lstick_dir = ldir;
            if (ldir >= 0) {
                g_lstick_next = SDL_GetTicks() + 350;
                qm_adjust(ldir);
            }
        } else if (ldir >= 0 && (s32)(SDL_GetTicks() - g_lstick_next) >= 0) {
            g_lstick_next = SDL_GetTicks() + 120;
            qm_adjust(ldir);
        }
        return;
    }
    float lx, ly, rx, ry;
    stick(raw_lx, raw_ly, 0, &lx, &ly);
    if (!g_menu) {
        camera_stick(raw_rx, raw_ry, dt, &rx, &ry);
        // Analog walk/run hysteresis via Joy7 (Walking = Button bRun)
        float lm = sqrtf(lx * lx + ly * ly);
        if (g_analog_walk && g_layer_btn == PB_ZL && g_map[0][PB_ZL] == 0) {
            if (lm <= 0.0f)
                g_walk_state = 0;
            else if (g_walk_state) {
                if (lm > 0.58f)
                    g_walk_state = 0;
            } else if (lm < 0.48f) {
                g_walk_state = 1;
            }
        } else {
            g_walk_state = 0;
        }
        static const int pov_of[16] = {-1, 0, 18000, -1, 27000, 31500, 22500, 27000,
                                       9000, 4500, 13500, 9000, -1, 0, 18000, -1};
        float ax[6] = {lx * g_move_speed, ly * g_move_speed, 0, 0, rx * g_cam_speed,
                       (g_invert_y ? -ry : ry) * g_cam_speed};
        u32 joy_btns = (g_joy_buttons & 0xFFFu) | (g_walk_state ? (1u << 6) : 0u);
        dinput8_joy(ax, joy_btns, pov_of[g_joy_buttons >> 16 & 15]);
        return;
    }
    stick(raw_rx, raw_ry, 1, &rx, &ry);
    static const float zero[6];
    dinput8_joy(zero, g_joy_frozen & 0xFFF, -1);
    float gx, gy;
    if (game_menu_cursor_moved(&gx, &gy))
        sync_cursor(gx, gy);
    if (g_nav_dir >= 0 && (s32)(SDL_GetTicks() - g_nav_next) >= 0) {
        g_nav_next = SDL_GetTicks() + 120;
        nav(g_nav_dir, 1);
    }
    int ldir = lstick_discrete_dir(raw_lx, raw_ly, g_lstick_dir);
    if (ldir != g_lstick_dir) {
        if (g_lstick_dir >= 0)
            nav(g_lstick_dir, 0);
        g_lstick_dir = ldir;
        if (ldir >= 0) {
            g_lstick_next = SDL_GetTicks() + 400;
            nav(ldir, 1);
        }
    } else if (ldir >= 0 && (s32)(SDL_GetTicks() - g_lstick_next) >= 0) {
        g_lstick_next = SDL_GetTicks() + 120;
        nav(ldir, 1);
    }
    if (rx == 0.0f && ry == 0.0f)
        return;
    game_menu_cursor(1);
    fx += rx * 1200.0f * dt;
    fy += ry * 1200.0f * dt;
    int dx = (int)fx, dy = (int)fy;
    fx -= (float)dx;
    fy -= (float)dy;
    g_cu += rx * 0.7f * dt;
    g_cv += ry * 0.9f * dt;
    g_cu = g_cu < 0.0f ? 0.0f : g_cu > 1.0f ? 1.0f : g_cu;
    g_cv = g_cv < 0.0f ? 0.0f : g_cv > 1.0f ? 1.0f : g_cv;
    if (dx || dy)
        dinput8_mouse_move(dx, dy, 0);
    u32 hwnd = user32_focus();
    if (hwnd)
        user32_post(hwnd, WM_MOUSEMOVE, g_buttons, cursor_lparam());
}

void input_event(const void *p)
{
    const SDL_Event *e = p;
    u32 hwnd = user32_focus();
    switch (e->type) {
    case SDL_QUIT:
        if (hwnd)
            user32_post(hwnd, WM_CLOSE, 0, 0);
        else
            exit(0);
        break;
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        u32 vk = vk_of(e->key.keysym.scancode);
        if (!vk || !hwnd)
            break;
        int down = e->type == SDL_KEYDOWN, alt = (e->key.keysym.mod & KMOD_ALT) != 0;
        user32_set_key(vk, down);
        u32 lp = 1u | (e->key.repeat ? 1u << 30 : 0) | (down ? 0 : 3u << 30);
        user32_post(hwnd, alt ? (down ? WM_SYSKEYDOWN : WM_SYSKEYUP) : (down ? WM_KEYDOWN : WM_KEYUP), vk, lp);
        break;
    }
    case SDL_TEXTINPUT:
        if (!hwnd)
            break;
        for (const u8 *s = (const u8 *)e->text.text; *s;) {
            u32 cp = 0;
            if (*s < 0x80u) {
                cp = *s++;
            } else if ((*s & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
                cp = ((u32)(s[0] & 0x1Fu) << 6) | (u32)(s[1] & 0x3Fu);
                s += 2;
                if (cp < 0x80u)
                    cp = 0;
            } else if ((*s & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
                cp = ((u32)(s[0] & 0x0Fu) << 12) | ((u32)(s[1] & 0x3Fu) << 6) | (u32)(s[2] & 0x3Fu);
                s += 3;
                if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))
                    cp = 0;
            } else if ((*s & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u &&
                       (s[3] & 0xC0u) == 0x80u) {
                s += 4;
            } else {
                s++;
            }
            if (cp > 0 && cp <= 0xFFFFu)
                user32_post(hwnd, WM_CHAR, cp, 1);
        }
        break;
    case SDL_FINGERDOWN:
    case SDL_FINGERUP:
    case SDL_FINGERMOTION:
        if (!g_menu || qm_is_open())
            break;
        if (e->type == SDL_FINGERDOWN)
            touch(e->tfinger.x, e->tfinger.y);
        else if (e->type == SDL_FINGERUP)
            click_release();
        else {
            int x, y;
            if (d3d8_window_to_target(e->tfinger.x, e->tfinger.y, &x, &y)) {
                sync_cursor((float)x, (float)y);
                game_menu_point((float)x, (float)y);
            }
        }
        break;
    case SDL_MOUSEMOTION:
        if (e->motion.which == SDL_TOUCH_MOUSEID)
            break;
        dinput8_mouse_move(e->motion.xrel, e->motion.yrel, 0);
        if (hwnd)
            user32_post(hwnd, WM_MOUSEMOVE, g_buttons, mouse_lparam(e->motion.x, e->motion.y));
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        if (e->button.which == SDL_TOUCH_MOUSEID)
            break;
        int b = e->button.button;
        int idx = b == SDL_BUTTON_LEFT ? 0 : b == SDL_BUTTON_RIGHT ? 1 : b == SDL_BUTTON_MIDDLE ? 2 : -1;
        if (idx >= 0)
            mouse_button(idx, e->type == SDL_MOUSEBUTTONDOWN, mouse_lparam(e->button.x, e->button.y));
        break;
    }
    case SDL_MOUSEWHEEL:
        wheel(e->wheel.y);
        break;
    case SDL_CONTROLLERDEVICEADDED:
        on_pad_added(e->cdevice.which);
        break;
    case SDL_CONTROLLERDEVICEREMOVED:
        on_pad_removed(e->cdevice.which);
        break;
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP:
        pad_button(by_label(e->cbutton.button), e->type == SDL_CONTROLLERBUTTONDOWN);
        break;
    case SDL_CONTROLLERAXISMOTION:
        if (e->caxis.axis < SDL_CONTROLLER_AXIS_MAX)
            g_axis[e->caxis.axis] = (float)e->caxis.value / 32767.0f;
        break;
    default:
        break;
    }
}
