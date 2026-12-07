// Вибрация геймпада по событиям HP3 (см. rumble.h): O(1) чтение состояния HPHeroController, камеры HPCam/BaseCam,
// пешки героя/существ (HPHeroPawn, AviforPawn, LapiforPawn, Buckbeak), заклинаний (WeaponWand), существ-врагов
// (Creatures) и инвентаря (Jellybean/PumpkinPasty/CauldronCake/WizardCard/ChallengeStar) -> события snx_rumble_ev
// в хостовый микшер (host/boot/rumble_mix.c).
#include "runtime/game/rumble.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime/game/menu.h"
#include "runtime/game/uobj.h"
#include "runtime/rt.h"

extern void (*hle_rumble_hook)(u16 low, u16 high, u32 ms);   // runtime/hle/misc.c (совместимость)
extern void (*hle_rumble_ev_hook)(const snx_rumble_ev *ev);  // runtime/hle/misc.c (HD Rumble 2.0)

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---------------------------------------------------------------- чистые расчётные функции (покрыты rumble_test)

int game_rumble_from_health(float prev, float cur, float max, game_rumble_pulse *out)
{
    if (!(max > 0.0f) || !isfinite(max))
        max = 100.0f;
    if (!isfinite(prev) || !isfinite(cur) || !(prev > 0.0f))
        return 0;
    if (cur <= 0.0f) {
        *out = (game_rumble_pulse){0xFFFFu, 0xFFFFu, 600u};
        return 1;
    }
    float d = prev - cur;
    if (d < max * 0.01f)
        return 0;
    float frac = d / max;
    if (frac > 1.0f)
        frac = 1.0f;
    float s = 0.45f + 2.2f * frac;
    if (s > 1.0f)
        s = 1.0f;
    float ms = 140.0f + 500.0f * frac;
    if (ms > 400.0f)
        ms = 400.0f;
    out->high = (u16)(s * 65535.0f);
    out->low = (u16)(s * 0.75f * 65535.0f);
    out->ms = (u32)ms;
    return 1;
}

int game_rumble_from_hits(int pawns, int props, game_rumble_pulse *out)
{
    if (pawns > 0) {
        float s = pawns > 1 ? 0.75f : 0.6f;
        *out = (game_rumble_pulse){(u16)(s * 0.8f * 65535.0f), (u16)(s * 65535.0f), pawns > 1 ? 110u : 90u};
        return 1;
    }
    if (props > 0) {
        *out = (game_rumble_pulse){(u16)(0.3f * 65535.0f), (u16)(0.45f * 65535.0f), 60u};
        return 1;
    }
    return 0;
}

float game_rumble_max_health(int bonus_tiers, int use_tiers, float pawn_max_health)
{
    if (use_tiers && bonus_tiers >= 0) {
        float m = (float)(bonus_tiers + 1) * 100.0f;
        return clampf(m, 100.0f, 1000.0f);
    }
    if (isfinite(pawn_max_health) && pawn_max_health > 0.0f)
        return pawn_max_health;
    return 100.0f;
}

float game_rumble_cam_shake_amp(float simple_time, float simple_total, float simple_mag, float simple_decay,
                                float off_x, float off_y, float off_z, float off_time,
                                float max_roll, float roll_time, int train_on, float train_roll)
{
    float best = 0.0f;
    // 1. BaseCam.SimpleShakeView (DementorEncounter, DementorManager, KWAction_Shake)
    if (isfinite(simple_time) && isfinite(simple_mag) && simple_time > 0.0f && simple_mag > 0.0f) {
        float amp = 0.0f;
        if (isfinite(simple_decay) && simple_decay > 0.0f) {
            amp = simple_mag;
        } else if (isfinite(simple_total) && simple_total > 1e-4f) {
            float r = clampf(simple_time / simple_total, 0.0f, 1.0f);
            amp = simple_mag * r;
        }
        float s = clampf(amp / 160.0f, 0.0f, 1.0f);
        if (s > best)
            best = s;
    }
    // 2. BaseCam.ClientShake (ShakeOffset / MaxShakeRoll)
    if (isfinite(off_time) && off_time > 0.0f && isfinite(off_x) && isfinite(off_y) && isfinite(off_z)) {
        float mag = sqrtf(off_x * off_x + off_y * off_y + off_z * off_z);
        float s = clampf(mag / 12.0f, 0.0f, 1.0f);
        if (s > best)
            best = s;
    }
    if (isfinite(roll_time) && roll_time > 0.0f && isfinite(max_roll)) {
        float s = clampf(fabsf(max_roll) / 1200.0f, 0.0f, 1.0f);
        if (s > best)
            best = s;
    }
    // 3. BaseCam.bDoTrainShake (тряска поезда Hogwarts Express, мягкий басовый фон)
    if (train_on && isfinite(train_roll)) {
        float s = clampf(fabsf(train_roll) / 200.0f * 0.45f, 0.0f, 0.45f);
        if (s > best)
            best = s;
    }
    return clampf(best, 0.0f, 1.0f);
}

int game_rumble_from_landing(float min_vz, int was_slam, snx_rumble_ev *out)
{
    if (!out)
        return 0;
    if (was_slam) {
        *out = (snx_rumble_ev){
            .kind = SNX_RMB_SLAM,
            .amp_low = 0.72f,
            .amp_high = 0.60f,
            .freq_low = 90.0f,
            .freq_high = 210.0f,
            .attack_ms = 0,
            .hold_ms = 40,
            .decay_ms = 110,
        };
        return 1;
    }
    if (!isfinite(min_vz) || min_vz >= -450.0f)
        return 0;
    float t = clampf((-min_vz - 450.0f) / 650.0f, 0.0f, 1.0f);
    float s = 0.18f + 0.57f * t;
    *out = (snx_rumble_ev){
        .kind = SNX_RMB_LAND,
        .amp_low = s,
        .amp_high = s * 0.65f,
        .freq_low = 95.0f,
        .freq_high = 185.0f,
        .attack_ms = 0,
        .hold_ms = (u16)(15.0f + 20.0f * t),
        .decay_ms = (u16)(40.0f + 40.0f * t),
    };
    return 1;
}

s8 game_rumble_stereo_pan(float hero_x, float hero_y, float tgt_x, float tgt_y, float fwd_x, float fwd_y)
{
    if (!isfinite(hero_x) || !isfinite(hero_y) || !isfinite(tgt_x) || !isfinite(tgt_y) ||
        !isfinite(fwd_x) || !isfinite(fwd_y))
        return 0;
    float dx = tgt_x - hero_x, dy = tgt_y - hero_y;
    float d = hypotf(dx, dy);
    float fl = hypotf(fwd_x, fwd_y);
    if (!(d > 1e-3f) || !(fl > 1e-3f))
        return 0;
    // Левосторонняя Z-up система UE2: правый вектор R = (-fy, fx)
    float rx = -fwd_y / fl, ry = fwd_x / fl;
    float dot = clampf((dx * rx + dy * ry) / d, -1.0f, 1.0f);
    long p = lroundf(dot * 100.0f);
    if (p < -100)
        p = -100;
    if (p > 100)
        p = 100;
    return (s8)p;
}

int game_rumble_from_health_ev(float prev, float cur, float max, s8 pan, snx_rumble_ev *out)
{
    if (!out)
        return 0;
    if (!(max > 0.0f) || !isfinite(max))
        max = 100.0f;
    if (!isfinite(prev) || !isfinite(cur) || !(prev > 0.0f))
        return 0;
    if (cur <= 0.0f) {
        *out = (snx_rumble_ev){
            .kind = SNX_RMB_DEATH,
            .pan = 0,
            .amp_low = 0.95f,
            .amp_high = 0.85f,
            .freq_low = 65.0f,
            .freq_high = 160.0f,
            .attack_ms = 15,
            .hold_ms = 220,
            .decay_ms = 380,
        };
        return 1;
    }
    float d = prev - cur;
    if (d >= max * 0.01f) {
        float frac = clampf(d / max, 0.0f, 1.0f);
        float s = clampf(0.42f + 2.2f * frac, 0.0f, 1.0f);
        *out = (snx_rumble_ev){
            .kind = SNX_RMB_DAMAGE,
            .pan = pan,
            .amp_low = s,
            .amp_high = s * 0.80f,
            .freq_low = 85.0f,
            .freq_high = 190.0f,
            .attack_ms = 0,
            .hold_ms = (u16)(40.0f + 80.0f * frac),
            .decay_ms = (u16)(100.0f + 160.0f * frac),
        };
        return 1;
    }
    if (cur - prev >= 10.0f) {  // ChocolateFrog / резкое восстановление здоровья
        *out = (snx_rumble_ev){
            .kind = SNX_RMB_PICKUP,
            .pan = 0,
            .amp_low = 0.16f,
            .amp_high = 0.26f,
            .freq_low = 120.0f,
            .freq_high = 260.0f,
            .attack_ms = 10,
            .hold_ms = 20,
            .decay_ms = 45,
        };
        return 1;
    }
    return 0;
}

int game_rumble_from_hits_ev(int pawns, int props, int boosted, s8 pan, snx_rumble_ev *out)
{
    if (!out)
        return 0;
    if (pawns > 0) {
        float s = pawns > 1 ? 0.72f : 0.56f;
        if (boosted)
            s = clampf(s * 1.15f, 0.0f, 1.0f);
        *out = (snx_rumble_ev){
            .kind = SNX_RMB_HIT_ENEMY,
            .pan = pan,
            .amp_low = clampf(s * 0.85f, 0.0f, 1.0f),
            .amp_high = s,
            .freq_low = boosted ? 110.0f : 125.0f,
            .freq_high = boosted ? 255.0f : 280.0f,
            .attack_ms = 0,
            .hold_ms = pawns > 1 ? 30u : 25u,
            .decay_ms = pawns > 1 ? 85u : 65u,
        };
        return 1;
    }
    if (props > 0) {
        *out = (snx_rumble_ev){
            .kind = SNX_RMB_HIT_PROP,
            .pan = pan,
            .amp_low = 0.25f,
            .amp_high = 0.42f,
            .freq_low = 165.0f,
            .freq_high = 350.0f,
            .attack_ms = 0,
            .hold_ms = 15,
            .decay_ms = 45,
        };
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------- состояние детекторов HP3 (поток гостя)

static _Atomic int g_in_cutscene_pub;  // для оверлея (подсказка пропуска катсцен)

int game_rumble_in_cutscene(void) { return atomic_load_explicit(&g_in_cutscene_pub, memory_order_relaxed); }

static int g_log = -1;
static double g_test_at = -1.0;      // SNX_RUMBLE_TEST=<с>
static double g_hit_test_at = -1.0;  // SNX_RUMBLE_HIT_TEST=<с>
static u64 g_start_ns;

static void emit_ev(const snx_rumble_ev *ev)
{
    if (hle_rumble_ev_hook) {
        hle_rumble_ev_hook(ev);
        return;
    }
    if (!hle_rumble_hook)
        return;
    if (ev->flags & SNX_RMB_FLAG_STOP) {
        hle_rumble_hook(0, 0, 0);
        return;
    }
    if (ev->kind == SNX_RMB_CONT_SLIDE || ev->kind == SNX_RMB_UI)
        return;
    u16 lo = (u16)(clampf(ev->amp_low, 0.0f, 1.0f) * 65535.0f);
    u16 hi = (u16)(clampf(ev->amp_high, 0.0f, 1.0f) * 65535.0f);
    u32 ms = (u32)ev->attack_ms + (u32)ev->hold_ms + (u32)ev->decay_ms;
    hle_rumble_hook(lo, hi, ms);
}

static void emit_stop_game(void)
{
    snx_rumble_ev ev = {.kind = SNX_RMB_UI, .flags = SNX_RMB_FLAG_STOP};
    emit_ev(&ev);
}

static int alive(u32 o) { return o >= 0x10000u && o < 0x3FFFFF00u && !(o & 3u) && uo_at(rd32(g_mem, o + 4)) == o; }

enum { VT_NONE = 0, VT_BOOL, VT_BYTE, VT_U32 };
typedef struct {
    uo_prop p;
    u8 vt;
} hp_prop;

static void hp_bind(u32 cls, const char *name, hp_prop *out)
{
    memset(out, 0, sizeof *out);
    if (!cls || !uo_find_prop(cls, name, &out->p))
        return;
    if (out->p.bitmask)
        out->vt = VT_BOOL;
    else if (uo_name_is(uo_class(out->p.prop), "ByteProperty"))
        out->vt = VT_BYTE;
    else
        out->vt = VT_U32;
}

static int hp_truthy(u32 obj, const hp_prop *hp)
{
    if (!hp->p.offset)
        return 0;
    switch (hp->vt) {
    case VT_BOOL: return (rd32(g_mem, obj + hp->p.offset) & hp->p.bitmask) != 0u;
    case VT_BYTE: return g_mem[obj + hp->p.offset] != 0u;
    case VT_U32:  return rd32(g_mem, obj + hp->p.offset) != 0u;
    default:      return 0;
    }
}

static int prop_bool(u32 obj, const uo_prop *p)
{
    return (p->offset && p->bitmask) ? ((rd32(g_mem, obj + p->offset) & p->bitmask) != 0u) : 0;
}

// Кеш классов, свойств и FName (сбрасывается при смене rt_gc_epoch)
static u32 g_epoch, g_frames, g_map_frames;
static u32 g_pc_cls, g_pc, g_kw_cls, g_cam_cls, g_hud_cls, g_cut_cls, g_lvl_cls, g_pawn_cls, g_pawn, g_wand_cls;
static u32 g_cls_inv_coll, g_cls_creatures, g_cls_patronum;
static int g_names_ready;

// Свойства PlayerController / HPHeroController
static uo_prop g_p_player, g_p_pawn, g_p_myhud, g_p_kwpawn, g_p_cam, g_p_doing_cut;
static hp_prop g_p_flap, g_p_pulling;
// Свойства HPCam / BaseCam
static int g_cam_ok;
static uo_prop g_p_cam_mode, g_p_ss_time, g_p_ss_total, g_p_ss_mag, g_p_ss_decay;
static uo_prop g_p_sh_off, g_p_sh_off_time, g_p_sh_roll_max, g_p_sh_roll_time;
static uo_prop g_p_train_on, g_p_train_roll, g_p_vforward;
// Свойства HPHud / HPCutTextController
static uo_prop g_p_cut_ctrl, g_p_cut_prog, g_p_show_loading;
// Свойства Actor / LevelInfo / Pawn
static uo_prop g_p_loc, g_p_vel, g_p_phys, g_p_level, g_p_inv;
static uo_prop g_p_pauser, g_p_spec_pause, g_p_inv_carrier, g_p_pawn_list, g_p_next_pawn;
// Свойства Pawn / KWPawn / HPPawn / HPCharacter / AviforPawn / LapiforPawn
static uo_prop g_p_health, g_p_max, g_p_djump, g_p_sliding, g_p_knockback, g_p_just_cast, g_p_wand;
static hp_prop g_p_spongify, g_p_bounce_pad, g_p_wing_flap;
static int g_has_max;
// Свойства WeaponWand / PatronumSpell
static uo_prop g_p_last_spell, g_p_cur_spell, g_p_patronum_t;
// Свойства KWInventoryCollection
static uo_prop g_p_inum;

// Кешированные FName состояний HP3
static s32 g_fn_casting, g_fn_cast, g_fn_firing, g_fn_charge;
static s32 g_fn_flameshoot, g_fn_dig, g_fn_jump, g_fn_hero_dying, g_fn_dementor_collapse;
static s32 g_fn_boss_enc, g_fn_dementor_enc;
static s32 g_fn_creature_hit[7];
static u32 g_cls_beans, g_cls_pasties, g_cls_cakes, g_cls_wcard, g_cls_cstar;

// Предыдущие значения для детекторов переходов
static int g_was_paused, g_resync;
static float g_health, g_min_vz;
static u8 g_prev_phys;
static int g_prev_djump, g_prev_spongify, g_prev_bounce, g_prev_kb, g_prev_flap, g_prev_just_cast;
static s32 g_prev_state, g_prev_wand_state;
static u32 g_prev_last_spell;
static int g_cast_cd, g_cast_grace;

static void names_init(void)
{
    if (g_names_ready)
        return;
    // Один проход по FName::Names для всех 18 имён состояний и один проход по GObjObjects для всех 11 классов
    // (вместо ~30 полных сканирований таблиц после CollectGarbage)
    static const char *const fn_names[18] = {
        "StateCasting", "StateCast", "StateFiring", "StateCharge", "StateFlameshoot",
        "stateDig", "stateJump", "stateHeroDying", "DementorEncounterCollapse",
        "StateBossEncounter", "StateHWE_DementorEncounter",
        "TakeHit", "StartDying", "stateKnockBack", "stateFrozen",
        "stateLoseArmor", "stateShatter", "stateFallingToDeath",
    };
    s32 fns[18];
    uo_find_fnames(fn_names, fns, 18);
    g_fn_casting = fns[0];
    g_fn_cast = fns[1];
    g_fn_firing = fns[2];
    g_fn_charge = fns[3];
    g_fn_flameshoot = fns[4];
    g_fn_dig = fns[5];
    g_fn_jump = fns[6];
    g_fn_hero_dying = fns[7];
    g_fn_dementor_collapse = fns[8];
    g_fn_boss_enc = fns[9];
    g_fn_dementor_enc = fns[10];
    for (int i = 0; i < 7; i++)
        g_fn_creature_hit[i] = fns[11 + i];

    static const char *const cls_names[11] = {
        "KWInventoryCollection", "JellybeanCollection", "PumpkinPastyCollection", "CauldronCakeCollection",
        "WizardCardInvItem", "ChallengeStarInvItem", "Creatures", "PatronumSpell",
        "Actor", "Pawn", "PlayerController",
    };
    u32 clss[11];
    uo_find_classes(cls_names, clss, 11);
    g_cls_inv_coll = clss[0];
    g_cls_beans = clss[1];
    g_cls_pasties = clss[2];
    g_cls_cakes = clss[3];
    g_cls_wcard = clss[4];
    g_cls_cstar = clss[5];
    g_cls_creatures = clss[6];
    g_cls_patronum = clss[7];
    u32 actor = clss[8];
    u32 pawn_cls = clss[9];
    g_pc_cls = clss[10];

    if (g_cls_patronum && !uo_find_prop(g_cls_patronum, "fTimeChargingSoFar", &g_p_patronum_t))
        g_p_patronum_t.offset = 0;
    if (g_cls_inv_coll && !uo_find_prop(g_cls_inv_coll, "iNumItems", &g_p_inum))
        g_p_inum.offset = 0;
    if (pawn_cls && !uo_find_prop(pawn_cls, "nextPawn", &g_p_next_pawn))
        g_p_next_pawn.offset = 0;
    if (actor) {
        if (!uo_find_prop(actor, "Location", &g_p_loc))
            g_p_loc.offset = 0;
        if (!uo_find_prop(actor, "Velocity", &g_p_vel))
            g_p_vel.offset = 0;
        if (!uo_find_prop(actor, "Physics", &g_p_phys))
            g_p_phys.offset = 0;
        if (!uo_find_prop(actor, "Level", &g_p_level))
            g_p_level.offset = 0;
        if (!uo_find_prop(actor, "Inventory", &g_p_inv))
            g_p_inv.offset = 0;
    }
    g_names_ready = 1;
}

static int is_creature_hit_state(s32 st)
{
    if (st < 0)
        return 0;
    for (int i = 0; i < 7; i++)
        if (g_fn_creature_hit[i] >= 0 && st == g_fn_creature_hit[i])
            return 1;
    return 0;
}

// ---------------------------------------------------------------- инвентарь HP3 (O(1) чтение кешированных коллекций)
// Level.InventoryCarrierPawn.Inventory: JellybeanCollection, PumpkinPastyCollection, CauldronCakeCollection
// (подклассы KWInventoryCollection с iNumItems), плюс узлы WizardCardInvItem / ChallengeStarInvItem.
static u32 g_inv_carrier;
static u32 g_inv_beans, g_inv_pasties, g_inv_cakes;
static int g_inv_cards_cnt, g_inv_stars_cnt;
static int g_inv_snap;
static int g_prev_beans, g_prev_pasties, g_prev_cakes, g_prev_cards, g_prev_stars;

static void inv_reset(void)
{
    g_inv_carrier = g_inv_beans = g_inv_pasties = g_inv_cakes = 0;
    g_inv_cards_cnt = g_inv_stars_cnt = 0;
    g_inv_snap = 0;
}

static void inv_refresh_ptrs(u32 carrier)
{
    g_inv_carrier = carrier;
    g_inv_beans = g_inv_pasties = g_inv_cakes = 0;
    int cards = 0, stars = 0;
    if (!alive(carrier) || !g_p_inv.offset)
        return;
    u32 node = rd32(g_mem, carrier + g_p_inv.offset);
    for (int step = 0; alive(node) && step < 128; step++) {
        if (g_cls_beans && uo_is_a_class(node, g_cls_beans))
            g_inv_beans = node;
        else if (g_cls_pasties && uo_is_a_class(node, g_cls_pasties))
            g_inv_pasties = node;
        else if (g_cls_cakes && uo_is_a_class(node, g_cls_cakes))
            g_inv_cakes = node;
        else if (g_cls_wcard && uo_is_a_class(node, g_cls_wcard))
            cards += (g_p_inum.offset && g_cls_inv_coll && uo_is_a_class(node, g_cls_inv_coll))
                         ? (int)rd32(g_mem, node + g_p_inum.offset)
                         : 1;
        else if (g_cls_cstar && uo_is_a_class(node, g_cls_cstar))
            stars += (g_p_inum.offset && g_cls_inv_coll && uo_is_a_class(node, g_cls_inv_coll))
                         ? (int)rd32(g_mem, node + g_p_inum.offset)
                         : 1;
        node = rd32(g_mem, node + g_p_inv.offset);
    }
    g_inv_cards_cnt = cards;
    g_inv_stars_cnt = stars;
}

static int inv_read_item(u32 *slot)
{
    if (!*slot || !g_p_inum.offset)
        return 0;
    if (!alive(*slot)) {
        *slot = 0;
        return 0;
    }
    return (int)rd32(g_mem, *slot + g_p_inum.offset);
}

static void inv_frame(u32 level, int emit_allowed)
{
    if (!alive(level) || !g_p_inv_carrier.offset)
        return;
    u32 carrier = rd32(g_mem, level + g_p_inv_carrier.offset);
    if (!alive(carrier))
        return;
    if (carrier != g_inv_carrier) {
        inv_refresh_ptrs(carrier);
        g_inv_snap = 0;
    } else if (g_frames % 60 == 2) {
        inv_refresh_ptrs(carrier);
    }
    int beans = inv_read_item(&g_inv_beans);
    int pasties = inv_read_item(&g_inv_pasties);
    int cakes = inv_read_item(&g_inv_cakes);
    int cards = g_inv_cards_cnt;
    int stars = g_inv_stars_cnt;

    if (!g_inv_snap || g_map_frames <= 5 || !emit_allowed) {
        g_prev_beans = beans;
        g_prev_pasties = pasties;
        g_prev_cakes = cakes;
        g_prev_cards = cards;
        g_prev_stars = stars;
        g_inv_snap = 1;
        return;
    }
    if (beans > g_prev_beans) {
        int d = beans - g_prev_beans;
        int burst = d >= 5;
        snx_rumble_ev ev = {
            .kind = SNX_RMB_PICKUP,
            .amp_low = burst ? 0.14f : 0.08f,
            .amp_high = burst ? 0.34f : 0.24f,
            .freq_low = 210.0f,
            .freq_high = 420.0f,
            .attack_ms = 0,
            .hold_ms = burst ? 15u : 10u,
            .decay_ms = burst ? 35u : 25u,
        };
        if (g_log)
            fprintf(stderr, "[rumble] beans +%d (total %d)\n", d, beans);
        emit_ev(&ev);
    }
    if (pasties > g_prev_pasties || cakes > g_prev_cakes) {
        snx_rumble_ev ev = {
            .kind = SNX_RMB_PICKUP,
            .amp_low = 0.12f,
            .amp_high = 0.28f,
            .freq_low = 180.0f,
            .freq_high = 380.0f,
            .attack_ms = 0,
            .hold_ms = 12,
            .decay_ms = 30,
        };
        if (g_log)
            fprintf(stderr, "[rumble] treat pickup (pasties %d, cakes %d)\n", pasties, cakes);
        emit_ev(&ev);
    }
    if (cards > g_prev_cards || stars > g_prev_stars) {
        snx_rumble_ev ev = {
            .kind = SNX_RMB_PICKUP,
            .amp_low = 0.32f,
            .amp_high = 0.44f,
            .freq_low = 135.0f,
            .freq_high = 330.0f,
            .attack_ms = 12,
            .hold_ms = 40,
            .decay_ms = 90,
        };
        if (g_log)
            fprintf(stderr, "[rumble] collectible (cards %d, shields %d)\n", cards, stars);
        emit_ev(&ev);
    }
    g_prev_beans = beans;
    g_prev_pasties = pasties;
    g_prev_cakes = cakes;
    g_prev_cards = cards;
    g_prev_stars = stars;
}

// ---------------------------------------------------------------- попадания заклинаний по существам (Creatures)
// Обходим только LevelInfo.PawnList -> Pawn.nextPawn (~5..30 пешек уровня) без сканирования GObjObjects!
#define HIT_RADIUS 1400.0f  // UU: дальность попадания заклинаний HP3
#define MAX_TGT 128
#define KIND_CACHE_N 512u

typedef struct {
    u32 obj;
    s32 last_state;
    float last_hp;
    u8 last_kb;
} creature_tgt;

static creature_tgt g_tgt[MAX_TGT];
static int g_ntgt, g_cr_ready;
static uo_prop g_cr_hp, g_cr_kb;
static struct {
    u32 cls;
    s8 is_creature;
} g_cr_cache[KIND_CACHE_N];

static void hits_reset(void)
{
    g_ntgt = 0;
    g_cr_ready = 0;
    memset(g_cr_cache, 0, sizeof g_cr_cache);
}

static int hits_init(void)
{
    if (!g_p_loc.offset || !g_cls_creatures)
        return 0;
    if (!uo_find_prop(g_cls_creatures, "Health", &g_cr_hp))
        g_cr_hp.offset = 0;
    if (!uo_find_prop(g_cls_creatures, "bIsDoingKnockBack", &g_cr_kb))
        g_cr_kb.offset = 0;
    return 1;
}

static int is_creature_obj(u32 o)
{
    u32 cls = uo_class(o);
    unsigned h = (cls * 0x9E3779B1u) >> 23;  // 9 бит: KIND_CACHE_N (512)
    if (g_cr_cache[h].cls == cls)
        return g_cr_cache[h].is_creature;
    s8 is_cr = (s8)uo_is_a_class(o, g_cls_creatures);
    g_cr_cache[h].cls = cls;
    g_cr_cache[h].is_creature = is_cr;
    return is_cr;
}

static float dist2(u32 a, u32 b)
{
    float d2 = 0.0f;
    for (int i = 0; i < 3; i++) {
        float d = rdf32(g_mem, a + g_p_loc.offset + 4u * (u32)i) - rdf32(g_mem, b + g_p_loc.offset + 4u * (u32)i);
        d2 += d * d;
    }
    return d2;
}

static void hits_try_add(u32 o)
{
    if (!o || g_ntgt == MAX_TGT || !is_creature_obj(o))
        return;
    for (int i = 0; i < g_ntgt; i++)
        if (g_tgt[i].obj == o)
            return;
    float hp = g_cr_hp.offset ? rdf32(g_mem, o + g_cr_hp.offset) : 0.0f;
    u8 kb = (u8)prop_bool(o, &g_cr_kb);
    g_tgt[g_ntgt++] = (creature_tgt){o, uo_state_fname(o), hp, kb};
}

static void hits_scan_pawn_list(u32 level)
{
    if (!alive(level) || !g_p_pawn_list.offset || !g_p_next_pawn.offset)
        return;
    // Обновляем список существ по связному списку LevelInfo.PawnList (~5..30 пешек) раз в 8 кадров
    if ((g_frames & 7u) != 0u && g_ntgt > 0)
        return;
    u32 p = rd32(g_mem, level + g_p_pawn_list.offset);
    for (int step = 0; alive(p) && step < 128; step++) {
        hits_try_add(p);
        p = rd32(g_mem, p + g_p_next_pawn.offset);
    }
}

static void hits_frame(u32 level, u32 pawn, int allow_enemy, float fwd_x, float fwd_y, int has_fwd)
{
    if (!g_cr_ready) {
        if (g_frames % 60 != 1)
            return;
        if (!(g_cr_ready = hits_init()))
            return;
    }
    hits_scan_pawn_list(level);
    int hit_test_fired = 0;
    if (g_hit_test_at >= 0.0 && (double)(rt_ticks_ns() - g_start_ns) / 1e9 >= g_hit_test_at) {
        int best = -1;
        float bd = HIT_RADIUS * HIT_RADIUS;
        for (int i = 0; i < g_ntgt; i++) {
            float d = alive(g_tgt[i].obj) && g_tgt[i].obj != pawn ? dist2(g_tgt[i].obj, pawn) : bd;
            if (d < bd)
                bd = d, best = i;
        }
        if (best >= 0 && g_cr_kb.offset && g_cr_kb.bitmask) {
            g_hit_test_at = -1.0;
            hit_test_fired = 1;
            u32 o = g_tgt[best].obj;
            wr32(g_mem, o + g_cr_kb.offset, rd32(g_mem, o + g_cr_kb.offset) | g_cr_kb.bitmask);
            fprintf(stderr, "[rumble] SNX_RUMBLE_HIT_TEST: %s knockback flag set\n", uo_name(o));
        }
    }
    int hits = 0;
    float hx = rdf32(g_mem, pawn + g_p_loc.offset);
    float hy = rdf32(g_mem, pawn + g_p_loc.offset + 4u);
    float pan_sum = 0.0f;
    int pan_cnt = 0;
    for (int i = 0; i < g_ntgt;) {
        creature_tgt *t = &g_tgt[i];
        if (!alive(t->obj)) {
            *t = g_tgt[--g_ntgt];
            continue;
        }
        s32 st = uo_state_fname(t->obj);
        float hp = g_cr_hp.offset ? rdf32(g_mem, t->obj + g_cr_hp.offset) : 0.0f;
        u8 kb = (u8)prop_bool(t->obj, &g_cr_kb);
        int state_hit = (st != t->last_state && is_creature_hit_state(st));
        int kb_hit = (kb && !t->last_kb);
        int hp_hit = (g_cr_hp.offset && isfinite(t->last_hp) && isfinite(hp) && t->last_hp > 0.0f &&
                      (t->last_hp - hp) >= 1.0f);
        if ((state_hit || kb_hit || hp_hit) && t->obj != pawn &&
            dist2(t->obj, pawn) < HIT_RADIUS * HIT_RADIUS && (allow_enemy || hit_test_fired)) {
            hits++;
            if (has_fwd) {
                float tx = rdf32(g_mem, t->obj + g_p_loc.offset);
                float ty = rdf32(g_mem, t->obj + g_p_loc.offset + 4u);
                pan_sum += (float)game_rumble_stereo_pan(hx, hy, tx, ty, fwd_x, fwd_y);
                pan_cnt++;
            }
            if (g_log)
                fprintf(stderr, "[rumble] spell hit %s\n", uo_name(t->obj));
        }
        t->last_state = st;
        t->last_hp = hp;
        t->last_kb = kb;
        i++;
    }
    s8 pan = pan_cnt > 0 ? (s8)lroundf(pan_sum / (float)pan_cnt) : 0;
    snx_rumble_ev ev;
    if (game_rumble_from_hits_ev(hits, 0, 0, pan, &ev))
        emit_ev(&ev);
}

// ---------------------------------------------------------------- поиск контроллера и кеш классов

static u32 find_local_pc(void)
{
    if (!g_pc_cls)
        g_pc_cls = uo_find_class("PlayerController");
    if (!g_pc_cls || !uo_find_prop(g_pc_cls, "Player", &g_p_player) || !uo_find_prop(g_pc_cls, "Pawn", &g_p_pawn))
        return 0;
    if (!uo_find_prop(g_pc_cls, "myHUD", &g_p_myhud))
        g_p_myhud.offset = 0;
    for (u32 i = 0, n = uo_count(); i < n; i++) {
        u32 o = uo_at(i);
        if (o && uo_is_a_class(o, g_pc_cls) && rd32(g_mem, o + g_p_player.offset))
            return o;
    }
    return 0;
}

static void cam_bind(u32 cam)
{
    u32 cls = uo_class(cam);
    if (cls == g_cam_cls)
        return;
    g_cam_cls = cls;
    g_cam_ok = uo_find_prop(cls, "CameraMode", &g_p_cam_mode);
    if (!uo_find_prop(cls, "SimpleShakeTime", &g_p_ss_time))
        g_p_ss_time.offset = 0;
    if (!uo_find_prop(cls, "SimpleShakeTotalTime", &g_p_ss_total))
        g_p_ss_total.offset = 0;
    if (!uo_find_prop(cls, "SimpleShakeMag", &g_p_ss_mag))
        g_p_ss_mag.offset = 0;
    if (!uo_find_prop(cls, "SimpleShakeDecayTime", &g_p_ss_decay))
        g_p_ss_decay.offset = 0;
    if (!uo_find_prop(cls, "ShakeOffset", &g_p_sh_off))
        g_p_sh_off.offset = 0;
    if (!uo_find_prop(cls, "ShakeOffsetTime", &g_p_sh_off_time))
        g_p_sh_off_time.offset = 0;
    if (!uo_find_prop(cls, "MaxShakeRoll", &g_p_sh_roll_max))
        g_p_sh_roll_max.offset = 0;
    if (!uo_find_prop(cls, "ShakeRollTime", &g_p_sh_roll_time))
        g_p_sh_roll_time.offset = 0;
    if (!uo_find_prop(cls, "bDoTrainShake", &g_p_train_on))
        g_p_train_on.offset = 0;
    if (!uo_find_prop(cls, "fTrainRoll", &g_p_train_roll))
        g_p_train_roll.offset = 0;
    if (!uo_find_prop(cls, "vForward", &g_p_vforward))
        g_p_vforward.offset = 0;
}

static void read_hud_flags(u32 pc, int *out_cut, int *out_loading)
{
    *out_cut = 0;
    *out_loading = 0;
    if (!g_p_myhud.offset)
        return;
    u32 hud = rd32(g_mem, pc + g_p_myhud.offset);
    if (!alive(hud))
        return;
    u32 hcls = uo_class(hud);
    if (hcls != g_hud_cls) {
        g_hud_cls = hcls;
        if (!uo_find_prop(hcls, "CutTextController", &g_p_cut_ctrl))
            g_p_cut_ctrl.offset = 0;
        if (!uo_find_prop(hcls, "bShowLoading", &g_p_show_loading))
            g_p_show_loading.offset = 0;
    }
    *out_loading = prop_bool(hud, &g_p_show_loading);
    if (!g_p_cut_ctrl.offset)
        return;
    u32 ctc = rd32(g_mem, hud + g_p_cut_ctrl.offset);
    if (!alive(ctc))
        return;
    u32 ccls = uo_class(ctc);
    if (ccls != g_cut_cls) {
        g_cut_cls = ccls;
        if (!uo_find_prop(ccls, "bCutSceneInProgress", &g_p_cut_prog))
            g_p_cut_prog.offset = 0;
    }
    *out_cut = prop_bool(ctc, &g_p_cut_prog);
}

static void level_bind(u32 level)
{
    u32 lcls = uo_class(level);
    if (lcls == g_lvl_cls)
        return;
    g_lvl_cls = lcls;
    if (!uo_find_prop(lcls, "Pauser", &g_p_pauser))
        g_p_pauser.offset = 0;
    if (!uo_find_prop(lcls, "bInSpecialPauseMode", &g_p_spec_pause))
        g_p_spec_pause.offset = 0;
    if (!uo_find_prop(lcls, "InventoryCarrierPawn", &g_p_inv_carrier))
        g_p_inv_carrier.offset = 0;
    if (!uo_find_prop(lcls, "PawnList", &g_p_pawn_list))
        g_p_pawn_list.offset = 0;
}

static void wand_bind(u32 wand)
{
    u32 wcls = uo_class(wand);
    if (wcls == g_wand_cls)
        return;
    g_wand_cls = wcls;
    if (!uo_find_prop(wcls, "LastCastedSpell", &g_p_last_spell))
        g_p_last_spell.offset = 0;
    if (!uo_find_prop(wcls, "currentSpell", &g_p_cur_spell))
        g_p_cur_spell.offset = 0;
}

static void cam_shake_frame(u32 cam)
{
    float ss_t = g_p_ss_time.offset ? rdf32(g_mem, cam + g_p_ss_time.offset) : 0.0f;
    float ss_tot = g_p_ss_total.offset ? rdf32(g_mem, cam + g_p_ss_total.offset) : 0.0f;
    float ss_mag = g_p_ss_mag.offset ? rdf32(g_mem, cam + g_p_ss_mag.offset) : 0.0f;
    float ss_dec = g_p_ss_decay.offset ? rdf32(g_mem, cam + g_p_ss_decay.offset) : 0.0f;
    float ox = 0.0f, oy = 0.0f, oz = 0.0f, ot = 0.0f;
    if (g_p_sh_off.offset && g_p_sh_off_time.offset) {
        ot = rdf32(g_mem, cam + g_p_sh_off_time.offset);
        if (ot > 0.0f) {
            ox = rdf32(g_mem, cam + g_p_sh_off.offset);
            oy = rdf32(g_mem, cam + g_p_sh_off.offset + 4u);
            oz = rdf32(g_mem, cam + g_p_sh_off.offset + 8u);
        }
    }
    float rm = g_p_sh_roll_max.offset ? rdf32(g_mem, cam + g_p_sh_roll_max.offset) : 0.0f;
    float rt = g_p_sh_roll_time.offset ? rdf32(g_mem, cam + g_p_sh_roll_time.offset) : 0.0f;
    int tr_on = prop_bool(cam, &g_p_train_on);
    float tr_r = (tr_on && g_p_train_roll.offset) ? rdf32(g_mem, cam + g_p_train_roll.offset) : 0.0f;

    float s = game_rumble_cam_shake_amp(ss_t, ss_tot, ss_mag, ss_dec, ox, oy, oz, ot, rm, rt, tr_on, tr_r);
    if (s > 0.01f) {
        snx_rumble_ev ev = {
            .kind = SNX_RMB_CONT_SHAKE,
            .flags = SNX_RMB_FLAG_CONT,
            .pan = 0,
            .amp_low = clampf(s * 0.85f, 0.0f, 1.0f),
            .amp_high = clampf(s * 0.45f, 0.0f, 1.0f),
            .freq_low = 95.0f - 40.0f * s,
            .freq_high = 210.0f - 60.0f * s,
            .attack_ms = 0,
            .hold_ms = 80,
            .decay_ms = 60,
        };
        emit_ev(&ev);
    }
}

void game_rumble_frame(void)
{
    if (g_log < 0) {
        g_log = getenv("SNX_LOG_RUMBLE") != NULL;
        const char *t = getenv("SNX_RUMBLE_TEST");
        g_test_at = t ? atof(t) : -1.0;
        t = getenv("SNX_RUMBLE_HIT_TEST");
        g_hit_test_at = t ? atof(t) : -1.0;
        g_start_ns = rt_ticks_ns();
    }
    if ((!hle_rumble_ev_hook && !hle_rumble_hook) || !uo_init())
        return;
    g_frames++;
    g_map_frames++;
    u32 ep = __atomic_load_n(&rt_gc_epoch, __ATOMIC_RELAXED);
    if (ep != g_epoch) {
        g_epoch = ep;
        g_map_frames = 0;
        g_pc = g_pawn = g_pawn_cls = g_kw_cls = g_cam_cls = g_hud_cls = g_cut_cls = g_lvl_cls = g_wand_cls = 0;
        g_names_ready = g_cam_ok = 0;
        g_resync = 1;
        inv_reset();
        hits_reset();
        atomic_store_explicit(&g_in_cutscene_pub, 0, memory_order_relaxed);
    }
    names_init();

    if (g_pc && (g_frames % 120 == 0) && (!alive(g_pc) || !rd32(g_mem, g_pc + g_p_player.offset)))
        g_pc = g_pawn = 0;
    if (!g_pc && g_frames % 60 == 1)
        g_pc = find_local_pc();
    if (!g_pc) {
        atomic_store_explicit(&g_in_cutscene_pub, 0, memory_order_relaxed);
        return;
    }

    // Свойства HPHeroController / KWHeroController
    u32 pc_cls = uo_class(g_pc);
    if (pc_cls != g_kw_cls) {
        g_kw_cls = pc_cls;
        if (!uo_find_prop(pc_cls, "KWPawn", &g_p_kwpawn))
            g_p_kwpawn.offset = 0;
        if (!uo_find_prop(pc_cls, "Camera", &g_p_cam))
            g_p_cam.offset = 0;
        if (!uo_find_prop(pc_cls, "bDoingCutScene", &g_p_doing_cut))
            g_p_doing_cut.offset = 0;
        hp_bind(pc_cls, "bFlap", &g_p_flap);
        hp_bind(pc_cls, "bStillPulling", &g_p_pulling);
    }

    // Проверка паузы (меню, LevelInfo.Pauser / bInSpecialPauseMode)
    u32 level = g_p_level.offset ? rd32(g_mem, g_pc + g_p_level.offset) : 0;
    int lvl_paused = 0;
    if (alive(level)) {
        level_bind(level);
        if (g_p_pauser.offset && rd32(g_mem, level + g_p_pauser.offset))
            lvl_paused = 1;
        if (prop_bool(level, &g_p_spec_pause))
            lvl_paused = 1;
    }
    int cut_hud = 0, show_loading = 0;
    read_hud_flags(g_pc, &cut_hud, &show_loading);
    int menu_open = game_menu_open(NULL);
    if (menu_open || lvl_paused || show_loading) {
        if (!g_was_paused)
            emit_stop_game();
        g_was_paused = 1;
        g_resync = 1;
        atomic_store_explicit(&g_in_cutscene_pub, 0, memory_order_relaxed);
        return;
    }
    if (g_was_paused) {
        g_was_paused = 0;
        g_resync = 1;
    }

    // Камера HPCam / BaseCam (режим, тряска, vForward для стерео-панорамы)
    u32 cam = g_p_cam.offset ? rd32(g_mem, g_pc + g_p_cam.offset) : 0;
    u8 cam_mode = 3;  // CM_Standard по умолчанию
    float fwd_x = 1.0f, fwd_y = 0.0f;
    int has_fwd = 0;
    if (alive(cam)) {
        cam_bind(cam);
        if (g_cam_ok)
            cam_mode = g_mem[cam + g_p_cam_mode.offset];
        if (g_p_vforward.offset) {
            fwd_x = rdf32(g_mem, cam + g_p_vforward.offset);
            fwd_y = rdf32(g_mem, cam + g_p_vforward.offset + 4u);
            has_fwd = isfinite(fwd_x) && isfinite(fwd_y);
        }
        if (cam_mode != 13)
            cam_shake_frame(cam);
    }

    // Пешка контроллера и определение катсцены
    u32 pc_pawn = rd32(g_mem, g_pc + g_p_pawn.offset);
    u32 kw_pawn = g_p_kwpawn.offset ? rd32(g_mem, g_pc + g_p_kwpawn.offset) : 0;
    u32 pawn = pc_pawn ? pc_pawn : kw_pawn;
    int is_menu_cam = (cam_mode == 13);
    int real_cutscene = !is_menu_cam && (cam_mode == 7 || cut_hud || prop_bool(g_pc, &g_p_doing_cut));
    int suppress_gameplay = real_cutscene || is_menu_cam || !pc_pawn;
    atomic_store_explicit(&g_in_cutscene_pub, real_cutscene ? 1 : 0, memory_order_relaxed);

    if (g_log && g_frames % 600 == 0) {
        fprintf(stderr, "[rumble] frame %u: pc %08x %s, pawn %08x %s, cam_mode %u, cut %d, tgts %d\n",
                g_frames, g_pc, uo_name(g_pc), pawn, uo_name(pawn), cam_mode, real_cutscene, g_ntgt);
    }

    inv_frame(level, !suppress_gameplay && !g_resync);

    if (suppress_gameplay || !alive(pawn)) {
        g_resync = 1;
        return;
    }

    // Кеш свойств класса пешки (Harry / Ron / Hermione / AviforPawn / LapiforPawn / Buckbeak)
    u32 cls = uo_class(pawn);
    if (cls != g_pawn_cls) {
        if (!uo_find_prop(cls, "Health", &g_p_health)) {
            g_pawn = 0;
            return;
        }
        g_has_max = uo_find_prop(cls, "MaxHealth", &g_p_max);
        if (!uo_find_prop(cls, "bDoingDoubleJump", &g_p_djump))
            g_p_djump.offset = 0;
        if (!uo_find_prop(cls, "bIsSliding", &g_p_sliding))
            g_p_sliding.offset = 0;
        if (!uo_find_prop(cls, "bIsDoingKnockBack", &g_p_knockback))
            g_p_knockback.offset = 0;
        if (!uo_find_prop(cls, "bJustCast", &g_p_just_cast))
            g_p_just_cast.offset = 0;
        if (!uo_find_prop(cls, "Wand", &g_p_wand))
            g_p_wand.offset = 0;
        hp_bind(cls, "HitSpongifyPad", &g_p_spongify);
        hp_bind(cls, "BouncePadHit", &g_p_bounce_pad);
        hp_bind(cls, "bWingFlap", &g_p_wing_flap);
        g_pawn_cls = cls;
        g_resync = 1;
    }

    float h = rdf32(g_mem, pawn + g_p_health.offset);
    float pawn_max = g_has_max ? rdf32(g_mem, pawn + g_p_max.offset) : 100.0f;
    float max_hp = game_rumble_max_health(-1, 0, pawn_max);
    u8 cur_phys = g_p_phys.offset ? g_mem[pawn + g_p_phys.offset] : 1u;
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    if (g_p_vel.offset) {
        vx = rdf32(g_mem, pawn + g_p_vel.offset);
        vy = rdf32(g_mem, pawn + g_p_vel.offset + 4u);
        vz = rdf32(g_mem, pawn + g_p_vel.offset + 8u);
    }
    s32 cur_state = uo_state_fname(pawn);
    s32 pc_state = uo_state_fname(g_pc);
    int djump_now = prop_bool(pawn, &g_p_djump);
    int sliding_now = prop_bool(pawn, &g_p_sliding);
    int kb_now = prop_bool(pawn, &g_p_knockback);
    int spongify_now = hp_truthy(pawn, &g_p_spongify);
    int bounce_now = hp_truthy(pawn, &g_p_bounce_pad);
    int flap_now = hp_truthy(pawn, &g_p_wing_flap) || hp_truthy(g_pc, &g_p_flap);
    int pulling_now = hp_truthy(g_pc, &g_p_pulling);
    int just_cast_now = prop_bool(pawn, &g_p_just_cast);

    // Палочка героя (WeaponWand)
    u32 wand = g_p_wand.offset ? rd32(g_mem, pawn + g_p_wand.offset) : 0;
    u32 last_spell = 0, cur_spell = 0;
    s32 wand_state = -1;
    if (alive(wand)) {
        wand_bind(wand);
        if (g_p_last_spell.offset)
            last_spell = rd32(g_mem, wand + g_p_last_spell.offset);
        if (g_p_cur_spell.offset)
            cur_spell = rd32(g_mem, wand + g_p_cur_spell.offset);
        wand_state = uo_state_fname(wand);
    }

    if (pawn != g_pawn || g_resync) {
        if (g_log && pawn != g_pawn)
            fprintf(stderr, "[rumble] player pawn %s health %.1f/%.1f\n", uo_name(pawn), h, max_hp);
        g_pawn = pawn;
        g_health = h;
        g_prev_phys = cur_phys;
        g_min_vz = 0.0f;
        g_prev_djump = djump_now;
        g_prev_spongify = spongify_now;
        g_prev_bounce = bounce_now;
        g_prev_kb = kb_now;
        g_prev_flap = flap_now;
        g_prev_just_cast = just_cast_now;
        g_prev_state = cur_state;
        g_prev_wand_state = wand_state;
        g_prev_last_spell = last_spell;
        g_cast_cd = 0;
        g_cast_grace = 0;
        g_resync = 0;
        return;
    }

    if (g_cast_cd > 0)
        g_cast_cd--;
    if (g_cast_grace > 0)
        g_cast_grace--;

    // 1. Заклинания: выстрел палочки (bJustCast / LastCastedSpell / StateCast / WeaponWand.StateFiring) и зарядка
    int cast_fired = (just_cast_now && !g_prev_just_cast) ||
                     (last_spell && last_spell != g_prev_last_spell) ||
                     (g_fn_cast >= 0 && cur_state == g_fn_cast && g_prev_state != g_fn_cast) ||
                     (g_fn_firing >= 0 && wand_state == g_fn_firing && g_prev_wand_state != g_fn_firing);
    if (cast_fired) {
        g_cast_grace = 75;  // ~1,25 с окна полёта снаряда до попадания в существо
        if (g_cast_cd == 0) {
            g_cast_cd = 4;
            snx_rumble_ev cev = {
                .kind = SNX_RMB_JUMP,
                .amp_low = 0.22f,
                .amp_high = 0.36f,
                .freq_low = 130.0f,
                .freq_high = 290.0f,
                .attack_ms = 0,
                .hold_ms = 18,
                .decay_ms = 45,
            };
            if (g_log)
                fprintf(stderr, "[rumble] spell cast\n");
            emit_ev(&cev);
        }
    }
    int is_casting = (g_fn_casting >= 0 && cur_state == g_fn_casting);
    if (is_casting)
        g_cast_grace = g_cast_grace < 20 ? 20 : g_cast_grace;
    if (alive(cur_spell) && (is_casting || (g_fn_charge >= 0 && uo_state_fname(cur_spell) == g_fn_charge))) {
        float charge_t = 0.25f;
        if (g_cls_patronum && g_p_patronum_t.offset && uo_is_a_class(cur_spell, g_cls_patronum)) {
            float pt = rdf32(g_mem, cur_spell + g_p_patronum_t.offset);
            if (isfinite(pt) && pt > 0.0f)
                charge_t = clampf(pt / 1.5f, 0.0f, 1.0f);
        }
        float a = 0.04f + 0.10f * charge_t;
        snx_rumble_ev hev = {
            .kind = SNX_RMB_CONT_SLIDE,
            .flags = SNX_RMB_FLAG_CONT,
            .amp_low = a * 0.65f,
            .amp_high = a,
            .freq_low = 120.0f + 50.0f * charge_t,
            .freq_high = 270.0f + 90.0f * charge_t,
            .attack_ms = 0,
            .hold_ms = 80,
            .decay_ms = 50,
        };
        emit_ev(&hev);
    }

    // 2. Попадания по существам-врагам (Creatures / BossPawn / DementorBoss / MonsterBook и т. д.)
    int in_boss = (g_fn_boss_enc >= 0 && pc_state == g_fn_boss_enc) ||
                  (g_fn_dementor_enc >= 0 && pc_state == g_fn_dementor_enc);
    hits_frame(level, pawn, g_cast_grace > 0 || in_boss, fwd_x, fwd_y, has_fwd);

    // Отладочный тест урона (SNX_RUMBLE_TEST)
    if (g_test_at >= 0.0 && (double)(rt_ticks_ns() - g_start_ns) / 1e9 >= g_test_at && h > 0.0f) {
        g_test_at = -1.0;
        h -= max_hp * 0.25f;
        wrf32(g_mem, pawn + g_p_health.offset, h);
        fprintf(stderr, "[rumble] SNX_RUMBLE_TEST: health -> %.1f of %.1f\n", h, max_hp);
    }

    // 3. Здоровье: урон / гибель / лечение (ChocolateFrog) и нокбэк (bIsDoingKnockBack)
    snx_rumble_ev ev;
    int dmg_fired = 0;
    if (game_rumble_from_health_ev(g_health, h, max_hp, 0, &ev)) {
        if (ev.kind == SNX_RMB_DAMAGE || ev.kind == SNX_RMB_DEATH)
            dmg_fired = 1;
        if (g_log)
            fprintf(stderr, "[rumble] health %.1f -> %.1f of %.1f (kind %u)\n", g_health, h, max_hp, ev.kind);
        emit_ev(&ev);
    }
    if (!dmg_fired && ((kb_now && !g_prev_kb) ||
                       (cur_state >= 0 && cur_state != g_prev_state &&
                        ((g_fn_hero_dying >= 0 && cur_state == g_fn_hero_dying) ||
                         (g_fn_dementor_collapse >= 0 && cur_state == g_fn_dementor_collapse))))) {
        snx_rumble_ev kev = {
            .kind = SNX_RMB_DAMAGE,
            .amp_low = 0.55f,
            .amp_high = 0.45f,
            .freq_low = 75.0f,
            .freq_high = 165.0f,
            .attack_ms = 0,
            .hold_ms = 45,
            .decay_ms = 120,
        };
        emit_ev(&kev);
    }

    // 4. Падение, приземление и Spongify / BouncePad
    if (cur_phys == 2u /* PHYS_Falling */) {
        if (isfinite(vz) && vz < g_min_vz)
            g_min_vz = vz;
    } else if (g_prev_phys == 2u && cur_phys == 1u /* PHYS_Walking */) {
        if (!spongify_now && !bounce_now && game_rumble_from_landing(g_min_vz, 0, &ev)) {
            if (g_log)
                fprintf(stderr, "[rumble] land vz=%.0f\n", g_min_vz);
            emit_ev(&ev);
        }
        g_min_vz = 0.0f;
    } else {
        g_min_vz = 0.0f;
    }
    if ((spongify_now && !g_prev_spongify) || (bounce_now && !g_prev_bounce)) {
        snx_rumble_ev bev = {
            .kind = SNX_RMB_LAND,
            .amp_low = 0.28f,
            .amp_high = 0.36f,
            .freq_low = 115.0f,
            .freq_high = 265.0f,
            .attack_ms = 0,
            .hold_ms = 22,
            .decay_ms = 75,
        };
        if (g_log)
            fprintf(stderr, "[rumble] spongify / bounce pad\n");
        emit_ev(&bev);
    }

    // 5. Двойной прыжок, взмах крыльев (AviforPawn / Buckbeak) и вход в воду (Physics == 3)
    if (djump_now && !g_prev_djump) {
        snx_rumble_ev jev = {
            .kind = SNX_RMB_JUMP,
            .amp_low = 0.20f,
            .amp_high = 0.28f,
            .freq_low = 145.0f,
            .freq_high = 290.0f,
            .attack_ms = 0,
            .hold_ms = 15,
            .decay_ms = 35,
        };
        emit_ev(&jev);
    }
    if (flap_now && !g_prev_flap) {
        snx_rumble_ev fev = {
            .kind = SNX_RMB_JUMP,
            .amp_low = 0.18f,
            .amp_high = 0.22f,
            .freq_low = 95.0f,
            .freq_high = 210.0f,
            .attack_ms = 8,
            .hold_ms = 20,
            .decay_ms = 45,
        };
        emit_ev(&fev);
    }
    if (cur_phys == 3u /* PHYS_Swimming */ && g_prev_phys != 3u) {
        snx_rumble_ev wev = {
            .kind = SNX_RMB_LAND,
            .amp_low = 0.22f,
            .amp_high = 0.30f,
            .freq_low = 90.0f,
            .freq_high = 220.0f,
            .attack_ms = 10,
            .hold_ms = 20,
            .decay_ms = 55,
        };
        emit_ev(&wev);
    }

    // 6. Скольжение (Glacius-горки) и натяжение Carpe Retractum (непрерывный канал)
    if (sliding_now && cur_phys == 1u && isfinite(vx) && isfinite(vy)) {
        float spd = hypotf(vx, vy);
        if (spd > 250.0f) {
            float t = clampf((spd - 250.0f) / 1200.0f, 0.0f, 1.0f);
            float a = 0.04f + 0.10f * t;
            snx_rumble_ev sev = {
                .kind = SNX_RMB_CONT_SLIDE,
                .flags = SNX_RMB_FLAG_CONT,
                .amp_low = a * 0.70f,
                .amp_high = a,
                .freq_low = 135.0f,
                .freq_high = 295.0f,
                .attack_ms = 0,
                .hold_ms = 80,
                .decay_ms = 50,
            };
            emit_ev(&sev);
        }
    } else if (pulling_now) {
        snx_rumble_ev pev = {
            .kind = SNX_RMB_CONT_SLIDE,
            .flags = SNX_RMB_FLAG_CONT,
            .amp_low = 0.12f,
            .amp_high = 0.16f,
            .freq_low = 110.0f,
            .freq_high = 240.0f,
            .attack_ms = 0,
            .hold_ms = 80,
            .decay_ms = 50,
        };
        emit_ev(&pev);
    }

    // 7. Способности управляемых существ (AviforPawn.StateFlameshoot, LapiforPawn.stateDig/stateJump)
    if (cur_state >= 0 && cur_state != g_prev_state) {
        if (g_fn_flameshoot >= 0 && cur_state == g_fn_flameshoot) {
            g_cast_grace = 60;
            snx_rumble_ev bev = {
                .kind = SNX_RMB_SLAM,
                .amp_low = 0.45f,
                .amp_high = 0.48f,
                .freq_low = 100.0f,
                .freq_high = 250.0f,
                .attack_ms = 10,
                .hold_ms = 35,
                .decay_ms = 80,
            };
            emit_ev(&bev);
        } else if ((g_fn_dig >= 0 && cur_state == g_fn_dig) || (g_fn_jump >= 0 && cur_state == g_fn_jump)) {
            snx_rumble_ev bev = {
                .kind = SNX_RMB_JUMP,
                .amp_low = 0.18f,
                .amp_high = 0.28f,
                .freq_low = 150.0f,
                .freq_high = 310.0f,
                .attack_ms = 0,
                .hold_ms = 14,
                .decay_ms = 35,
            };
            emit_ev(&bev);
        }
    }

    g_health = h;
    g_prev_phys = cur_phys;
    g_prev_djump = djump_now;
    g_prev_spongify = spongify_now;
    g_prev_bounce = bounce_now;
    g_prev_kb = kb_now;
    g_prev_flap = flap_now;
    g_prev_just_cast = just_cast_now;
    g_prev_state = cur_state;
    g_prev_wand_state = wand_state;
    g_prev_last_spell = last_spell;
}
