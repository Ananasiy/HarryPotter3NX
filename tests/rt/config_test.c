// Synthetic test for HP3NX INI parser/writer and boot_config_apply (host/boot/config.c).
// Usage: config_test <tmp_dir>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "host/boot/config.h"
#include "runtime/abi.h"
#include "runtime/game/menu.h"
#include "runtime/hle/vfs.h"

static int g_fails;

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            if (g_fails++ < 32) {                                                                                    \
                printf("FAIL (%s:%d): ", __FILE__, __LINE__);                                                        \
                printf(__VA_ARGS__);                                                                                 \
                printf("\n");                                                                                        \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)

static void write_str(const char *path, const char *s)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL, "create %s", path);
    if (f) {
        size_t n = strlen(s);
        CHECK(fwrite(s, 1, n, f) == n, "write %s", path);
        fclose(f);
    }
}

static char *read_str(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (buf) {
        size_t got = fread(buf, 1, (size_t)n, f);
        buf[got] = 0;
    }
    fclose(f);
    return buf;
}

static void test_missing_file(const char *dir)
{
    char path[1100], val[64];
    snprintf(path, sizeof path, "%s/no_such.ini", dir);
    remove(path);
    CHECK(boot_ini_get(path, "Sec", "Key", val, sizeof val) == 0, "get missing file");
    CHECK(boot_ini_set(path, "Sec", "Key", "1") == -1, "set missing file");
}

static void test_crlf_and_no_rewrite(const char *dir)
{
    char path[1100], val[64];
    snprintf(path, sizeof path, "%s/crlf.ini", dir);
    const char *orig =
        "[Alpha]\r\n"
        "FirstKey=One\r\n"
        "FirstKey2=Two\r\n"
        "\r\n"
        "[Beta]\r\n"
        "Flag=True\r\n";
    write_str(path, orig);

    CHECK(boot_ini_get(path, "alpha", "firstkey", val, sizeof val) == 1 && strcmp(val, "One") == 0,
          "get alpha/firstkey: \"%s\"", val);
    CHECK(boot_ini_get(path, "ALPHA", "FIRSTKEY2", val, sizeof val) == 1 && strcmp(val, "Two") == 0,
          "get ALPHA/FIRSTKEY2: \"%s\"", val);
    CHECK(boot_ini_get(path, "Alpha", "First", val, sizeof val) == 0, "prefix must not match");
    CHECK(boot_ini_get(path, "Alpha", "Flag", val, sizeof val) == 0, "key from wrong section");
    CHECK(boot_ini_get(path, "beta", "flag", val, sizeof val) == 1 && strcmp(val, "True") == 0, "get beta/flag");

    struct stat st0, st1;
    CHECK(stat(path, &st0) == 0, "stat before set");
    CHECK(boot_ini_set(path, "ALPHA", "firstkey", "One") == 0, "noop set must return 0");
    CHECK(stat(path, &st1) == 0 && st0.st_ino == st1.st_ino && st0.st_size == st1.st_size,
          "file rewritten on unchanged value");
    char *raw = read_str(path);
    CHECK(raw && strcmp(raw, orig) == 0, "content changed after noop set");
    free(raw);

    CHECK(boot_ini_set(path, "alpha", "firstkey", "Updated") == 1, "update FirstKey");
    raw = read_str(path);
    CHECK(raw && strstr(raw, "FirstKey=Updated\r\n") != NULL && strstr(raw, "FirstKey2=Two\r\n") != NULL,
          "after update: %s", raw ? raw : "(null)");
    free(raw);

    CHECK(boot_ini_set(path, "Alpha", "AddedKey", "123") == 1, "add AddedKey to [Alpha]");
    CHECK(boot_ini_get(path, "Alpha", "AddedKey", val, sizeof val) == 1 && strcmp(val, "123") == 0, "get AddedKey");
    CHECK(boot_ini_get(path, "Beta", "AddedKey", val, sizeof val) == 0, "AddedKey leaked into [Beta]");
    raw = read_str(path);
    CHECK(raw && strstr(raw, "FirstKey2=Two\r\nAddedKey=123\r\n\r\n[Beta]\r\n") != NULL,
          "insert pos in [Alpha] with CRLF: %s", raw ? raw : "(null)");
    free(raw);

    CHECK(boot_ini_set(path, "Gamma", "Mode", "Fast") == 1, "add new [Gamma]");
    CHECK(boot_ini_get(path, "gamma", "mode", val, sizeof val) == 1 && strcmp(val, "Fast") == 0, "get [Gamma]");
    raw = read_str(path);
    CHECK(raw && strstr(raw, "[Gamma]\r\nMode=Fast\r\n") != NULL, "new section CRLF: %s", raw ? raw : "(null)");
    free(raw);
}

static void test_lf_and_no_trailing_newline(const char *dir)
{
    char path[1100], val[64];
    snprintf(path, sizeof path, "%s/lf.ini", dir);
    write_str(path, "[Main]\nA=1");

    CHECK(boot_ini_set(path, "main", "B", "2") == 1, "add B to LF file without trailing newline");
    char *raw = read_str(path);
    CHECK(raw && strchr(raw, '\r') == NULL && strcmp(raw, "[Main]\nA=1\nB=2\n") == 0,
          "LF after insert B: \"%s\"", raw ? raw : "(null)");
    free(raw);

    write_str(path, "[Main]\nA=1");
    CHECK(boot_ini_set(path, "Next", "C", "3") == 1, "add [Next] to LF file without trailing newline");
    raw = read_str(path);
    CHECK(raw && strchr(raw, '\r') == NULL && strcmp(raw, "[Main]\nA=1\n[Next]\nC=3\n") == 0,
          "LF after new section: \"%s\"", raw ? raw : "(null)");
    free(raw);

    CHECK(boot_ini_get(path, "Main", "A", val, sizeof val) == 1 && strcmp(val, "1") == 0, "get A");
    CHECK(boot_ini_get(path, "Next", "C", val, sizeof val) == 1 && strcmp(val, "3") == 0, "get C");
}

static void test_empty_special_and_truncation(const char *dir)
{
    char path[1100], val[64];
    snprintf(path, sizeof path, "%s/empty.ini", dir);
    write_str(path, "");

    CHECK(boot_ini_get(path, "Sec", "K", val, sizeof val) == 0, "get empty file");
    CHECK(boot_ini_set(path, "Sec", "EmptyVal", "") == 1, "set empty value");
    CHECK(boot_ini_get(path, "Sec", "EmptyVal", val, sizeof val) == 1 && strcmp(val, "") == 0, "get empty value");
    CHECK(boot_ini_set(path, "Sec", "EmptyVal", "") == 0, "repeat empty value -> 0");

    CHECK(boot_ini_set(path, "Sec", "Expr", "Axis aBaseY Invert=-1") == 1, "set value with '='");
    CHECK(boot_ini_get(path, "Sec", "Expr", val, sizeof val) == 1 && strcmp(val, "Axis aBaseY Invert=-1") == 0,
          "get value with '=': \"%s\"", val);

    char small[5];
    memset(small, 0x5A, sizeof small);
    CHECK(boot_ini_get(path, "Sec", "Expr", small, sizeof small) == 1 && strcmp(small, "Axis") == 0,
          "truncation cap=5: \"%s\"", small);
}

static void test_hp3_config_apply(const char *dir)
{
    char gdir[1100], udir[1100], gsys[1200], usys[1200], p[1300];
    snprintf(gdir, sizeof gdir, "%s/game", dir);
    snprintf(udir, sizeof udir, "%s/user", dir);
    snprintf(gsys, sizeof gsys, "%s/system", gdir);  // lowercase like extracted HP3 game/system
    snprintf(usys, sizeof usys, "%s/System", udir);
    mkdir(gdir, 0755);
    mkdir(gsys, 0755);
    mkdir(udir, 0755);
    mkdir(usys, 0755);

    snprintf(p, sizeof p, "%s/Default.ini", gsys);
    write_str(p, "[Engine.Engine]\r\nLanguage=int\r\nRenderDevice=PixoDrv.PixoRenderDevice\r\n"
                 "[D3DDrv.D3DRenderDevice]\r\nReduceMouseLag=True\r\n"
                 "[WinDrv.WindowsClient]\r\nUseJoystick=False\r\n");
    snprintf(p, sizeof p, "%s/defuser.ini", gsys);
    write_str(p, "[Engine.Input]\r\nW=MoveForward\r\nS=MoveBackward\r\nA=StrafeLeft\r\nD=StrafeRight\r\n"
                 "Space=Jump | EndCOMCPopup | WingFlap | bWingFlap\r\nLeftMouse=Fire\r\nTab=ShowMap\r\n"
                 "Escape=ShowMenu\r\nEnter=Use | BypassCutscene | EndCreaturePossess\r\n"
                 "Joy1=\r\nJoy2=\r\nJoy4=\r\nJoy7=\r\nJoy10=\r\nJoyU=\r\n");

    snprintf(p, sizeof p, "%s/User.ini", usys);
    remove(p);
    snprintf(p, sizeof p, "%s/hppoa.ini", usys);
    remove(p);

    vfs_init(gdir, udir, "C:\\HP3");
    boot_config_set_headless(0);
    boot_config_apply(1280, 720);

    char val[256] = "";
    snprintf(p, sizeof p, "%s/hppoa.ini", usys);
    CHECK(boot_ini_get(p, "Engine.Engine", "RenderDevice", val, sizeof val) == 1 &&
              strcmp(val, "D3DDrv.D3DRenderDevice") == 0,
          "RenderDevice=\"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.Engine", "AudioDevice", val, sizeof val) == 1 &&
              strcmp(val, "ALAudio.ALAudioSubsystem") == 0,
          "AudioDevice=\"%s\"", val);
    CHECK(boot_ini_get(p, "D3DDrv.D3DRenderDevice", "ReduceMouseLag", val, sizeof val) == 1 &&
              strcmp(val, "False") == 0,
          "ReduceMouseLag=\"%s\"", val);
    CHECK(boot_ini_get(p, "WinDrv.WindowsClient", "FullscreenViewportX", val, sizeof val) == 1 &&
              strcmp(val, "1280") == 0,
          "FullscreenViewportX=\"%s\"", val);
    CHECK(boot_ini_get(p, "WinDrv.WindowsClient", "FullscreenViewportY", val, sizeof val) == 1 &&
              strcmp(val, "720") == 0,
          "FullscreenViewportY=\"%s\"", val);
    CHECK(boot_ini_get(p, "WinDrv.WindowsClient", "UseJoystick", val, sizeof val) == 1 && strcmp(val, "True") == 0,
          "UseJoystick=\"%s\"", val);

    snprintf(p, sizeof p, "%s/User.ini", usys);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy1", val, sizeof val) == 1 && strcmp(val, "Fire") == 0,
          "Joy1=\"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy2", val, sizeof val) == 1 && strstr(val, "WingFlap") != NULL,
          "Joy2=\"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy4", val, sizeof val) == 1 && strcmp(val, "ShowMap") == 0,
          "Joy4=\"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy7", val, sizeof val) == 1 && strcmp(val, "Walking") == 0,
          "Joy7=\"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy10", val, sizeof val) == 1 && strcmp(val, "") == 0,
          "Joy10 must stay empty (+ routes via Plus=Escape), got \"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.PlayerInput", "MouseSmoothingMode", val, sizeof val) == 1 && strcmp(val, "0") == 0,
          "MouseSmoothingMode=\"%s\"", val);
    CHECK(boot_ini_get(p, "Engine.PlayerInput", "MouseAccelThreshold", val, sizeof val) == 1 && strcmp(val, "0.0") == 0,
          "MouseAccelThreshold=\"%s\"", val);

    // Legacy migration: Joy10=ShowMenu in existing User.ini must be cleared to prevent double-trigger pause close
    CHECK(boot_ini_set(p, "Engine.Input", "Joy10", "ShowMenu") == 1, "seed legacy Joy10=ShowMenu");
    boot_config_apply(1280, 720);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy10", val, sizeof val) == 1 && strcmp(val, "") == 0,
          "legacy Joy10=ShowMenu was not cleared: \"%s\"", val);

    // Custom user bind on Joy10 must be preserved
    CHECK(boot_ini_set(p, "Engine.Input", "Joy10", "Jump") == 1, "seed custom Joy10=Jump");
    boot_config_apply(1280, 720);
    CHECK(boot_ini_get(p, "Engine.Input", "Joy10", val, sizeof val) == 1 && strcmp(val, "Jump") == 0,
          "custom Joy10=Jump was overwritten: \"%s\"", val);

    // Headless mode switches RenderDevice to Engine.NullRenderDevice
    boot_config_set_headless(1);
    boot_config_apply(1280, 720);
    snprintf(p, sizeof p, "%s/hppoa.ini", usys);
    CHECK(boot_ini_get(p, "Engine.Engine", "RenderDevice", val, sizeof val) == 1 &&
              strcmp(val, "Engine.NullRenderDevice") == 0,
          "headless RenderDevice=\"%s\"", val);
    boot_config_set_headless(0);
}

static void test_hp3_language_overlay(const char *dir)
{
    static const char *const k_stems[4] = {"BumpDialog", "HpDialog", "HpMenu", "SaveTips"};
    char gdir[1100], udir[1100], gsys[1200], usys[1200], p[1300];
    snprintf(gdir, sizeof gdir, "%s/lang_game", dir);
    snprintf(udir, sizeof udir, "%s/lang_user", dir);
    snprintf(gsys, sizeof gsys, "%s/system", gdir);
    snprintf(usys, sizeof usys, "%s/System", udir);
    mkdir(gdir, 0755);
    mkdir(gsys, 0755);
    mkdir(udir, 0755);
    mkdir(usys, 0755);

    // Seed synthetic *.ENG, *.RUS, and *.int in game/system/
    // First 3 stems have game/*.int == *.ENG; SaveTips.int differs from SaveTips.ENG to test copy fallback.
    for (int i = 0; i < 4; i++) {
        char eng_body[64], rus_body[64];
        snprintf(eng_body, sizeof eng_body, "ENG_%s=New Game\r\n", k_stems[i]);
        snprintf(rus_body, sizeof rus_body, "RUS_%s=\xCD\xEE\xE2\xE0\xFF \xE8\xE3\xF0\xE0\r\n", k_stems[i]);
        snprintf(p, sizeof p, "%s/%s.ENG", gsys, k_stems[i]);
        write_str(p, eng_body);
        snprintf(p, sizeof p, "%s/%s.RUS", gsys, k_stems[i]);
        write_str(p, rus_body);
        snprintf(p, sizeof p, "%s/%s.int", gsys, k_stems[i]);
        write_str(p, i == 3 ? "DIFFERENT_BASE_INT\r\n" : eng_body);
        snprintf(p, sizeof p, "%s/%s.int", usys, k_stems[i]);
        remove(p);
    }

    // Validate language parser normalization
    CHECK(boot_config_set_language("rus") == 1 && strcmp(boot_config_language(), "rus") == 0, "set rus");
    CHECK(boot_config_set_language("RU") == 1 && strcmp(boot_config_language(), "rus") == 0, "set RU");
    CHECK(boot_config_set_language("en") == 1 && strcmp(boot_config_language(), "eng") == 0, "set en");
    CHECK(boot_config_set_language("INT") == 1 && strcmp(boot_config_language(), "eng") == 0, "set INT");
    CHECK(boot_config_set_language("deu") == 0 && strcmp(boot_config_language(), "eng") == 0, "invalid lang rejected");

    vfs_init(gdir, udir, "C:\\HP3");

    // 1. Switch to Russian: copies all 4 *.RUS into <user>/System/*.int and sets game_menu_is_rus()=1
    boot_config_apply_language("rus");
    CHECK(strcmp(boot_config_language(), "rus") == 0, "active lang rus");
    CHECK(game_menu_is_rus() == 1, "game_menu_is_rus() == 1 after rus");
    for (int i = 0; i < 4; i++) {
        char expect[64];
        snprintf(expect, sizeof expect, "RUS_%s=\xCD\xEE\xE2\xE0\xFF \xE8\xE3\xF0\xE0\r\n", k_stems[i]);
        snprintf(p, sizeof p, "%s/%s.int", usys, k_stems[i]);
        char *got = read_str(p);
        CHECK(got && strcmp(got, expect) == 0, "rus overlay %s.int mismatch", k_stems[i]);
        free(got);
        // Verify game/system/*.int was NOT modified
        snprintf(p, sizeof p, "%s/%s.int", gsys, k_stems[i]);
        char *base = read_str(p);
        char base_expect[64];
        snprintf(base_expect, sizeof base_expect, i == 3 ? "DIFFERENT_BASE_INT\r\n" : "ENG_%s=New Game\r\n", k_stems[i]);
        CHECK(base && strcmp(base, base_expect) == 0, "game/%s.int modified!", k_stems[i]);
        free(base);
    }

    // 2. Switch back to English: removes matching overlays [0..2], writes ENG overlay for differing [3], sets is_rus=0
    boot_config_apply_language("eng");
    CHECK(strcmp(boot_config_language(), "eng") == 0, "active lang eng");
    CHECK(game_menu_is_rus() == 0, "game_menu_is_rus() == 0 after eng");
    for (int i = 0; i < 3; i++) {
        struct stat st;
        snprintf(p, sizeof p, "%s/%s.int", usys, k_stems[i]);
        CHECK(stat(p, &st) != 0, "eng overlay %s.int should be removed when game/*.int == *.ENG", k_stems[i]);
    }
    snprintf(p, sizeof p, "%s/%s.int", usys, k_stems[3]);
    char *got3 = read_str(p);
    CHECK(got3 && strcmp(got3, "ENG_SaveTips=New Game\r\n") == 0,
          "eng fallback copy for differing SaveTips.int failed: %s", got3 ? got3 : "(null)");
    free(got3);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: %s <tmp_dir>\n", argv[0]);
        return 2;
    }
    mkdir(argv[1], 0755);
    test_missing_file(argv[1]);
    test_crlf_and_no_rewrite(argv[1]);
    test_lf_and_no_trailing_newline(argv[1]);
    test_empty_special_and_truncation(argv[1]);
    test_hp3_config_apply(argv[1]);
    test_hp3_language_overlay(argv[1]);
    printf("config_test: %d failed\n", g_fails);
    return g_fails != 0;
}
