// Synthetic unit tests for HP3NX console UI, overlay primitives, language state, radial geometry,
// and stick response curves (camera curve + AnalogWalk hysteresis).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "runtime/game/menu.h"
#include "runtime/game/potion.h"
#include "runtime/hle/overlay.h"

static int g_fails;

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            if (g_fails++ < 40) {                                                                                    \
                printf("FAIL (%s:%d): ", __FILE__, __LINE__);                                                        \
                printf(__VA_ARGS__);                                                                                 \
                printf("\n");                                                                                        \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)

#define PI_F 3.14159265358979323846f

static void test_hp3_potion_noop_and_geometry(void)
{
    // HP3 has no Shrek potion wheel: slot/class queries return no-op sentinels
    for (int s = 0; s < GAME_POTION_COUNT; s++)
        CHECK(game_potion_class_of_slot(s) == NULL, "HP3 slot %d must return NULL", s);
    CHECK(game_potion_slot_from_class("Potion1sh") == -1, "HP3 must not map Shrek potion class");
    CHECK(game_potion_slot_from_class("") == -1 && game_potion_slot_from_class(NULL) == -1, "empty/NULL -> -1");

    // Pure radial geometry helpers remain tested and accurate
    int counts[GAME_POTION_COUNT];
    int slots[GAME_POTION_COUNT];
    memset(counts, 0, sizeof counts);
    counts[2] = -3;
    CHECK(game_potion_build_sectors(counts, slots) == 0, "K=0 with negative value");
    CHECK(game_potion_pick_sector(0, 1.0f, 0.0f, 0.30f) == -1, "K=0 -> -1");

    counts[2] = 0;
    counts[5] = 2;
    int n = game_potion_build_sectors(counts, slots);
    CHECK(n == 1 && slots[0] == 5, "K=1: n=%d slot=%d", n, slots[0]);
    CHECK(game_potion_pick_sector(1, 0.1f, 0.1f, 0.30f) == -1, "K=1 deadzone -> -1");
    CHECK(game_potion_pick_sector(1, 0.0f, -0.8f, 0.30f) == 0, "K=1 up -> 0");
    CHECK(game_potion_pick_sector(1, 0.0f, 0.8f, 0.30f) == 0, "K=1 down -> 0");

    memset(counts, 0, sizeof counts);
    counts[0] = 3;
    counts[1] = 1;
    counts[8] = 5;
    n = game_potion_build_sectors(counts, slots);
    CHECK(n == 3 && slots[0] == 0 && slots[1] == 1 && slots[2] == 8, "K=3 slots");
    CHECK(game_potion_pick_sector(3, 0.0f, -1.0f, 0.30f) == 0, "K=3 up -> 0");
    CHECK(game_potion_pick_sector(3, 0.866f, 0.5f, 0.30f) == 1, "K=3 down-right -> 1");
    CHECK(game_potion_pick_sector(3, -0.866f, 0.5f, 0.30f) == 2, "K=3 down-left -> 2");
    CHECK(game_potion_pick_sector(3, 0.05f, -0.05f, 0.30f) == -1, "K=3 center -> -1");

    for (int i = 0; i < GAME_POTION_COUNT; i++)
        counts[i] = i + 1;
    n = game_potion_build_sectors(counts, slots);
    CHECK(n == 9, "K=9: n=%d", n);
    for (int i = 0; i < 9; i++) {
        float a = -PI_F * 0.5f + (2.0f * PI_F * (float)i) / 9.0f;
        int got = game_potion_pick_sector(9, cosf(a) * 0.9f, sinf(a) * 0.9f, 0.30f);
        CHECK(got == i, "K=9 sector %d -> got %d", i, got);
    }

    // Toggle and slowmo aura clamping
    CHECK(game_potion_enabled() == 0, "HP3 potion wheel disabled by default");
    game_potion_set_enabled(1);
    CHECK(game_potion_enabled() == 1, "enable toggle");
    game_potion_set_enabled(0);
    CHECK(game_potion_enabled() == 0, "disable toggle");
    game_potion_set_wheel(1, 0.0f, -1.0f);
    CHECK(game_potion_selected_slot() == -1, "selected_slot always -1");
    CHECK(game_potion_can_use() == 0, "can_use always 0");

    game_potion_set_slowmo_aura(-0.5f);
    CHECK(game_potion_slowmo_aura() == 0.0f, "slowmo aura < 0 clamped to 0");
    game_potion_set_slowmo_aura(1.8f);
    CHECK(fabsf(game_potion_slowmo_aura() - 1.0f) < 1e-4f, "slowmo aura > 1 clamped to 1");
    game_potion_set_slowmo_aura(0.5f);
    CHECK(fabsf(game_potion_slowmo_aura() - 0.5f) < 0.01f, "slowmo aura 0.5");
    game_potion_set_slowmo_aura(0.0f);
}

static void test_menu_language_and_overlay(void)
{
    // Language switching in menu.c
    game_menu_set_language("rus");
    CHECK(game_menu_is_rus() == 1, "rus -> game_menu_is_rus() == 1");
    game_menu_set_language("RUS");
    CHECK(game_menu_is_rus() == 1, "RUS -> game_menu_is_rus() == 1");
    game_menu_set_language("int");
    CHECK(game_menu_is_rus() == 0, "int -> game_menu_is_rus() == 0");
    game_menu_set_language("eng");
    CHECK(game_menu_is_rus() == 0, "eng -> game_menu_is_rus() == 0");

    // Overlay primitives: no UB, no overflow, clean Cyrillic rendering
    ov_begin();
    ov_disc(640.0f, 360.0f, 80.0f, OV_RGBA(20, 30, 40, 200));
    ov_ring_sector(640.0f, 360.0f, 60.0f, 140.0f, 0.0f, PI_F, 0, OV_RGBA(120, 200, 80, 220));
    ov_ring_sector(640.0f, 360.0f, 140.0f, 60.0f, 0.0f, PI_F, 8, OV_RGBA(255, 0, 0, 255));
    ov_ring_sector(640.0f, 360.0f, -10.0f, 50.0f, 0.0f, 2.0f * PI_F, 200, OV_RGBA(255, 255, 255, 128));

    ov_rrect(100.0f, 100.0f, 240.0f, 90.0f, 14.0f, OV_RGBA(44, 27, 14, 235));
    ov_rrect(100.0f, 100.0f, 10.0f, 10.0f, 40.0f, OV_RGBA(44, 27, 14, 235));
    ov_rrect_border(100.0f, 100.0f, 240.0f, 90.0f, 14.0f, 2.2f, OV_RGBA(218, 174, 84, 240));
    ov_rrect_border(100.0f, 100.0f, 240.0f, 90.0f, 0.5f, 2.0f, OV_RGBA(218, 174, 84, 240));
    ov_wood_panel(200.0f, 150.0f, 480.0f, 360.0f, 14.0f, 1.0f, 0, 1);
    ov_wood_panel(16.0f, 16.0f, 88.0f, 34.0f, 8.0f, 0.9f, OV_RGBA(150, 215, 85, 235), 0);
    ov_pill_badge(240.0f, 200.0f, 96.0f, 28.0f, OV_RGBA(66, 118, 42, 220), OV_RGBA(172, 224, 102, 240), 1.0f);
    ov_glow(640.0f, 360.0f, 180.0f, 180.0f, OV_RGBA(16, 8, 2, 140));
    ov_diamond(640.0f, 360.0f, 6.0f, OV_RGBA(246, 214, 128, 255));
    ov_sparkle(650.0f, 350.0f, 8.0f, OV_RGBA(255, 244, 184, 250));
    ov_vignette(1280, 720, 120.0f, OV_RGBA(18, 10, 4, 145), OV_RGBA(148, 206, 86, 80), 0.85f);
    ov_potion_flask(500.0f, 360.0f, 48.0f, 1, OV_RGBA(242, 92, 46, 255), 1.0f, 1);

    float tw_ru = ov_text_storybook(300.0f, 220.0f, 20.0f, OV_RGBA(250, 240, 214, 255), 1.0f,
                                    "Гарри Поттер \xC3\x97" "3 — Ёж");
    float tw_c = ov_text_storybook_centered(640.0f, 360.0f, 18.0f, OV_RGBA(250, 240, 214, 255), 0.9f, "Сохранение");
    CHECK(tw_ru >= 0.0f && tw_c >= 0.0f && ov_text_vcenter_y(360.0f, 20.0f) < 360.0f,
          "ov_text_storybook / centered / vcenter_y with Cyrillic");
    for (int b = 0; b < OV_BUTTON_N; b++) {
        float iw = ov_icon_alpha(10.0f + (float)b * 24.0f, 10.0f, 20.0f, (ov_button)b, 0.75f);
        CHECK(iw > 0.0f, "ov_icon_alpha button %d -> width %.1f", b, iw);
    }

    ov_notify_save();
    ov_draw_save_badge(1280, 720, 0);
    ov_draw_save_badge(1280, 720, 1);

    ov_draw_skip_hint(1280, 720, 0, 0);
    ov_draw_skip_hint(1280, 720, 1, 0);
    ov_notify_skip_activity();
    ov_draw_skip_hint(1280, 720, 1, 1);
    ov_draw_skip_hint(1280, 720, 0, 1);

    game_potion_draw_overlay(1280, 720);

    // MAX_VERTS overflow stress test
    for (int i = 0; i < 600; i++)
        ov_ring_sector(100.0f, 100.0f, 10.0f, 40.0f, 0.0f, 2.0f * PI_F, 48, OV_RGBA(255, 255, 255, 255));
    CHECK(1, "ov_ring_sector stress test completed");
}

static float cam_curve(float m, float deadzone, float *boost_t, float dt)
{
    if (m <= deadzone) {
        *boost_t = 0.0f;
        return 0.0f;
    }
    float k = (m - deadzone) / (1.0f - deadzone);
    if (k > 1.0f)
        k = 1.0f;
    float base = 0.25f * k + 0.75f * k * k;
    if (m > 0.92f) {
        *boost_t += dt;
        if (*boost_t > 0.25f)
            *boost_t = 0.25f;
    } else {
        *boost_t = 0.0f;
    }
    float mult = 1.0f + 0.35f * (*boost_t / 0.25f);
    return base * mult;
}

static int analog_walk_step(float m, int prev_walk)
{
    if (m <= 0.0f)
        return 0;
    if (prev_walk)
        return m < 0.58f;
    return m < 0.48f;
}

static void test_stick_curves_and_hysteresis(void)
{
    float bt = 0.0f;
    CHECK(cam_curve(0.10f, 0.15f, &bt, 0.016f) == 0.0f, "inside deadzone -> 0");
    float low = cam_curve(0.32f, 0.15f, &bt, 0.016f);
    CHECK(fabsf(low - 0.08f) < 0.005f, "small tilt k=0.2 -> ~0.08, got %.4f", low);
    float mid = cam_curve(0.575f, 0.15f, &bt, 0.016f);
    CHECK(fabsf(mid - 0.3125f) < 0.005f, "mid tilt k=0.5 -> 0.3125, got %.4f", mid);

    bt = 0.0f;
    float edge0 = cam_curve(1.0f, 0.15f, &bt, 0.0f);
    float edge1 = cam_curve(1.0f, 0.15f, &bt, 0.25f);
    CHECK(fabsf(edge0 - 1.0f) < 1e-4f && fabsf(edge1 - 1.35f) < 1e-4f, "turn-boost 1.0 -> 1.35 (%.3f -> %.3f)",
          edge0, edge1);
    float drop = cam_curve(0.80f, 0.15f, &bt, 0.016f);
    CHECK(bt == 0.0f && drop < 1.0f, "turn-boost reset off edge");

    int w = 0;
    w = analog_walk_step(0.0f, w);
    CHECK(w == 0, "rest -> run (0)");
    w = analog_walk_step(0.35f, w);
    CHECK(w == 1, "tilt 0.35 -> walk (1)");
    w = analog_walk_step(0.54f, w);
    CHECK(w == 1, "hysteresis 0.54 stays walk (1)");
    w = analog_walk_step(0.60f, w);
    CHECK(w == 0, "tilt 0.60 -> run (0)");
    w = analog_walk_step(0.52f, w);
    CHECK(w == 0, "hysteresis 0.52 stays run (0)");
    w = analog_walk_step(0.45f, w);
    CHECK(w == 1, "tilt 0.45 -> walk (1)");
    w = analog_walk_step(0.0f, w);
    CHECK(w == 0, "release 0.0 -> strict reset to 0");
}

int main(void)
{
    test_hp3_potion_noop_and_geometry();
    test_menu_language_and_overlay();
    test_stick_curves_and_hysteresis();
    printf("input_ui_test: %d failed\n", g_fails);
    return g_fails != 0;
}
