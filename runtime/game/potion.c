// Чистая no-op заглушка радиального селектора для HP3NX (в HP3 нет колеса зелий).
// Сохранены чистые геометрические функции и атомики состояния для совместимости с d3d8_ff.c и тестами.
#include "runtime/game/potion.h"
#include "runtime/abi.h"

#include <math.h>
#include <stdatomic.h>
#include <stddef.h>

#define POTION_TWO_PI 6.28318530717958647692f

static _Atomic int g_enabled;
static _Atomic u32 g_slowmo_aura_u8;

int game_potion_slot_from_class(const char *class_name)
{
    (void)class_name;
    return -1;
}

const char *game_potion_class_of_slot(int slot)
{
    (void)slot;
    return NULL;
}

int game_potion_build_sectors(const int counts[GAME_POTION_COUNT], int out_slots[GAME_POTION_COUNT])
{
    if (!counts || !out_slots)
        return 0;
    int k = 0;
    for (int i = 0; i < GAME_POTION_COUNT; i++)
        if (counts[i] > 0)
            out_slots[k++] = i;
    return k;
}

int game_potion_pick_sector(int n_sectors, float rx, float ry, float deadzone)
{
    if (n_sectors <= 0)
        return -1;
    if (deadzone < 0.0f)
        deadzone = 0.0f;
    float mag = hypotf(rx, ry);
    if (mag < deadzone || mag < 1e-5f)
        return -1;
    if (n_sectors == 1)
        return 0;
    float theta = atan2f(rx, -ry);
    if (theta < 0.0f)
        theta += POTION_TWO_PI;
    float step = POTION_TWO_PI / (float)n_sectors;
    int idx = (int)floorf((theta + step * 0.5f) / step) % n_sectors;
    if (idx < 0)
        idx += n_sectors;
    return idx;
}

void game_potion_set_enabled(int on) { atomic_store_explicit(&g_enabled, on ? 1 : 0, memory_order_relaxed); }
int game_potion_enabled(void) { return atomic_load_explicit(&g_enabled, memory_order_relaxed); }

void game_potion_set_wheel(int visible, float rx, float ry)
{
    (void)visible;
    (void)rx;
    (void)ry;
}

int game_potion_selected_slot(void) { return -1; }
int game_potion_can_use(void) { return 0; }

void game_potion_set_slowmo_aura(float intensity)
{
    if (!isfinite(intensity) || intensity < 0.0f)
        intensity = 0.0f;
    else if (intensity > 1.0f)
        intensity = 1.0f;
    atomic_store_explicit(&g_slowmo_aura_u8, (u32)lroundf(intensity * 255.0f), memory_order_relaxed);
}

float game_potion_slowmo_aura(void)
{
    return (float)atomic_load_explicit(&g_slowmo_aura_u8, memory_order_relaxed) / 255.0f;
}

void game_potion_frame(void) {}

void game_potion_draw_overlay(int win_w, int win_h)
{
    (void)win_w;
    (void)win_h;
}
