// Synthetic test for D3D8 device defaults, EnumAdapterModes (1600x900), platform mode debounce,
// and overlay primitives (runtime/hle/d3d8.c, d3d8_dev.c, overlay.c, platform/window.c).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "platform/platform.h"
#include "runtime/abi.h"
#include "runtime/game/menu.h"
#include "runtime/heap.h"
#include "runtime/hle/bink.h"
#include "runtime/hle/d3d8.h"
#include "runtime/hle/d3d8_int.h"
#include "runtime/hle/overlay.h"
#include "runtime/rt.h"
#include "runtime/vmem.h"

extern void d3d8_dev_reset_defaults(d3ddev *d);
extern void hle_d3d8_Direct3DCreate8(CPU *c);

static int g_fails;

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            if (g_fails++ < 48) {                                                                                    \
                printf("FAIL (%s:%d): ", __FILE__, __LINE__);                                                        \
                printf(__VA_ARGS__);                                                                                 \
                printf("\n");                                                                                        \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)

#define PI_F 3.14159265358979323846f

static void test_d3d8_reset_and_modes(void)
{
    d3ddev d;
    memset(&d, 0, sizeof d);
    d.bb_w = 1600;
    d.bb_h = 900;
    d.vs = D3D8_VS_HANDLE_BASE + 3u;
    d.ps = 9u;
    d.base_vertex = 42u;
    memset(d.light_set, 1, sizeof d.light_set);
    memset(d.light_on, 1, sizeof d.light_on);
    d.r.vs = D3D8_VS_HANDLE_BASE + 3u;
    d.r.ps = 9u;
    d.r.base_vertex = 42u;
    d.r.key_dirty = 0;
    d.r.decl_dirty = 0;

    d3d8_dev_reset_defaults(&d);
    CHECK(d.vs == 0u && d.ps == 0u && d.base_vertex == 0u, "Core 1: vs/ps/base_vertex not reset");
    for (int i = 0; i < MAX_LIGHTS; i++)
        CHECK(d.light_set[i] == 0u && d.light_on[i] == 0u, "light_set/on[%d] not reset", i);
    CHECK(d.r.vs == 0u && d.r.ps == 0u && d.r.base_vertex == 0u, "Core 2: r.vs/r.ps/r.base_vertex not reset");
    CHECK(d.r.key_dirty == 1 && d.r.decl_dirty == 1, "Core 2: key_dirty/decl_dirty not set");

    CPU c;
    memset(&c, 0, sizeof c);
    u32 sp = 0x00039000u;
    c.esp = sp;
    wr32(g_mem, sp, 0x11111111u);
    wr32(g_mem, sp + 4u, 220u);
    hle_d3d8_Direct3DCreate8(&c);
    u32 d3d = c.eax;
    CHECK(d3d != 0u, "Direct3DCreate8 returned 0");
    if (d3d) {
        u32 vtbl = rd32(g_mem, d3d);
        u32 cnt_va = rd32(g_mem, vtbl + 6u * 4u);
        u32 enum_va = rd32(g_mem, vtbl + 7u * 4u);
        c.esp = sp;
        wr32(g_mem, sp, 0x22222222u);
        wr32(g_mem, sp + 4u, d3d);
        wr32(g_mem, sp + 8u, 0u);
        rt_call(&c, cnt_va);
        u32 nmodes = c.eax;
        CHECK(nmodes >= 20u, "expected >= 20 adapter modes, got %u", nmodes);
        int found_900p = 0, found_720p = 0;
        u32 dm_va = 0x00024000u;
        for (u32 m = 0; m < nmodes; m++) {
            c.esp = sp;
            wr32(g_mem, sp, 0x22222222u);
            wr32(g_mem, sp + 4u, d3d);
            wr32(g_mem, sp + 8u, 0u);
            wr32(g_mem, sp + 12u, m);
            wr32(g_mem, sp + 16u, dm_va);
            rt_call(&c, enum_va);
            if (c.eax == D3D_OK && rd32(g_mem, dm_va + 12u) == FMT_X8R8G8B8) {
                if (rd32(g_mem, dm_va) == 1600u && rd32(g_mem, dm_va + 4u) == 900u)
                    found_900p = 1;
                if (rd32(g_mem, dm_va) == 1280u && rd32(g_mem, dm_va + 4u) == 720u)
                    found_720p = 1;
            }
        }
        CHECK(found_720p == 1, "1280x720 X8R8G8B8 missing from EnumAdapterModes");
        CHECK(found_900p == 1, "1600x900 X8R8G8B8 missing from EnumAdapterModes");
        com_release(d3d);
    }

    CHECK(plat_is_docked() == 0, "plat_is_docked() must be 0 on desktop");
    CHECK(bink_is_playing() == 0, "bink_is_playing() must be 0 without videos");
    unsigned bw = 99, bh = 99;
    CHECK(d3d8_frame_ready_for_setres(&bw, &bh) == 0, "d3d8_frame_ready_for_setres without device");

    uint64_t t0 = rt_ticks_ns();
    plat_mark_mode_dirty();
    CHECK(plat_poll_mode_change(t0 + 100000000ull) == 0, "debounce before 250ms");
    CHECK(plat_poll_mode_change(t0 + 400000000ull) == 1, "debounce after 250ms");
    CHECK(plat_poll_mode_change(t0 + 800000000ull) == 0, "debounce cleared after trigger");
}

static void test_overlay_primitives(void)
{
    ov_begin();
    ov_disc(640.0f, 360.0f, 80.0f, OV_RGBA(20, 30, 40, 200));
    ov_ring_sector(640.0f, 360.0f, 60.0f, 140.0f, 0.0f, PI_F, 0, OV_RGBA(120, 200, 80, 220));
    ov_ring_sector(640.0f, 360.0f, 140.0f, 60.0f, 0.0f, PI_F, 8, OV_RGBA(255, 0, 0, 255));
    ov_ring_sector(640.0f, 360.0f, -10.0f, 50.0f, 0.0f, 2.0f * PI_F, 200, OV_RGBA(255, 255, 255, 128));
    ov_rrect(100.0f, 100.0f, 240.0f, 90.0f, 14.0f, OV_RGBA(44, 27, 14, 235));
    ov_rrect(100.0f, 100.0f, 10.0f, 10.0f, 40.0f, OV_RGBA(44, 27, 14, 235));
    ov_rrect_border(100.0f, 100.0f, 240.0f, 90.0f, 14.0f, 2.2f, OV_RGBA(218, 174, 84, 240));
    ov_wood_panel(200.0f, 150.0f, 480.0f, 360.0f, 14.0f, 1.0f, 0, 1);
    ov_pill_badge(240.0f, 200.0f, 96.0f, 28.0f, OV_RGBA(66, 118, 42, 220), OV_RGBA(172, 224, 102, 240), 1.0f);
    ov_glow(640.0f, 360.0f, 180.0f, 180.0f, OV_RGBA(16, 8, 2, 140));
    ov_diamond(640.0f, 360.0f, 6.0f, OV_RGBA(246, 214, 128, 255));
    ov_sparkle(650.0f, 350.0f, 8.0f, OV_RGBA(255, 244, 184, 250));
    ov_vignette(1280, 720, 120.0f, OV_RGBA(18, 10, 4, 145), OV_RGBA(148, 206, 86, 80), 0.85f);
    float tw_ru = ov_text_storybook(300.0f, 220.0f, 20.0f, OV_RGBA(250, 240, 214, 255), 1.0f, "HP3NX \xC3\x97" "3");
    float tw_c = ov_text_storybook_centered(640.0f, 360.0f, 18.0f, OV_RGBA(250, 240, 214, 255), 0.9f, "Skip");
    CHECK(tw_ru >= 0.0f && tw_c >= 0.0f && ov_text_vcenter_y(360.0f, 20.0f) < 360.0f,
          "ov_text_storybook / centered / vcenter_y");
    for (int b = 0; b < OV_BUTTON_N; b++) {
        float iw = ov_icon_alpha(10.0f + (float)b * 24.0f, 10.0f, 20.0f, (ov_button)b, 0.75f);
        CHECK(iw > 0.0f, "ov_icon_alpha button %d width %.1f", b, iw);
    }
    ov_notify_save();
    ov_draw_save_badge(1280, 720, 0);
    ov_draw_save_badge(1280, 720, 1);
    ov_draw_skip_hint(1280, 720, 0, 0);
    ov_draw_skip_hint(1280, 720, 1, 0);
    ov_notify_skip_activity();
    ov_draw_skip_hint(1280, 720, 1, 1);
    for (int i = 0; i < 600; i++)
        ov_ring_sector(100.0f, 100.0f, 10.0f, 40.0f, 0.0f, 2.0f * PI_F, 48, OV_RGBA(255, 255, 255, 255));
}

int main(void)
{
    CHECK(rt_mem_init() == 0, "rt_mem_init");
    vm_init();
    heap_init();
    CHECK(d3d8_menu_aspect() == 0, "MenuAspect4x3 default off");
    d3d8_set_menu_aspect(1);
    CHECK(d3d8_menu_aspect() == 1, "MenuAspect4x3 on");
    d3d8_set_menu_aspect(0);
    CHECK(d3d8_hud_aspect() == 1, "HudAspect default on");

    test_d3d8_reset_and_modes();
    test_overlay_primitives();

    printf("d3d8_modes_test: %d failed\n", g_fails);
    return g_fails != 0;
}
