// Port configuration overrides on top of HP3's System/hppoa.ini and System/User.ini (see config.h).
#include "host/boot/config.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "runtime/abi.h"
#include "runtime/game/menu.h"
#include "runtime/hle/vfs.h"

static int g_cfg_headless;
#ifdef SNX_VARIANT_RUS
static char g_cfg_lang[8] = "rus";
#else
static char g_cfg_lang[8] = "eng";
#endif

void boot_config_set_headless(int headless) { g_cfg_headless = headless ? 1 : 0; }

int boot_config_set_language(const char *lang)
{
    if (!lang || !*lang)
        return 0;
    if (!strcasecmp(lang, "eng") || !strcasecmp(lang, "en") || !strcasecmp(lang, "int")) {
        strcpy(g_cfg_lang, "eng");
        return 1;
    }
    if (!strcasecmp(lang, "rus") || !strcasecmp(lang, "ru")) {
        strcpy(g_cfg_lang, "rus");
        return 1;
    }
    return 0;
}

const char *boot_config_language(void) { return g_cfg_lang; }

static char *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *p = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        p = NULL;
    }
    fclose(f);
    if (p) {
        p[n] = 0;
        *len = (size_t)n;
    }
    return p;
}

// Atomic write via <path>.tmp + rename() to protect hppoa.ini / User.ini / HP3.ini on power loss.
static int write_all(const char *path, const char *a, size_t na, const char *b, size_t nb, const char *c, size_t nc)
{
    char tmp[1200];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof tmp)
        return -1;
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return -1;
    int ok = (!na || fwrite(a, 1, na, f) == na) && (!nb || fwrite(b, 1, nb, f) == nb) &&
             (!nc || fwrite(c, 1, nc, f) == nc) && fflush(f) == 0;
#ifndef __SWITCH__
    if (ok)
        (void)fsync(fileno(f));
#endif
    if (fclose(f) != 0 || !ok) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
#ifdef __SWITCH__
        // On Switch fsdev (sdmc:), rename() returns EEXIST if destination exists
        if (errno == EEXIST && remove(path) == 0 && rename(tmp, path) == 0)
            return 1;
#endif
        remove(tmp);
        return -1;
    }
    return 1;
}

// Line length without CR/LF; *next is offset of the next line.
static size_t line_at(const char *s, size_t len, size_t at, size_t *next)
{
    size_t e = at;
    while (e < len && s[e] != '\n')
        e++;
    *next = e < len ? e + 1 : len;
    return (e > at && s[e - 1] == '\r') ? e - 1 - at : e - at;
}

int boot_ini_set(const char *path, const char *section, const char *key, const char *value)
{
    size_t len = 0;
    char *s = read_all(path, &len);
    if (!s)
        return -1;
    const char *nl = strstr(s, "\r\n") || !len ? "\r\n" : "\n";
    size_t klen = strlen(key), slen = strlen(section);
    size_t at = 0, next, sec_end = (size_t)-1;
    int in_sec = 0;
    char buf[512];
    for (; at < len; at = next) {
        size_t n = line_at(s, len, at, &next);
        const char *l = s + at;
        if (n && l[0] == '[') {
            if (in_sec)
                break;
            in_sec = n >= slen + 2 && l[slen + 1] == ']' && !strncasecmp(l + 1, section, slen);
            if (in_sec)
                sec_end = next;
            continue;
        }
        if (!in_sec)
            continue;
        if (n)
            sec_end = next;
        if (n > klen && l[klen] == '=' && !strncasecmp(l, key, klen)) {
            size_t vlen = n - klen - 1;
            if (vlen == strlen(value) && !memcmp(l + klen + 1, value, vlen)) {
                free(s);
                return 0;
            }
            int m = snprintf(buf, sizeof buf, "%.*s=%s", (int)klen, l, value);
            int r = write_all(path, s, at, buf, (size_t)m, s + at + n, len - at - n);
            free(s);
            return r;
        }
    }
    int m, r;
    if (sec_end != (size_t)-1) {
        m = snprintf(buf, sizeof buf, "%s=%s%s", key, value, nl);
        if (sec_end == len && len && s[len - 1] != '\n')
            m = snprintf(buf, sizeof buf, "%s%s=%s%s", nl, key, value, nl);
        r = write_all(path, s, sec_end, buf, (size_t)m, s + sec_end, len - sec_end);
    } else {
        m = snprintf(buf, sizeof buf, "%s[%s]%s%s=%s%s", len && s[len - 1] != '\n' ? nl : "", section, nl, key,
                     value, nl);
        r = write_all(path, s, len, buf, (size_t)m, "", 0);
    }
    free(s);
    return r;
}

int boot_ini_get(const char *path, const char *section, const char *key, char *out, size_t cap)
{
    size_t len = 0, slen = strlen(section), klen = strlen(key);
    char *s = read_all(path, &len);
    if (!s)
        return 0;
    int in_sec = 0, found = 0;
    for (size_t at = 0, next; at < len && !found; at = next) {
        size_t n = line_at(s, len, at, &next);
        const char *l = s + at;
        if (n && l[0] == '[')
            in_sec = n >= slen + 2 && l[slen + 1] == ']' && !strncasecmp(l + 1, section, slen);
        else if (in_sec && n > klen && l[klen] == '=' && !strncasecmp(l, key, klen)) {
            snprintf(out, cap, "%.*s", (int)(n - klen - 1), l + klen + 1);
            found = 1;
        }
    }
    free(s);
    return found;
}

static void set(const char *path, const char *section, const char *key, const char *value)
{
    int r = boot_ini_set(path, section, key, value);
    const char *name = strrchr(path, '/');
    if (r > 0)
        fprintf(stderr, "[config] %s: [%s] %s=%s\n", name ? name + 1 : path, section, key, value);
    else if (r < 0)
        fprintf(stderr, "[config] cannot update %s\n", path);
}

static void copy_if_missing(const char *dst, const char *src_rel)
{
    char src[1100];
    FILE *f = fopen(dst, "rb");
    if (f) {
        fclose(f);
        return;
    }
    if (!vfs_find(src_rel, src, sizeof src))
        return;
    size_t len = 0;
    char *s = read_all(src, &len);
    if (!s || write_all(dst, s, len, "", 0, "", 0) < 0)
        fprintf(stderr, "[config] cannot create %s\n", dst);
    free(s);
}

// Switch/SDL2 controller mapped as DirectInput joystick (runtime/hle/dinput8.c, host/boot/input.c):
// A B X Y L R ZL ZR Minus Plus LStick RStick -> Joy1..Joy12; D-Pad -> Joy13..Joy16;
// Left Stick -> JoyX/JoyY; Right Stick -> JoyU/JoyV.
// Bindings match HP3's defuser.ini / HGame.u exec commands (incl. ShowMap, WingFlap/bWingFlap,
// EndCOMCPopup, and EndCreaturePossess for Buckbeak flight & Draconifors/Lapifors possession).
// Joy10 (Plus) is intentionally left unbound here: Plus is routed exclusively through HP3.ini
// (Plus=Escape -> Escape=ShowMenu) so pause never double-triggers via both VK_ESCAPE and Joy10.
static const char *const g_joy_bindings[][2] = {
    {"Joy1", "Fire"},                                           // A — cast spell / wand / dig-eat
    {"Joy2", "Jump | EndCOMCPopup | WingFlap | bWingFlap"},     // B — jump / Buckbeak flap / dismiss popup
    {"Joy3", "Use | BypassCutscene | EndCreaturePossess"},      // X — interact / exit creature possession
    {"Joy4", "ShowMap"},                                        // Y — Marauder's Map
    {"Joy5", "CenterView"},                                     // L — center camera behind hero
    {"Joy6", "Zoom"},                                           // R — zoom view
    {"Joy7", "Walking"},                                        // ZL — analog walk signal (Button bRun)
    {"Joy8", "Fire"},                                           // ZR — secondary cast trigger
    {"Joy9", "BypassCutscene | StopMoviePlayback | ShowMap"},   // Minus — skip cutscene/movie
    {"Joy12", "CenterView"},                                    // RStick — center camera
    {"Joy13", "Axis aArrowUp SpeedBase=0.7"},                   // D-Pad up
    {"Joy14", "Axis aArrowRight SpeedBase=0.9 Invert=1"},       // D-Pad right
    {"Joy15", "Axis aArrowUp SpeedBase=0.7 Invert=-1"},         // D-Pad down
    {"Joy16", "Axis aArrowRight SpeedBase=0.9 Invert=-1"},      // D-Pad left
    {"JoyX", "Axis aStrafe"},
    {"JoyY", "Axis aBaseY Invert=-1"},
    {"JoyU", "Axis aMouseX"},
    {"JoyV", "Axis aMouseY Invert=-1"},
};

// Core HP3 actions from defuser.ini checked for accidental erasure by in-game keybind menus.
static const char *const g_game_actions[] = {
    "MoveForward", "MoveBackward", "StrafeLeft", "StrafeRight", "TurnLeft", "TurnRight",
    "Jump",        "Fire",         "ShowMap",    "BypassCutscene", "WingFlap",
};

static int has_ci(const char *s, const char *sub)
{
    for (size_t n = strlen(sub); *s; s++)
        if (!strncasecmp(s, sub, n))
            return 1;
    return 0;
}

static void ini_each(const char *path, const char *section, int (*cb)(const char *k, const char *v, void *ctx),
                     void *ctx)
{
    size_t len = 0, slen = strlen(section);
    char *s = read_all(path, &len), k[128], v[512];
    int in_sec = 0;
    for (size_t at = 0, next; s && at < len; at = next) {
        size_t n = line_at(s, len, at, &next);
        const char *l = s + at, *eq = memchr(l, '=', n);
        if (n && l[0] == '[')
            in_sec = n >= slen + 2 && l[slen + 1] == ']' && !strncasecmp(l + 1, section, slen);
        else if (in_sec && eq && eq > l && (size_t)(eq - l) < sizeof k && strncasecmp(l, "Aliases[", 8)) {
            snprintf(k, sizeof k, "%.*s", (int)(eq - l), l);
            snprintf(v, sizeof v, "%.*s", (int)(n - (size_t)(eq - l) - 1), eq + 1);
            if (!cb(k, v, ctx))
                break;
        }
    }
    free(s);
}

typedef struct {
    const char *user, *def;
    int lost;
} repair_ctx;

static int lost_action(const char *k, const char *v, void *ctx)
{
    repair_ctx *r = ctx;
    char cur[512] = "";
    for (size_t i = 0; i < sizeof g_game_actions / sizeof g_game_actions[0]; i++)
        if (has_ci(v, g_game_actions[i]) &&
            !(boot_ini_get(r->user, "Engine.Input", k, cur, sizeof cur) && has_ci(cur, g_game_actions[i]))) {
            fprintf(stderr, "[config] User.ini: %s lost %s (now \"%s\")\n", k, g_game_actions[i], cur);
            r->lost = 1;
            return 0;
        }
    return 1;
}

static int restore_key(const char *k, const char *v, void *ctx)
{
    repair_ctx *r = ctx;
    char first[512];
    if (boot_ini_get(r->def, "Engine.Input", k, first, sizeof first) && !strcmp(first, v))
        set(r->user, "Engine.Input", k, v);
    return 1;
}

static void repair_bindings(const char *user)
{
    char def[1100];
    repair_ctx r = {user, def, 0};
    if (!vfs_find("System/defuser.ini", def, sizeof def))
        return;
    ini_each(def, "Engine.Input", lost_action, &r);
    if (r.lost) {
        fprintf(stderr, "[config] User.ini: key bindings damaged, restoring defuser.ini\n");
        ini_each(def, "Engine.Input", restore_key, &r);
    }
}

// Localized text packages shipped in both retail UTF-16LE (*.ENG / *.int) and CP1251 (*.RUS).
static const char *const g_loc_stems[] = {"BumpDialog", "HpDialog", "HpMenu", "SaveTips"};

static int files_equal(const char *a, const char *b)
{
    size_t na = 0, nb = 0;
    char *sa = read_all(a, &na), *sb = read_all(b, &nb);
    int eq = sa && sb && na == nb && (!na || !memcmp(sa, sb, na));
    free(sa);
    free(sb);
    return eq;
}

static int overlay_copy_if_diff(const char *src, const char *dst)
{
    size_t slen = 0, dlen = 0;
    char *s = read_all(src, &slen);
    if (!s)
        return -1;
    char *d = read_all(dst, &dlen);
    int same = d && dlen == slen && (!slen || !memcmp(d, s, slen));
    int r = 0;
    if (!same)
        r = write_all(dst, s, slen, "", 0, "", 0);
    free(d);
    free(s);
    return r;
}

void boot_config_apply_language(const char *lang)
{
    if (lang && *lang)
        boot_config_set_language(lang);
    int rus = !strcmp(g_cfg_lang, "rus");
    int dirty = 0;

    for (size_t i = 0; i < sizeof g_loc_stems / sizeof g_loc_stems[0]; i++) {
        const char *stem = g_loc_stems[i];
        char rel_int[64], rel_rus[64], rel_eng[64];
        char src[1100], game_int[1100], dst[1100];
        snprintf(rel_int, sizeof rel_int, "System/%s.int", stem);
        snprintf(rel_rus, sizeof rel_rus, "System/%s.RUS", stem);
        snprintf(rel_eng, sizeof rel_eng, "System/%s.ENG", stem);

        if (rus) {
            if (!vfs_find_game(rel_rus, src, sizeof src))
                continue;
            if (!vfs_for_write(rel_int, dst, sizeof dst, 0))
                continue;
            int r = overlay_copy_if_diff(src, dst);
            if (r > 0) {
                fprintf(stderr, "[config] %s.int <- %s.RUS (Russian overlay)\n", stem, stem);
                dirty = 1;
            } else if (r < 0) {
                fprintf(stderr, "[config] cannot write %s\n", dst);
            }
        } else {
            int has_eng = vfs_find_game(rel_eng, src, sizeof src);
            int has_game_int = vfs_find_game(rel_int, game_int, sizeof game_int);
            if (!has_eng && !has_game_int)
                continue;
            if (!vfs_for_write(rel_int, dst, sizeof dst, 0))
                continue;
            if (has_eng && (!has_game_int || !files_equal(src, game_int))) {
                // game/system/<stem>.int is missing or overwritten (e.g. Russian on Windows): overlay *.ENG
                int r = overlay_copy_if_diff(src, dst);
                if (r > 0) {
                    fprintf(stderr, "[config] %s.int <- %s.ENG (English overlay)\n", stem, stem);
                    dirty = 1;
                } else if (r < 0) {
                    fprintf(stderr, "[config] cannot write %s\n", dst);
                }
            } else {
                // game/system/<stem>.int is untouched retail English: remove any user overlay copy
                if (remove(dst) == 0) {
                    fprintf(stderr, "[config] %s.int: restored English (removed overlay)\n", stem);
                    dirty = 1;
                }
            }
        }
    }

    // Port overlay/Quick Menu/menu.c language flag (hppoa.ini [Engine.Engine] Language stays "int")
    game_menu_set_language(rus ? "rus" : "int");
    if (dirty)
        vfs_changed();
}

void boot_config_apply(int res_w, int res_h)
{
    char ini[1100];
    // hppoa.exe sets GPackage = "hppoa" -> System/hppoa.ini (copied from Default.ini on first launch)
    vfs_for_write("System/hppoa.ini", ini, sizeof ini, 1);
    FILE *f = fopen(ini, "rb");
    if (f)
        fclose(f);
    else
        copy_if_missing(ini, "System/Default.ini");

    set(ini, "Engine.Engine", "RenderDevice",
        g_cfg_headless ? "Engine.NullRenderDevice" : "D3DDrv.D3DRenderDevice");
    set(ini, "Engine.Engine", "AudioDevice", "ALAudio.ALAudioSubsystem");
    // Always keep UE2 Language=int so Core.int/Engine.int/Cutscenes/*.int stay valid; Russian overlays *.int
    set(ini, "Engine.Engine", "Language", "int");

    // ReduceMouseLag locks the backbuffer every frame -> ~27% CPU/GPU stall under GL HLE
    set(ini, "D3DDrv.D3DRenderDevice", "ReduceMouseLag", "False");

    if (res_w > 0 && res_h > 0) {
        char w[16], h[16];
        snprintf(w, sizeof w, "%d", res_w);
        snprintf(h, sizeof h, "%d", res_h);
        set(ini, "WinDrv.WindowsClient", "FullscreenViewportX", w);
        set(ini, "WinDrv.WindowsClient", "FullscreenViewportY", h);
        set(ini, "WinDrv.WindowsClient", "StartupFullscreen", "True");
    }
    set(ini, "WinDrv.WindowsClient", "UseJoystick", "True");

    // System/User.ini: copy from defuser.ini (case-insensitive VFS) and populate empty Joy* slots
    char user[1100], cur[256];
    vfs_for_write("System/User.ini", user, sizeof user, 1);
    copy_if_missing(user, "System/defuser.ini");
    repair_bindings(user);
    for (size_t i = 0; i < sizeof g_joy_bindings / sizeof g_joy_bindings[0]; i++) {
        const char *k = g_joy_bindings[i][0];
        if (!boot_ini_get(user, "Engine.Input", k, cur, sizeof cur) || !cur[strspn(cur, " \t")])
            set(user, "Engine.Input", k, g_joy_bindings[i][1]);
    }
    // Clear legacy Joy10=ShowMenu so Plus routes exclusively through HP3.ini (Plus=Escape -> Escape=ShowMenu)
    if (boot_ini_get(user, "Engine.Input", "Joy10", cur, sizeof cur) && !strcasecmp(cur, "ShowMenu"))
        set(user, "Engine.Input", "Joy10", "");
    // Disable UE2 mouse smoothing/acceleration for clean right-stick camera response
    set(user, "Engine.PlayerInput", "MouseSmoothingMode", "0");
    set(user, "Engine.PlayerInput", "MouseAccelThreshold", "0.0");

    boot_config_apply_language(g_cfg_lang);
    vfs_changed();
}
