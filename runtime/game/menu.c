// Меню игры HP3NX для ввода хоста (см. menu.h). GUI игры — UE2 GUI (HGame.HPGUIController -> KWGUIController ->
// GUIController): держит ActivePage; страница — GUIMultiComponent со списком Controls; у GUIComponent есть bVisible,
// bAcceptsInput, MenuState (0 — Blurry, 1 — Watched, 2 — Focused, 4 — Disabled) и Bounds[4] в пикселях заднего буфера.
//
// Особенности HP3 (проверено по байткоду HGame.u / kwGame.u / GUI.u и дампу SNX_UO_DUMP):
// - Runtime-имена сабобъектов в Transient — автогенерируемые (GUIButton0, GUIGFXButton9...), поэтому кнопки и
//   панели на страницах резолвятся по точным UProperty-полям страницы (ButtonStats..buttonOptions, ButtonBack,
//   btnBack, btnNo, btnCancel, btnResume, btnOk, decoy, btnLoadMask, btnInput/btnSndVid/btnAdvanced, cbResolution,
//   btnKeyForward..btnReset и т. д.), кешируемым один раз при открытии страницы (0 сканов в геймплее).
// - Все страницы 4:3 (800x600). Реальные кнопки на HPPageFrontend (*Mask), HPPageLoadLevel (btnLevel0..9),
//   HPPageQuit/Exit/Overwrite/FinalExam (StyleName="HPSolidBoxNoFocus") и Tab_Cards* работают от наведения мыши
//   (MSAT_Watched -> OnWatch: Frontend_OnWatch, LoadLevel_OnWatch, RollOverSound, lblHint). Поэтому на GM_BUTTON
//   мы НЕ вызываем SetFocus (который блокирует переход 0->1 и OnWatch!), а наводим MouseX/Y + bForceMouseCheck=1
//   и рисуем аккуратную золотую хогвартскую рамку фокуса в game_menu_draw_overlay() в режиме геймпада.
// - L/R мгновенно переключают вкладки HPPageMainMenu / Tab_Options прямым вызовом page.InternalOnClick(tab_btn):
//   в паузе L/R плавно проходят все 8 вкладок и 3 подвкладки Options, а в Options из главного меню — 3 подвкладки.
// - bIgnoreEscape / bIgnoreTab на HPPageMainMenu и HPPageHippoFlyPause очищаются только после паузы esc_grace
//   (~8 кадров), чтобы открывающее нажатие + / Escape не закрыло только что открытое меню.
#include "runtime/game/menu.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

#include "runtime/game/uobj.h"
#include "runtime/hle/bink.h"
#include "runtime/hle/hle.h"
#include "runtime/hle/overlay.h"
#include "runtime/rt.h"

#define MAX_ITEMS 96
#define MAX_CLS 256
#define MAX_PATCH_HIDE 24

static u32 g_ctrl;  // HPGUIController / GUIController
static u32 g_frames;
static u32 g_cls_epoch;  // эпоха CollectGarbage для сброса кешей
static struct {
    u32 active_page, controls, menu_state, bounds, focused, owner, mouse_x, mouse_y, win_left, win_width;
    uo_prop visible, accepts, hide_cursor, never_focus, force_check;
    int ok;
} g_off;

enum {
    C_MULTI      = 1u << 0,
    C_SLIDER     = 1u << 1,
    C_COMBO      = 1u << 2,
    C_TABS       = 1u << 3,
    C_EDIT       = 1u << 4,
    C_BUTTON     = 1u << 5,
    C_CHECKBOX   = 1u << 6,
    C_FE         = 1u << 7,   // HPPageFrontend
    C_MAIN_MENU  = 1u << 8,   // HPPageMainMenu (и все Tab_*)
    C_TAB_OPT    = 1u << 9,   // Tab_Options (и подвкладки)
    C_OPT_INPUT  = 1u << 10,  // Tab_OptionsInput
    C_OPT_SNDVID = 1u << 11,  // Tab_OptionsSoundVid
    C_OPT_ADV    = 1u << 12,  // Tab_OptionsAdvanced
    C_LOAD_GAME  = 1u << 13,  // HPPageLoadGame (включая HPPageNewGame)
    C_NEW_GAME   = 1u << 14,  // HPPageNewGame
    C_HIPPO_MENU = 1u << 15,  // HPPageHippoFlyMenu
    C_HIPPO_PAUS = 1u << 16,  // HPPageHippoFlyPause
    C_CREDITS    = 1u << 17,  // HPPageCredits
    C_SCROLLBAR  = 1u << 18,  // GUIVertScrollBar / GUIScrollTextBox
};

static struct {
    u32 cls, kind;
    u32 caption;        // смещение FString Caption (0 — нет)
    u32 on_click;       // смещение FScriptDelegate __OnClick__Delegate (0 — нет)
    u32 on_mouse_press; // смещение FScriptDelegate __OnMousePressed__Delegate (0 — нет)
    u32 my_checkbox;    // смещение ObjectProperty MyCheckBox на moCheckBox / HPmoCheckBox (0 — нет)
    int tab_idx;        // 0..7 для вкладок HPPageMainMenu, -1 — нет
} g_cls[MAX_CLS];

typedef struct {
    u32 comp;
    game_rect r;
    int kind;   // GM_*
    u8 chrome;  // 1 — верхняя полоса вкладок / подвкладки Options / Back / Quit (не тело страницы)
} item;

// Кеш указателей текущей открытой страницы (заполняется 1 раз при смене ActivePage)
static struct {
    u32 page;
    u32 decoy;
    u32 back_primary;   // ButtonBack / btnBack / btnNo / btnCancel / btnResume / btnOk
    u32 back_fallback;  // btnQuit на HPPageHippoFlyMenu
    u32 fe_load_btn;    // HPPageFrontend.btnLoadMask
    u32 top_tabs[8];    // HPPageMainMenu: ButtonStats..buttonOptions
    u32 opt_tabs[3];    // Tab_Options: btnInput, btnSndVid, btnAdvanced
    u32 quit_btn;       // HPPageMainMenu.buttonQuit
    u32 load_masks[6];  // HPPageLoadGame.btnGame0Mask..btnGame5Mask
    u32 load_combos[6]; // HPPageLoadGame.cbGame0..cbGame5
    u32 patch_hide[MAX_PATCH_HIDE];
    int patch_hide_n;
    uo_prop slot_info;
    int slot_info_kind;  // 0 — нет, 1 — IntProperty[6], 2 — ArrayProperty
} g_pg;

// состояние для хоста и запросы от него
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_rus;
static int g_open, g_focus_kind, g_has_back;
static game_rect g_back;
static int g_req_nav[8], g_req_nav_n, g_req_tab, g_req_cursor = -1, g_req_edit;
static unsigned g_point_req, g_point_done;
static float g_point_x, g_point_y;
static u32 g_point_frame;
static int g_moved;
static float g_moved_x, g_moved_y;

// состояние кадра / отрисовки оверлея (поток гостя)
static unsigned g_bb_w, g_bb_h;
static int g_draw_open, g_draw_focus_kind, g_draw_has_tabs, g_draw_has_back, g_draw_items;
static int g_draw_has_focus, g_draw_free_cursor;
static game_rect g_draw_focus_rect;
static u32 g_draw_page_kind;
static u32 g_tracked_comp;
static int g_free_cursor;  // 1 — пользователь двигает курсор правым стиком / мышью
static int g_point_hold;   // 1 — активна позиция от game_menu_point() (клик B / касание): не перехватывать курсор

static int main_tab_index(u32 obj)
{
    if (uo_is_a(obj, "Tab_Stats"))
        return 0;
    if (uo_is_a(obj, "Tab_Maps"))
        return 1;
    if (uo_is_a(obj, "Tab_Portraits"))
        return 2;
    if (uo_is_a(obj, "Tab_Minigames"))
        return 3;
    if (uo_is_a(obj, "Tab_Commerce"))
        return 4;
    if (uo_is_a(obj, "Tab_Shields"))
        return 5;
    if (uo_is_a(obj, "Tab_Cards"))
        return 6;
    if (uo_is_a(obj, "Tab_Options"))
        return 7;
    return -1;
}

static int cls_slot(u32 obj)
{
    u32 cls = uo_class(obj);
    if (!cls)
        return -1;
    for (int i = 0; i < MAX_CLS; i++) {
        if (g_cls[i].cls == cls)
            return i;
        if (!g_cls[i].cls) {
            uo_prop p;
            g_cls[i].cls = cls;
            g_cls[i].kind = (uo_is_a(obj, "GUIMultiComponent") ? C_MULTI : 0u) |
                            (uo_is_a(obj, "GUISlider") ? C_SLIDER : 0u) |
                            (uo_is_a(obj, "GUIComboBox") ? C_COMBO : 0u) |
                            (uo_is_a(obj, "GUITabControl") ? C_TABS : 0u) |
                            (uo_is_a(obj, "GUIEditBox") ? C_EDIT : 0u) |
                            (uo_is_a(obj, "GUIButton") ? C_BUTTON : 0u) |
                            (uo_is_a(obj, "GUICheckBoxButton") ? C_CHECKBOX : 0u) |
                            (uo_is_a(obj, "HPPageFrontend") ? C_FE : 0u) |
                            (uo_is_a(obj, "HPPageMainMenu") ? C_MAIN_MENU : 0u) |
                            (uo_is_a(obj, "Tab_Options") ? C_TAB_OPT : 0u) |
                            (uo_is_a(obj, "Tab_OptionsInput") ? C_OPT_INPUT : 0u) |
                            (uo_is_a(obj, "Tab_OptionsSoundVid") ? C_OPT_SNDVID : 0u) |
                            (uo_is_a(obj, "Tab_OptionsAdvanced") ? C_OPT_ADV : 0u) |
                            (uo_is_a(obj, "HPPageLoadGame") ? C_LOAD_GAME : 0u) |
                            (uo_is_a(obj, "HPPageNewGame") ? C_NEW_GAME : 0u) |
                            (uo_is_a(obj, "HPPageHippoFlyMenu") ? C_HIPPO_MENU : 0u) |
                            (uo_is_a(obj, "HPPageHippoFlyPause") ? C_HIPPO_PAUS : 0u) |
                            (uo_is_a(obj, "HPPageCredits") ? C_CREDITS : 0u) |
                            ((uo_is_a(obj, "GUIVertScrollBar") || uo_is_a(obj, "GUIScrollTextBox")) ? C_SCROLLBAR : 0u);
            g_cls[i].caption = uo_find_prop(cls, "Caption", &p) ? p.offset : 0u;
            g_cls[i].on_click = uo_find_prop(cls, "__OnClick__Delegate", &p) ? p.offset : 0u;
            g_cls[i].on_mouse_press = uo_find_prop(cls, "__OnMousePressed__Delegate", &p) ? p.offset : 0u;
            g_cls[i].my_checkbox = uo_find_prop(cls, "MyCheckBox", &p) ? p.offset : 0u;
            g_cls[i].tab_idx = (g_cls[i].kind & C_MAIN_MENU) ? main_tab_index(obj) : -1;
            return i;
        }
    }
    memset(g_cls, 0, sizeof g_cls);
    return cls_slot(obj);
}

static u32 kind_of(u32 obj)
{
    int i = cls_slot(obj);
    return i >= 0 ? g_cls[i].kind : 0u;
}

static int is_multi(u32 obj) { return (kind_of(obj) & C_MULTI) != 0; }

// Верхний регистр для ASCII + кириллицы (Unicode 0x0410..0x044F/Ё и 8-битный CP1251 0x00C0..0x00FF из *.RUS)
static u32 upper16(u32 ch)
{
    if (ch >= 'a' && ch <= 'z')
        return ch - 0x20u;
    if (ch >= 0x0430u && ch <= 0x044Fu)
        return ch - 0x20u;
    if (ch == 0x0451u || ch == 0x00A8u || ch == 0x00B8u)
        return 0x0401u;
    if (ch >= 0x00C0u && ch <= 0x00DFu)
        return 0x0410u + (ch - 0x00C0u);
    if (ch >= 0x00E0u && ch <= 0x00FFu)
        return 0x0410u + (ch - 0x00E0u);
    return ch;
}

static int is_ws16(u32 ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; }

static int is_back_caption(u32 obj)
{
    static const u16 s_back[] = {'B', 'A', 'C', 'K', 0};
    static const u16 s_lback[] = {'<', 'B', 'A', 'C', 'K', 0};
    static const u16 s_cancel[] = {'C', 'A', 'N', 'C', 'E', 'L', 0};
    static const u16 s_no[] = {'N', 'O', 0};
    static const u16 s_resume[] = {'R', 'E', 'S', 'U', 'M', 'E', 0};
    static const u16 s_obratno[] = {0x41E, 0x411, 0x420, 0x410, 0x422, 0x41D, 0x41E, 0};
    static const u16 s_lobratno[] = {'<', 0x41E, 0x411, 0x420, 0x410, 0x422, 0x41D, 0x41E, 0};
    static const u16 s_nazad[] = {0x41D, 0x410, 0x417, 0x410, 0x414, 0};
    static const u16 s_otmena[] = {0x41E, 0x422, 0x41C, 0x415, 0x41D, 0x410, 0};
    static const u16 s_otmenit[] = {0x41E, 0x422, 0x41C, 0x415, 0x41D, 0x418, 0x422, 0x42C, 0};
    static const u16 s_net[] = {0x41D, 0x415, 0x422, 0};
    static const u16 s_ne_pokupat[] = {0x41D, 0x415, ' ', 0x41F, 0x41E, 0x41A, 0x423, 0x41F, 0x410, 0x422, 0x42C, 0};
    static const u16 s_otm_izm[] = {0x41E, 0x422, 0x41C, 0x415, 0x41D, 0x418, 0x422, 0x42C, ' ',
                                    0x418, 0x417, 0x41C, 0x415, 0x41D, 0x415, 0x41D, 0x418, 0x42F, 0};
    static const u16 s_vozobnovit[] = {0x412, 0x41E, 0x417, 0x41E, 0x411, 0x41D, 0x41E, 0x412, 0x418, 0x422, 0x42C,
                                       ' ', 0x418, 0x413, 0x420, 0x423, 0};
    static const u16 s_prodolzhit[] = {0x41F, 0x420, 0x41E, 0x414, 0x41E, 0x41B, 0x416, 0x418, 0x422, 0x42C, 0};
    static const u16 *const names[] = {
        s_back, s_lback, s_cancel, s_no, s_resume,
        s_obratno, s_lobratno, s_nazad, s_otmena, s_otmenit, s_net, s_ne_pokupat, s_otm_izm, s_vozobnovit, s_prodolzhit,
    };

    int i = cls_slot(obj);
    if (i < 0 || !g_cls[i].caption)
        return 0;
    u32 str = obj + g_cls[i].caption, data = rd32(g_mem, str), num = rd32(g_mem, str + 4);
    if (!data || num <= 1u)
        return 0;
    u32 len = num - 1u;
    if (len > 128u)
        len = 128u;
    u32 lo = 0, hi = len;
    while (lo < hi && is_ws16(rd16(g_mem, data + 2u * lo)))
        lo++;
    while (hi > lo && is_ws16(rd16(g_mem, data + 2u * (hi - 1u))))
        hi--;
    u32 trimmed = hi - lo;
    if (!trimmed)
        return 0;
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        u32 j = 0;
        while (names[k][j] && j < trimmed && upper16(rd16(g_mem, data + 2u * (lo + j))) == names[k][j])
            j++;
        if (!names[k][j] && j == trimmed)
            return 1;
    }
    return 0;
}

static int has_click_delegate(u32 obj)
{
    int i = cls_slot(obj);
    if (i < 0)
        return 0;
    u32 oc = g_cls[i].on_click, op = g_cls[i].on_mouse_press;
    if (!oc && !op)
        return 0;
    if (oc && (rd32(g_mem, obj + oc) != 0u || rd32(g_mem, obj + oc + 4u) != 0u))
        return 1;
    if (op && (rd32(g_mem, obj + op) != 0u || rd32(g_mem, obj + op + 4u) != 0u))
        return 1;
    return 0;
}

static u32 find_controller(void)
{
    u32 cls = uo_find_class("GUIController");
    for (u32 i = 0, n = cls ? uo_count() : 0; i < n; i++) {
        u32 o = uo_at(i);
        if (o && uo_is_a_class(o, cls))
            return o;
    }
    return 0;
}

static int init_offsets(u32 page)
{
    static const struct {
        int ctrl;
        const char *name;
        u32 *off;
    } props[] = {
        {1, "MouseX", &g_off.mouse_x}, {1, "MouseY", &g_off.mouse_y}, {0, "Controls", &g_off.controls},
        {0, "MenuState", &g_off.menu_state}, {0, "Bounds", &g_off.bounds}, {0, "FocusedControl", &g_off.focused},
        {0, "MenuOwner", &g_off.owner},
    };
    uo_prop p;
    for (size_t i = 0; i < sizeof props / sizeof props[0]; i++) {
        if (!uo_find_prop(uo_class(props[i].ctrl ? g_ctrl : page), props[i].name, &p))
            return 0;
        *props[i].off = p.offset;
    }
    if (!uo_find_prop(uo_class(page), "bVisible", &g_off.visible) ||
        !uo_find_prop(uo_class(page), "bAcceptsInput", &g_off.accepts) ||
        !uo_find_prop(uo_class(page), "bNeverFocus", &g_off.never_focus) ||
        !uo_find_prop(uo_class(g_ctrl), "bHideMouseCursor", &g_off.hide_cursor) ||
        !uo_find_prop(uo_class(g_ctrl), "bForceMouseCheck", &g_off.force_check))
        return 0;
    if (uo_find_prop(uo_class(page), "WinLeft", &p))
        g_off.win_left = p.offset;
    if (uo_find_prop(uo_class(page), "WinWidth", &p))
        g_off.win_width = p.offset;
    return g_off.ok = 1;
}

static int flag(u32 obj, const uo_prop *p) { return (rd32(g_mem, obj + p->offset) & p->bitmask) != 0; }
static void set_flag(u32 obj, const uo_prop *p, int v)
{
    u32 w = rd32(g_mem, obj + p->offset);
    wr32(g_mem, obj + p->offset, v ? w | p->bitmask : w & ~p->bitmask);
}

static void rect_of(u32 comp, game_rect *r)
{
    r->x0 = rdf32(g_mem, comp + g_off.bounds);
    r->y0 = rdf32(g_mem, comp + g_off.bounds + 4);
    r->x1 = rdf32(g_mem, comp + g_off.bounds + 8);
    r->y1 = rdf32(g_mem, comp + g_off.bounds + 12);
}

// ---------------------------------------------------------------- кеш UProperty текущей страницы и правки настроек
static u32 member(u32 panel, const char *name)
{
    uo_prop p;
    return panel && uo_find_prop(uo_class(panel), name, &p) ? rd32(g_mem, panel + p.offset) : 0;
}

static void hide(u32 comp)
{
    if (comp)
        set_flag(comp, &g_off.visible, 0);
}

static void unbind(u32 comp, const char *delegate)
{
    uo_prop p;
    if (comp && uo_find_prop(uo_class(comp), delegate, &p)) {
        wr32(g_mem, comp + p.offset, 0);
        wr32(g_mem, comp + p.offset + 4, 0);
    }
}

static void move_away_rec(u32 comp, int depth)
{
    if (!comp)
        return;
    hide(comp);
    set_flag(comp, &g_off.accepts, 0);
    set_flag(comp, &g_off.never_focus, 1);
    unbind(comp, "__OnClick__Delegate");
    unbind(comp, "__OnMousePressed__Delegate");
    unbind(comp, "__OnChange__Delegate");
    unbind(comp, "__OnKeyEvent__Delegate");
    u32 off = g_off.win_left;
    if (!off) {
        uo_prop p;
        if (uo_find_prop(uo_class(comp), "WinLeft", &p))
            off = p.offset;
    }
    if (off)
        wrf32(g_mem, comp + off, 100000.0f);
    if (depth < 3 && is_multi(comp)) {
        u32 arr = rd32(g_mem, comp + g_off.controls), num = rd32(g_mem, comp + g_off.controls + 4);
        for (u32 i = 0; i < num && i < 64u; i++) {
            u32 ch = rd32(g_mem, arr + 4u * i);
            if (ch && ch != comp)
                move_away_rec(ch, depth + 1);
        }
    }
}

static void move_away(u32 comp) { move_away_rec(comp, 0); }

// Точные UProperty-имена в HGame.u (без префикса 'c' из defaultproperties!)
static const char *const g_main_tab_props[8] = {
    "ButtonStats", "ButtonMap",     "ButtonPortraits", "ButtonMiniGames",
    "ButtonCommerce", "ButtonShields", "ButtonCards", "buttonOptions",
};
static const char *const g_opt_tab_props[3] = {"btnInput", "btnSndVid", "btnAdvanced"};

static void page_bind(u32 page, u32 pk)
{
    if (g_pg.page == page)
        return;
    memset(&g_pg, 0, sizeof g_pg);
    g_pg.page = page;
    if (!page)
        return;

    g_pg.decoy = member(page, "decoy");

    // Языконезависимая кнопка «Назад» / «Отмена» / «Нет» по реальному UProperty-полю страницы
    static const char *const back_props[] = {
        "ButtonBack", "btnBack", "btnNo", "btnCancel", "btnResume", "btnOk",
    };
    for (size_t i = 0; i < sizeof back_props / sizeof back_props[0] && !g_pg.back_primary; i++)
        g_pg.back_primary = member(page, back_props[i]);
    if (pk & C_HIPPO_MENU)
        g_pg.back_fallback = member(page, "btnQuit");

    if (pk & C_FE)
        g_pg.fe_load_btn = member(page, "btnLoadMask");

    if (pk & C_MAIN_MENU) {
        for (int i = 0; i < 8; i++)
            g_pg.top_tabs[i] = member(page, g_main_tab_props[i]);
        g_pg.quit_btn = member(page, "buttonQuit");
    }
    if (pk & C_TAB_OPT) {
        for (int i = 0; i < 3; i++)
            g_pg.opt_tabs[i] = member(page, g_opt_tab_props[i]);
    }
    if ((pk & C_LOAD_GAME) && !(pk & C_NEW_GAME)) {
        static const char *const mnames[6] = {"btnGame0Mask", "btnGame1Mask", "btnGame2Mask",
                                              "btnGame3Mask", "btnGame4Mask", "btnGame5Mask"};
        static const char *const cnames[6] = {"cbGame0", "cbGame1", "cbGame2", "cbGame3", "cbGame4", "cbGame5"};
        for (int i = 0; i < 6; i++) {
            g_pg.load_masks[i] = member(page, mnames[i]);
            g_pg.load_combos[i] = member(page, cnames[i]);
        }
        if (uo_find_prop(uo_class(page), "SlotInfo", &g_pg.slot_info)) {
            const char *pc = uo_name(uo_class(g_pg.slot_info.prop));
            if (!strcmp(pc, "IntProperty"))
                g_pg.slot_info_kind = 1;
            else if (!strcmp(pc, "ArrayProperty"))
                g_pg.slot_info_kind = 2;
        }
    }

    // Чисто ПК-контролы на Tab_OptionsSoundVid и Tab_OptionsInput (уводим 1 раз + скрываем каждый кадр по кешу)
    if (pk & C_OPT_SNDVID) {
        static const char *const hide_sv[] = {
            "cbResolution", "lbl4", "cbColorDepth", "lbl5", "btnApplyVideoChanges",
        };
        for (size_t i = 0; i < sizeof hide_sv / sizeof hide_sv[0] && g_pg.patch_hide_n < MAX_PATCH_HIDE; i++) {
            u32 c = member(page, hide_sv[i]);
            if (c)
                g_pg.patch_hide[g_pg.patch_hide_n++] = c;
        }
    } else if (pk & C_OPT_INPUT) {
        static const char *const hide_in[] = {
            "btnKeyForward",    "lbl0",  "btnKeyBackward",    "lbl1",  "btnKeyTurnLeft",   "lbl4",
            "btnKeyTurnRight",  "lbl5",  "btnKeyJump",        "lbl6",  "btnKeyUseWand",    "lbl7",
            "btnKeyStrafeLeft", "lbl8",  "btnKeyStrafeRight", "lbl9",  "btnKeyOpenMap",    "lbl10",
            "btnKeySkipCutscene", "lbl11", "btnReset",
        };
        for (size_t i = 0; i < sizeof hide_in / sizeof hide_in[0] && g_pg.patch_hide_n < MAX_PATCH_HIDE; i++) {
            u32 c = member(page, hide_in[i]);
            if (c)
                g_pg.patch_hide[g_pg.patch_hide_n++] = c;
        }
    }
}

static void apply_page_patches(u32 page, u32 pk)
{
    for (int i = 0; i < g_pg.patch_hide_n; i++)
        move_away(g_pg.patch_hide[i]);
    if (pk & C_OPT_INPUT)
        uo_set_bool(page, "bPolling", 0);
}

static int load_slot_is_empty(u32 page, int idx)
{
    if (idx < 0 || idx >= 6 || !g_pg.slot_info_kind)
        return 0;
    if (g_pg.slot_info_kind == 1) {
        u32 dim = rd32(g_mem, g_pg.slot_info.prop + 0x38u);
        if ((u32)idx < dim)
            return (s32)rd32(g_mem, page + g_pg.slot_info.offset + 4u * (u32)idx) == -1;
    } else if (g_pg.slot_info_kind == 2) {
        u32 data = rd32(g_mem, page + g_pg.slot_info.offset);
        u32 num = rd32(g_mem, page + g_pg.slot_info.offset + 4u);
        if (data && (u32)idx < num)
            return (s32)rd32(g_mem, data + 4u * (u32)idx) == -1;
    }
    return 0;
}

static int is_chrome_comp(u32 c)
{
    if (!c)
        return 0;
    if (c == g_pg.back_primary || c == g_pg.quit_btn)
        return 1;
    for (int i = 0; i < 8; i++)
        if (g_pg.top_tabs[i] == c)
            return 1;
    for (int i = 0; i < 3; i++)
        if (g_pg.opt_tabs[i] == c)
            return 1;
    return 0;
}

// ---------------------------------------------------------------- элементы страницы
static item g_items[MAX_ITEMS];
static int g_n;
static u32 g_tabs;  // стандартный GUITabControl (если встретится)
static int g_back_i;
static int g_back_prio;
static u32 g_last_edit;

static int already_added(u32 c)
{
    for (int i = 0; i < g_n; i++)
        if (g_items[i].comp == c)
            return 1;
    return 0;
}

static void add(u32 c, int kind, u32 page_kind)
{
    if (g_n >= MAX_ITEMS || g_mem[c + g_off.menu_state] == 4 || already_added(c))
        return;
    game_rect r;
    rect_of(c, &r);
    // Проверяем видимое пересечение с экраном (допускает небольшой вылет как у Tab_Stats.btnAchievements,
    // но надёжно отсекает убранные move_away() элементы с WinLeft=100000).
    float x0 = r.x0 < 0.0f ? 0.0f : r.x0;
    float y0 = r.y0 < 0.0f ? 0.0f : r.y0;
    float x1 = r.x1 > (float)g_bb_w ? (float)g_bb_w : r.x1;
    float y1 = r.y1 > (float)g_bb_h ? (float)g_bb_h : r.y1;
    if (x1 - x0 < 4.0f || y1 - y0 < 4.0f)
        return;
    r = (game_rect){x0, y0, x1, y1};

    if (kind == GM_BUTTON) {
        int prio = 0;
        if (c == g_pg.back_primary)
            prio = 3;
        else if (c == g_pg.back_fallback)
            prio = 2;
        else if (is_back_caption(c))
            prio = 1;
        if (prio > g_back_prio) {
            g_back_prio = prio;
            g_back_i = g_n;
        }
    }
    u8 chrome = (u8)((page_kind & C_MAIN_MENU) && is_chrome_comp(c));
    g_items[g_n++] = (item){c, r, kind, chrome};
}

static void collect_one(u32 page, u32 page_kind, int fe_load_disabled, u32 c, int depth);

static void collect_children(u32 page, u32 page_kind, int fe_load_disabled, u32 comp, int depth)
{
    if (depth >= 6 || !is_multi(comp))
        return;
    u32 arr = rd32(g_mem, comp + g_off.controls), num = rd32(g_mem, comp + g_off.controls + 4);
    for (u32 i = 0; i < num && i < 256u; i++) {
        u32 c = rd32(g_mem, arr + 4u * i);
        if (c && c != comp)
            collect_one(page, page_kind, fe_load_disabled, c, depth + 1);
    }
    int slot = cls_slot(comp);
    if (slot >= 0 && g_cls[slot].my_checkbox) {
        u32 cb = rd32(g_mem, comp + g_cls[slot].my_checkbox);
        if (cb && cb != comp)
            collect_one(page, page_kind, fe_load_disabled, cb, depth + 1);
    }
}

static void collect_one(u32 page, u32 page_kind, int fe_load_disabled, u32 c, int depth)
{
    if (!c || c == g_pg.decoy || !flag(c, &g_off.visible) || g_mem[c + g_off.menu_state] == 4)
        return;
    u32 k = kind_of(c);
    if (k & C_SCROLLBAR)
        return;
    if (k & C_COMBO) {
        if ((page_kind & C_LOAD_GAME) && !(page_kind & C_NEW_GAME)) {
            for (int i = 0; i < 6; i++)
                if (c == g_pg.load_combos[i] && load_slot_is_empty(page, i))
                    return;
        }
        add(c, GM_COMBO, page_kind);
        return;
    }
    if ((k & C_TABS) && !g_tabs)
        g_tabs = c;
    if (k & C_SLIDER) {
        if (flag(c, &g_off.accepts))
            add(c, GM_SLIDER, page_kind);
        return;
    }
    if (k & C_EDIT) {
        if (flag(c, &g_off.accepts) && uo_get_bool(c, "bReadOnly") != 1)
            add(c, GM_EDIT, page_kind);
        return;
    }
    if (k & C_CHECKBOX) {
        if (flag(c, &g_off.accepts))
            add(c, GM_BUTTON, page_kind);
        return;
    }
    if ((k & C_BUTTON) && flag(c, &g_off.accepts)) {
        // Отсеиваем hover-only *Mask/*Frame без делегатов OnClick / OnMousePressed
        if (has_click_delegate(c)) {
            int skip = (fe_load_disabled && c == g_pg.fe_load_btn);
            if (!skip && (page_kind & C_LOAD_GAME) && !(page_kind & C_NEW_GAME)) {
                for (int i = 0; i < 6; i++)
                    if (c == g_pg.load_masks[i] && load_slot_is_empty(page, i))
                        skip = 1;
            }
            if (!skip)
                add(c, GM_BUTTON, page_kind);
        }
    }
    if (k & C_MULTI)
        collect_children(page, page_kind, fe_load_disabled, c, depth);
}

// ---------------------------------------------------------------- вкладки HPPageMainMenu / Tab_Options (L/R)
static int comp_clickable_tab(u32 c)
{
    return c && flag(c, &g_off.visible) && g_mem[c + g_off.menu_state] != 4 && flag(c, &g_off.accepts);
}

// Возвращает 1, если на текущей странице доступно переключение вкладок по L/R;
// если dir != 0, подбирает целевую кнопку вкладки (*out_btn) для прямого вызова InternalOnClick(out_btn).
// В паузе (когда верхняя полоса из 8 иконок активна) L/R плавно проходят и 8 вкладок, и 3 подвкладки Options:
//   Stats -> ... -> Cards -> Options(Input) -> Options(Sound&Vid) -> Options(Advanced) -> Stats.
// В Options из главного меню (bOptionsMenuOnly=true) L/R циклически переключают 3 подвкладки Options.
static int resolve_hp3_tab(u32 page, u32 pk, int dir, u32 *out_btn)
{
    if (out_btn)
        *out_btn = 0;
    if (g_tabs)
        return 1;
    if (!(pk & C_MAIN_MENU))
        return 0;

    int top_clickable = 0;
    for (int i = 0; i < 8; i++)
        if (comp_clickable_tab(g_pg.top_tabs[i]))
            top_clickable++;

    if (pk & C_TAB_OPT) {
        int cur = (pk & C_OPT_INPUT) ? 0 : (pk & C_OPT_SNDVID) ? 1 : (pk & C_OPT_ADV) ? 2 : -1;
        int opt_clickable = 0;
        for (int i = 0; i < 3; i++)
            if (comp_clickable_tab(g_pg.opt_tabs[i]))
                opt_clickable++;
        if (cur < 0 || (opt_clickable == 0 && top_clickable == 0))
            return 0;
        if (dir && out_btn) {
            int nxt = cur + (dir > 0 ? 1 : -1);
            if (nxt >= 0 && nxt < 3 && comp_clickable_tab(g_pg.opt_tabs[nxt])) {
                *out_btn = g_pg.opt_tabs[nxt];
            } else if (top_clickable > 0) {
                // Выход из Options в соседнюю верхнюю вкладку паузы (L с Input -> Cards; R с Advanced -> Stats)
                for (int step = 1; step <= 7; step++) {
                    int idx = (7 + (dir > 0 ? step : 8 - step)) % 8;
                    if (comp_clickable_tab(g_pg.top_tabs[idx])) {
                        *out_btn = g_pg.top_tabs[idx];
                        break;
                    }
                }
            } else {
                // bOptionsMenuOnly: зацикливаем 3 подвкладки Options
                for (int step = 1; step <= 2; step++) {
                    int idx = (cur + (dir > 0 ? step : 3 - step)) % 3;
                    if (comp_clickable_tab(g_pg.opt_tabs[idx])) {
                        *out_btn = g_pg.opt_tabs[idx];
                        break;
                    }
                }
            }
        }
        return 1;
    }

    int slot = cls_slot(page);
    int cur = slot >= 0 ? g_cls[slot].tab_idx : -1;
    if (cur < 0) {
        for (int i = 0; i < 8; i++)
            if (g_pg.top_tabs[i] && flag(g_pg.top_tabs[i], &g_off.visible) &&
                g_mem[g_pg.top_tabs[i] + g_off.menu_state] == 2) {
                cur = i;
                break;
            }
    }
    if (cur < 0 || top_clickable == 0)
        return 0;  // bMaraudersMapOnly / bOptionsMenuOnly
    if (dir && out_btn) {
        for (int step = 1; step <= 7; step++) {
            int idx = (cur + (dir > 0 ? step : 8 - step)) % 8;
            if (comp_clickable_tab(g_pg.top_tabs[idx])) {
                *out_btn = g_pg.top_tabs[idx];
                break;
            }
        }
    }
    return 1;
}

// ---------------------------------------------------------------- фокус и пространственная навигация
static int item_index_of(u32 comp)
{
    if (!comp)
        return -1;
    for (int i = 0; i < g_n; i++)
        if (g_items[i].comp == comp)
            return i;
    return -1;
}

static int focused_item(u32 page)
{
    int tracked = item_index_of(g_tracked_comp);
    if (tracked >= 0)
        return tracked;
    u32 cur = page;
    for (int d = 0; d < 8 && is_multi(cur); d++) {
        u32 f = rd32(g_mem, cur + g_off.focused);
        if (!f || f == cur || !flag(f, &g_off.visible))
            break;
        cur = f;
    }
    if (cur != page && g_mem[cur + g_off.menu_state] == 2) {
        for (u32 c = cur, d = 0; c && d < 4; c = rd32(g_mem, c + g_off.owner), d++) {
            int idx = item_index_of(c);
            if (idx >= 0) {
                g_tracked_comp = c;
                return idx;
            }
        }
    }
    return -1;
}

// Выбор начального элемента при открытии страницы:
// - в 2-кнопочных диалогах подтверждения (Yes/No, Accept/Cancel) -> безопасный No/Cancel (g_back_i);
// - на страницах HPPageMainMenu -> первый элемент тела страницы (слайдер/комбо/кнопка), минуя верхнюю полосу вкладок;
// - на остальных страницах -> верхний левый элемент по порядку чтения.
static int initial_focus_item(u32 page_kind)
{
    if (g_n == 2 && g_back_i >= 0)
        return g_back_i;
    int best = -1;
    float best_cost = 1e30f;
    if (page_kind & C_MAIN_MENU) {
        for (int i = 0; i < g_n; i++) {
            if (g_items[i].chrome)
                continue;
            float cost = g_items[i].r.y0 * 4.0f + g_items[i].r.x0;
            if (cost < best_cost) {
                best_cost = cost;
                best = i;
            }
        }
        if (best >= 0)
            return best;
        // Страница без интерактивных элементов в теле (Tab_Minigames, Tab_Commerce): ставим на Back или первый элемент
        if (g_back_i >= 0)
            return g_back_i;
    }
    for (int i = 0; i < g_n; i++) {
        float cost = g_items[i].r.y0 * 4.0f + g_items[i].r.x0;
        if (cost < best_cost) {
            best_cost = cost;
            best = i;
        }
    }
    return best;
}

static int neighbor_pass(int from, int dir, float max_ratio, float perp_weight)
{
    const game_rect *f = &g_items[from].r;
    float fcx = (f->x0 + f->x1) * 0.5f, fcy = (f->y0 + f->y1) * 0.5f;
    int best = -1;
    float best_cost = 1e30f;
    for (int i = 0; i < g_n; i++) {
        if (i == from)
            continue;
        const game_rect *r = &g_items[i].r;
        float rcx = (r->x0 + r->x1) * 0.5f, rcy = (r->y0 + r->y1) * 0.5f;
        float dx = rcx - fcx, dy = rcy - fcy;
        float along = dir == 0 ? -dy : dir == 1 ? dy : dir == 2 ? -dx : dx;
        if (along < 6.0f)
            continue;
        float perp = dir < 2 ? fabsf(dx) : fabsf(dy);
        float lo = dir < 2 ? (r->x0 > f->x0 ? r->x0 : f->x0) : (r->y0 > f->y0 ? r->y0 : f->y0);
        float hi = dir < 2 ? (r->x1 < f->x1 ? r->x1 : f->x1) : (r->y1 < f->y1 ? r->y1 : f->y1);
        int overlap = hi > lo + 2.0f;
        if (!overlap && perp > max_ratio * along)
            continue;
        float cost = along + (overlap ? 0.25f * perp : perp_weight * perp);
        if (cost < best_cost) {
            best_cost = cost;
            best = i;
        }
    }
    return best;
}

// Сосед элемента from в направлении dir (0 вверх, 1 вниз, 2 влево, 3 вправо); мягкий 2-проходный поиск
// по центрам прямоугольников не застревает на слегка перекрывающихся и диагональных кнопках HP3.
static int neighbor(int from, int dir, u32 page_kind)
{
    if (from < 0)
        return initial_focus_item(page_kind);
    int to = neighbor_pass(from, dir, 1.6f, 2.4f);
    if (to >= 0)
        return to;
    to = neighbor_pass(from, dir, 3.8f, 3.2f);
    if (to >= 0)
        return to;
    // Зацикливание на 2-кнопочных диалогах (Yes/No) и на коротких вертикальных меню (HPPageFrontend)
    if (g_n == 2)
        return 1 - from;
    if ((page_kind & C_FE) && dir < 2 && g_n > 1) {
        int wrap = -1;
        float ext = dir == 0 ? -1e30f : 1e30f;
        for (int i = 0; i < g_n; i++) {
            float cy = (g_items[i].r.y0 + g_items[i].r.y1) * 0.5f;
            if ((dir == 0 && cy > ext) || (dir == 1 && cy < ext)) {
                ext = cy;
                wrap = i;
            }
        }
        return wrap;
    }
    return -1;
}

static void set_mouse(float x, float y)
{
    wrf32(g_mem, g_ctrl + g_off.mouse_x, x);
    wrf32(g_mem, g_ctrl + g_off.mouse_y, y);
    set_flag(g_ctrl, &g_off.force_check, 1);
}

static void sync_host_cursor(float x, float y)
{
    pthread_mutex_lock(&g_lock);
    g_moved = 1;
    g_moved_x = x;
    g_moved_y = y;
    pthread_mutex_unlock(&g_lock);
}

static void focus(int i)
{
    u32 none = 0;
    u32 comp = g_items[i].comp;
    int kind = g_items[i].kind;
    const game_rect *r = &g_items[i].r;
    if (getenv("SNX_LOG_MENU"))
        fprintf(stderr, "[menu] focus %s kind=%d (%.0f,%.0f)-(%.0f,%.0f) of %d items\n", uo_name(comp), kind, r->x0,
                r->y0, r->x1, r->y1, g_n);
    g_tracked_comp = comp;
    g_free_cursor = 0;
    g_point_hold = 0;
    float x = (r->x0 + r->x1) * 0.5f, y = (r->y0 + r->y1) * 0.5f;

    if (kind == GM_SLIDER || kind == GM_COMBO || kind == GM_EDIT) {
        // Слайдеры, списки и поля ввода нуждаются в SetFocus, чтобы стрелки Влево/Вправо их меняли
        set_flag(comp, &g_off.never_focus, 0);
        uo_call(comp, "SetFocus", &none, 1, NULL);
    } else {
        // Кнопки HP3 (*Mask на HPPageFrontend, HPPageLoadLevel, HPSolidBoxNoFocus, Tab_Cards* и т. д.)
        // подсвечиваются и звучат через OnWatch (MSAT_Blurry 0 -> MSAT_Watched 1 при наведении мыши):
        // SetFocus перевёл бы их в MSAT_Focused (2) и подавил бы OnWatch!
        if (g_mem[comp + g_off.menu_state] == 2)
            g_mem[comp + g_off.menu_state] = 0;
    }
    set_mouse(x, y);
    set_flag(g_ctrl, &g_off.hide_cursor, 1);
    sync_host_cursor(x, y);
}

// ---------------------------------------------------------------- экранная клавиатура Switch и оверлей меню
static void open_swkbd(u32 edit)
{
    char init[256] = "";
    uo_prop tp;
    if (uo_find_prop(uo_class(edit), "TextStr", &tp)) {
        u32 data = rd32(g_mem, edit + tp.offset), num = rd32(g_mem, edit + tp.offset + 4);
        if (data && num)
            hle_w2utf8(data, init, sizeof init);
    }
    u32 max_len = uo_get_u32(edit, "MaxWidth");
    if (!max_len || max_len > 255)
        max_len = 64;
    if (getenv("SNX_LOG_MENU"))
        fprintf(stderr, "[menu] edit focus %s (\"%s\", max %u)\n", uo_name(edit), init, max_len);
#ifdef __SWITCH__
    SwkbdConfig kbd;
    if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
        char out[256] = "";
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetInitialText(&kbd, init);
        swkbdConfigSetStringLenMax(&kbd, max_len);
        Result rc = swkbdShow(&kbd, out, sizeof out);
        swkbdClose(&kbd);
        if (R_SUCCEEDED(rc)) {
            uo_set_str(edit, "TextStr", out);
            uo_prop cp;
            if (uo_find_prop(uo_class(edit), "CaretPos", &cp)) {
                u32 n = 0;
                for (const u8 *s = (const u8 *)out; *s; s++)
                    if ((*s & 0xC0u) != 0x80u)
                        n++;
                wr32(g_mem, edit + cp.offset, n);
            }
        }
    }
#endif
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// Золотая хогвартская рамка фокуса вокруг выбранного элемента в режиме геймпада (в координатах окна 1:1)
static void draw_focus_frame(float dx, float dy, float dw, float dh)
{
    if (!g_draw_has_focus || g_draw_free_cursor || (g_draw_page_kind & C_CREDITS))
        return;
    if (!g_bb_w || !g_bb_h || dw <= 0.0f || dh <= 0.0f)
        return;
    float sx = dw / (float)g_bb_w, sy = dh / (float)g_bb_h;
    float rx0 = dx + g_draw_focus_rect.x0 * sx;
    float ry0 = dy + g_draw_focus_rect.y0 * sy;
    float rx1 = dx + g_draw_focus_rect.x1 * sx;
    float ry1 = dy + g_draw_focus_rect.y1 * sy;
    float rw = rx1 - rx0, rh = ry1 - ry0;
    if (rw < 6.0f || rh < 6.0f)
        return;

    float sc = clampf(dh / 720.0f, 0.65f, 1.6f);
    float pad = 3.5f * sc;
    float x = rx0 - pad, y = ry0 - pad, w = rw + 2.0f * pad, h = rh + 2.0f * pad;
    float r = clampf((w < h ? w : h) * 0.14f, 4.0f * sc, 10.0f * sc);
    float thick = clampf(2.4f * sc, 1.8f, 4.2f);
    float t = (float)(rt_ticks_ns() % 10000000000ull) * 1e-9f;
    float pulse = 0.86f + 0.14f * sinf(t * 4.5f);

    // Контрастная тёмная подложка-тень + яркий золотой контур Marauder's Map + угловые ромбики
    u32 sh_col = OV_RGBA(16, 12, 8, (u32)(190.0f * pulse));
    u32 gold_col = OV_RGBA(246, 208, 108, (u32)(245.0f * pulse));
    u32 hi_col = OV_RGBA(255, 240, 178, (u32)(255.0f * pulse));
    ov_rrect_border(x - 1.5f * sc, y - 1.5f * sc, w + 3.0f * sc, h + 3.0f * sc, r + 1.5f * sc, thick + 1.8f * sc,
                    sh_col);
    ov_rrect_border(x, y, w, h, r, thick, gold_col);

    float dr = clampf(3.8f * sc, 2.5f, 6.0f);
    ov_diamond(x + 1.5f * sc, y + 1.5f * sc, dr, hi_col);
    ov_diamond(x + w - 1.5f * sc, y + 1.5f * sc, dr, hi_col);
    ov_diamond(x + 1.5f * sc, y + h - 1.5f * sc, dr, hi_col);
    ov_diamond(x + w - 1.5f * sc, y + h - 1.5f * sc, dr, hi_col);

    // Для слайдеров — боковые стрелочки «<» / «>», показывающие регулировку крестовиной
    if (g_draw_focus_kind == GM_SLIDER) {
        float ah = clampf(h * 0.55f, 14.0f * sc, 24.0f * sc);
        float cy = y + h * 0.5f;
        float ty = ov_text_vcenter_y(cy, ah);
        float lw = ov_text_width(ah, "<");
        ov_text_storybook(x - lw - 5.0f * sc, ty, ah, hi_col, pulse, "<");
        ov_text_storybook(x + w + 5.0f * sc, ty, ah, hi_col, pulse, ">");
    }
}

// Контекстная легенда Switch внизу справа окна win_w x win_h
static void draw_legend(int win_w, int win_h, int focus_kind, int has_tabs, int has_back, u32 page_kind, int n_items)
{
    typedef struct {
        ov_button b0, b1;
        int nbtns;
        const char *label;
    } hint;
    hint hs[4];
    int nh = 0;
    int rus = game_menu_is_rus();
    if (page_kind & C_CREDITS) {
        hs[nh++] = (hint){OV_B, OV_PLUS, 2, rus ? "Пропустить" : "Skip"};
    } else if (page_kind & C_FE) {
        if (n_items > 0)
            hs[nh++] = (hint){OV_A, OV_A, 1, rus ? "Выбрать" : "Select"};
    } else {
        if (has_tabs)
            hs[nh++] = (hint){OV_L, OV_R, 2, rus ? "Вкладки" : "Tabs"};
        if (focus_kind == GM_SLIDER || focus_kind == GM_COMBO)
            hs[nh++] = (hint){OV_DPAD, OV_DPAD, 1, rus ? "Изменить" : "Adjust"};
        if (n_items > 0) {
            if (focus_kind == GM_EDIT)
                hs[nh++] = (hint){OV_A, OV_A, 1, rus ? "Ввод" : "Edit"};
            else if (focus_kind != GM_SLIDER)
                hs[nh++] = (hint){OV_A, OV_A, 1, rus ? "Выбрать" : "Select"};
        }
        if (has_back || !(page_kind & C_FE))
            hs[nh++] = (hint){OV_B, OV_B, 1, rus ? "Назад" : "Back"};
    }
    if (!nh)
        return;

    float ih = clampf((float)win_h * 0.032f, 16.0f, 44.0f);
    float margin_x = (float)win_w * 0.022f, margin_y = (float)win_h * 0.022f;
    float max_w = (float)win_w - 2.0f * margin_x;

    float th = ih * 0.82f;
    float gap_i = ih * 0.22f, gap_lbl = ih * 0.32f, gap_item = ih * 0.85f;
    float content_w = 0.0f;
    for (int i = 0; i < nh; i++) {
        if (i)
            content_w += gap_item;
        content_w += ov_icon_width(ih, hs[i].b0);
        if (hs[i].nbtns == 2)
            content_w += gap_i + ov_icon_width(ih, hs[i].b1);
        content_w += gap_lbl + ov_text_width(th, hs[i].label);
    }
    if (content_w > max_w && content_w > 1.0f) {
        float s = max_w / content_w;
        ih *= s;
        th *= s;
        gap_i *= s;
        gap_lbl *= s;
        gap_item *= s;
        content_w = max_w;
    }
    float bx = (float)win_w - margin_x - content_w;
    float by = (float)win_h - margin_y - ih;

    float x = bx, cy = by + ih * 0.5f;
    for (int i = 0; i < nh; i++) {
        if (i)
            x += gap_item;
        x += ov_icon(x, cy - ih * 0.5f, ih, hs[i].b0);
        if (hs[i].nbtns == 2) {
            x += gap_i;
            x += ov_icon(x, cy - ih * 0.5f, ih, hs[i].b1);
        }
        x += gap_lbl;
        x += ov_text_storybook(x, ov_text_vcenter_y(cy, th), th, OV_RGBA(250, 240, 214, 255), 1.0f, hs[i].label);
    }
}

void game_menu_draw_overlay(int win_w, int win_h, float dx, float dy, float dw, float dh)
{
    if (!g_draw_open || bink_is_playing() || win_w <= 0 || win_h <= 0)
        return;
    draw_focus_frame(dx, dy, dw, dh);
    draw_legend(win_w, win_h, g_draw_focus_kind, g_draw_has_tabs, g_draw_has_back, g_draw_page_kind, g_draw_items);
}

// ---------------------------------------------------------------- кадр (поток гостя)
void game_menu_frame(unsigned bb_w, unsigned bb_h)
{
    static u32 last_page;
    static int settle;     // кадров до автофокуса новой страницы
    static int esc_grace;  // кадров защиты bIgnoreEscape после открытия страницы (чтобы + не закрывал меню)
    if (!uo_init())
        return;
    g_frames++;
    u32 gc_ep = __atomic_load_n(&rt_gc_epoch, __ATOMIC_RELAXED);
    if (gc_ep != g_cls_epoch) {
        g_cls_epoch = gc_ep;
        memset(g_cls, 0, sizeof g_cls);
        memset(&g_pg, 0, sizeof g_pg);
        g_tracked_comp = 0;
        if (g_ctrl && uo_at(rd32(g_mem, g_ctrl + 4)) != g_ctrl) {
            g_ctrl = 0;
            memset(&g_off, 0, sizeof g_off);
        }
    }
    if (g_ctrl && g_frames % 600 == 0 && uo_at(rd32(g_mem, g_ctrl + 4)) != g_ctrl) {
        g_ctrl = 0;
        g_tracked_comp = 0;
        memset(&g_off, 0, sizeof g_off);
        memset(g_cls, 0, sizeof g_cls);
        memset(&g_pg, 0, sizeof g_pg);
    }
    if (!g_ctrl && g_frames % 120 == 1 && (g_ctrl = find_controller()))
        fprintf(stderr, "[menu] GUI controller %s at %08x\n", uo_name(g_ctrl), g_ctrl);

    u32 page = 0;
    if (g_ctrl) {
        uo_prop p;
        if (!g_off.active_page && uo_find_prop(uo_class(g_ctrl), "ActivePage", &p))
            g_off.active_page = p.offset;
        page = g_off.active_page ? rd32(g_mem, g_ctrl + g_off.active_page) : 0;
    }
    g_n = 0;
    g_tabs = 0;
    g_back_i = -1;
    g_back_prio = 0;
    g_bb_w = bb_w;
    g_bb_h = bb_h;
    if (page && !g_off.ok && !init_offsets(page))
        page = 0;

    u32 pk = 0;
    if (page) {
        pk = kind_of(page);
        page_bind(page, pk);
        apply_page_patches(page, pk);
        int fe_load_disabled = (pk & C_FE) ? (uo_get_bool(page, "btnLoadDisabled") == 1) : 0;
        collect_children(page, pk, fe_load_disabled, page, 0);
    } else if (g_pg.page) {
        memset(&g_pg, 0, sizeof g_pg);
    }
    int fi = page ? focused_item(page) : -1;

    int nav[9], nav_n, tab, cursor, req_edit, point = 0;
    float px = 0, py = 0;
    pthread_mutex_lock(&g_lock);
    nav_n = g_req_nav_n;
    memcpy(nav, g_req_nav, sizeof g_req_nav);
    g_req_nav_n = 0;
    tab = g_req_tab;
    g_req_tab = 0;
    cursor = g_req_cursor;
    g_req_cursor = -1;
    req_edit = g_req_edit;
    g_req_edit = 0;
    if (g_point_req != g_point_done) {
        point = 1;
        px = g_point_x;
        py = g_point_y;
    }
    pthread_mutex_unlock(&g_lock);

    int has_tabs = 0;
    if (page) {
        if (page != last_page) {
            settle = 3;
            esc_grace = 8;  // даём улечься открывающему + / Escape (~130 мс) до снятия bIgnoreEscape
            g_tracked_comp = 0;
            g_free_cursor = 0;
            g_point_hold = 0;
        } else {
            if (settle && !--settle && fi < 0 && cursor != 1 && g_n)
                nav[nav_n++] = -1;
            if (esc_grace > 0)
                esc_grace--;
        }
        // Снимаем bIgnoreEscape / bIgnoreTab только ПОСЛЕ esc_grace: открывающее + / Escape поглощается штатно,
        // а последующее нажатие + / Esc закрывает паузу с первого раза.
        if (esc_grace == 0 && (pk & (C_MAIN_MENU | C_HIPPO_PAUS))) {
            uo_set_bool(page, "bIgnoreEscape", 0);
            uo_set_bool(page, "bIgnoreTab", 0);
        }
        u32 tab_btn = 0;
        has_tabs = resolve_hp3_tab(page, pk, tab, &tab_btn);
        int tab_fired = tab && (g_tabs != 0 || tab_btn != 0);
        if (tab) {
            if (g_tabs)
                uo_call(g_tabs, tab > 0 ? "NextPage" : "PrevPage", NULL, 0, NULL);
            else if (tab_btn)
                uo_call(page, "InternalOnClick", &tab_btn, 1, NULL);
            if (tab_fired) {
                g_point_hold = 0;
                if (fi < 0)
                    settle = 1;
            }
            if (getenv("SNX_LOG_MENU"))
                fprintf(stderr, "[menu] tab %+d -> %s\n", tab,
                        g_tabs ? uo_name(g_tabs) : tab_btn ? uo_name(tab_btn) : "none");
        }
        for (int k = 0; k < nav_n && !tab_fired; k++) {
            int to = neighbor(nav[k] < 0 ? -1 : fi, nav[k], pk);
            if (to >= 0 && to != fi)
                focus(fi = to);
            else if (nav[k] >= 0 && fi >= 0 && g_point_hold)
                focus(fi);  // возврат фокуса после касания/отмены, даже если в этом направлении соседа нет
        }
        if (cursor >= 0) {
            g_free_cursor = cursor != 0;
            g_point_hold = 0;
            set_flag(g_ctrl, &g_off.hide_cursor, !cursor);
        }
        if (point) {
            g_point_hold = 1;
            set_mouse(px, py);
            set_flag(g_ctrl, &g_off.hide_cursor, 1);
        } else if (!g_free_cursor && !g_point_hold && !tab_fired && fi >= 0) {
            // Удерживаем курсор GUIController в центре выбранного элемента (защита от сдвига Bounds и для надёжного A)
            const game_rect *r = &g_items[fi].r;
            float mx = rdf32(g_mem, g_ctrl + g_off.mouse_x);
            float my = rdf32(g_mem, g_ctrl + g_off.mouse_y);
            if (mx < r->x0 || mx > r->x1 || my < r->y0 || my > r->y1) {
                float cx = (r->x0 + r->x1) * 0.5f, cy = (r->y0 + r->y1) * 0.5f;
                set_mouse(cx, cy);
                sync_host_cursor(cx, cy);
            }
        }
        if (fi >= 0 && g_items[fi].kind == GM_EDIT) {
            u32 edit = g_items[fi].comp;
            if (edit != g_last_edit || req_edit) {
                g_last_edit = edit;
                open_swkbd(edit);
            }
        } else {
            g_last_edit = 0;
        }
    } else {
        g_tracked_comp = 0;
        g_last_edit = 0;
        g_free_cursor = 0;
        g_point_hold = 0;
    }

    g_draw_open = page != 0;
    g_draw_focus_kind = fi >= 0 ? g_items[fi].kind : GM_NONE;
    g_draw_has_focus = (page != 0 && fi >= 0);
    if (g_draw_has_focus)
        g_draw_focus_rect = g_items[fi].r;
    g_draw_free_cursor = g_free_cursor || g_point_hold;
    g_draw_has_tabs = has_tabs;
    g_draw_has_back = g_back_i >= 0;
    g_draw_page_kind = pk;
    g_draw_items = g_n;
    last_page = page;

    pthread_mutex_lock(&g_lock);
    g_open = page != 0;
    g_focus_kind = g_draw_focus_kind;
    g_has_back = g_back_i >= 0;
    if (g_has_back)
        g_back = g_items[g_back_i].r;
    if (point) {
        g_point_done = g_point_req;
        g_point_frame = g_frames;
    }
    pthread_mutex_unlock(&g_lock);
}

// ---------------------------------------------------------------- API для хоста
void game_menu_set_language(const char *lang)
{
    int rus = lang && (!strncasecmp(lang, "rus", 3) || !strcasecmp(lang, "ru"));
    atomic_store_explicit(&g_rus, rus, memory_order_relaxed);
}

int game_menu_is_rus(void) { return atomic_load_explicit(&g_rus, memory_order_relaxed); }

void game_menu_edit_activate(void)
{
    pthread_mutex_lock(&g_lock);
    g_req_edit = 1;
    pthread_mutex_unlock(&g_lock);
}

int game_menu_open(int *focus_kind)
{
    pthread_mutex_lock(&g_lock);
    int open = g_open;
    if (focus_kind)
        *focus_kind = g_focus_kind;
    pthread_mutex_unlock(&g_lock);
    return open;
}

int game_menu_back(game_rect *r)
{
    pthread_mutex_lock(&g_lock);
    int has = g_open && g_has_back;
    if (has && r)
        *r = g_back;
    pthread_mutex_unlock(&g_lock);
    return has;
}

int game_menu_is_deleting(void) { return 0; }
void game_menu_cancel_delete(void) {}

void game_menu_nav(int dir)
{
    pthread_mutex_lock(&g_lock);
    if (g_req_nav_n < 8)
        g_req_nav[g_req_nav_n++] = dir;
    pthread_mutex_unlock(&g_lock);
}

void game_menu_tab(int d)
{
    pthread_mutex_lock(&g_lock);
    g_req_tab = d;
    pthread_mutex_unlock(&g_lock);
}

unsigned game_menu_point(float x, float y)
{
    pthread_mutex_lock(&g_lock);
    unsigned t = ++g_point_req;
    g_point_x = x;
    g_point_y = y;
    pthread_mutex_unlock(&g_lock);
    return t;
}

int game_menu_point_done(unsigned ticket)
{
    pthread_mutex_lock(&g_lock);
    int done = (int)(g_point_done - ticket) >= 0 && g_frames != g_point_frame;
    pthread_mutex_unlock(&g_lock);
    return done;
}

void game_menu_cursor(int visible)
{
    pthread_mutex_lock(&g_lock);
    g_req_cursor = visible;
    pthread_mutex_unlock(&g_lock);
}

int game_menu_cursor_moved(float *x, float *y)
{
    pthread_mutex_lock(&g_lock);
    int m = g_moved;
    if (m) {
        if (x)
            *x = g_moved_x;
        if (y)
            *y = g_moved_y;
        g_moved = 0;
    }
    pthread_mutex_unlock(&g_lock);
    return m;
}
