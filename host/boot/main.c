// Harry Potter 3 NX launcher: maps all recompiled HP3 PE modules at their fixed addrmap bases,
// runs DllMain in dependency order, and enters hppoa.exe on the guest thread while the main thread
// services SDL2 window/input events (platform/window.c).
//   hp3_boot [--game game] [--user build/userdata] [--lang eng|rus] [--dlls-only] [--headless] [--seconds N]
//            [--res WxH|0] [--env NAME=VALUE] [--prof FILE [--prof-after S] [--prof-for S]] [--pgo-dump S]
//            [-- game args]
// Switch (NRO): game in sdmc:/switch/hp3/game, writable overlay in sdmc:/switch/hp3/user.
#include <pthread.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __SWITCH__
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <execinfo.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif

#include "boot_modules.h"
#include "host/boot/config.h"
#include "host/boot/input.h"
#include "host/boot/prof.h"
#include "host/boot/rumble_mix.h"
#include "platform/platform.h"
#include "platform/switch/nxfps.h"
#include "platform/window.h"
#include "runtime/game/uobj.h"
#include "runtime/hle/bink.h"
#include "runtime/hle/d3d8.h"
#include "runtime/hle/gl_cs.h"
#include "runtime/hle/hle.h"
#include "runtime/hle/openal.h"
#include "runtime/hle/overlay.h"
#include "runtime/hle/user32.h"
#include "runtime/process.h"
#include "runtime/rt.h"

extern void (*snx_save_notify_hook)(void);  // runtime/overrides_engine.c

#ifdef SNX_VARIANT_RUS
#define HP3_SD_DIR "sdmc:/switch/hp3rus"
#define HP3_MAC_GAME "build/game-rus"
#define HP3_MAC_USER "build/userdata-rus"
#else
#define HP3_SD_DIR "sdmc:/switch/hp3"
#define HP3_MAC_GAME "game"
#define HP3_MAC_USER "build/userdata"
#endif

#ifdef __SWITCH__
static const char *g_game = HP3_SD_DIR "/game", *g_user = HP3_SD_DIR "/user";
#else
static const char *g_game = HP3_MAC_GAME, *g_user = HP3_MAC_USER;
#endif
static char g_args[1024];
static const char *g_lang;  // --lang eng|rus override (NULL -> use HP3.ini [Port] Language)
static int g_dlls_only, g_headless;
static u64 g_deadline_ns;
static const char *g_prof_path;
static double g_prof_after, g_prof_for;
static double g_pgo_dump = 300;
static int g_res_w = -1, g_res_h = -1;  // --res; -1 = default (1280x720 mac / screen size Switch), 0 = untouched
#ifndef __SWITCH__
static u8 *g_stack;
static size_t g_stack_size = RT_HOST_STACK_MAIN;

static void stack_report(void)
{
    size_t pg = (size_t)getpagesize(), n = g_stack_size / pg, lo = n;
#ifdef __linux__
    unsigned char *v = malloc(n);
#else
    char *v = malloc(n);
#endif
    if (v && mincore(g_stack, g_stack_size, v) == 0)
        for (size_t i = 0; i < n && lo == n; i++)
            if (v[i] & 0x7F)
                lo = i;
    free(v);
    fprintf(stderr, "[boot] guest thread stack touched: %zu KB of %zu MB\n", (n - lo) * pg / 1024, g_stack_size >> 20);
}
#endif

static void flush_guest_logs(CPU *c)
{
    static int busy;
    if (busy)
        return;
    busy = 1;
    rt_module *core = rt_module_by_name("Core"), *crt = rt_module_by_name("msvcr70");
    u32 glog_p = core ? rt_module_export(core, "?GLog@@3PAVFOutputDevice@@A", 0) : 0;
    u32 glog = glog_p ? rd32(g_mem, glog_p) : 0;
    u32 flushall = crt ? rt_module_export(crt, "_flushall", 0) : 0;
    if (glog) {
        c->ecx = glog;
        rt_guest_call(c, rd32(g_mem, rd32(g_mem, glog) + 4), 0, NULL);
    }
    if (flushall)
        rt_guest_call(c, flushall, 0, NULL);
}

static int error_hist(char *text, size_t cap)
{
    rt_module *core = rt_module_by_name("Core");
    u32 hist = core ? rt_module_export(core, "?GErrorHist@@3PAGA", 0) : 0;
    if (!hist || !rd16(g_mem, hist))
        return 0;
    hle_w2utf8(hist, text, cap);
    return 1;
}

#ifdef SNX_PGO_GEN
static void pgo_dump(void);
#endif

static void on_trap(CPU *c, u32 addr, const char *what)
{
    fprintf(stderr, "[rt] TRAP at %08x: %s\n", addr, what);
    rt_dump_cpu(c);
    rt_backtrace(c);
    char text[4096];
    if (error_hist(text, sizeof text))
        fprintf(stderr, "[boot] GErrorHist: %s\n", text);
    GuestThread *t = rt_thread_current();
    if (!t || (c->esp > t->stack_lo + 64 && c->esp <= t->stack_hi))
        flush_guest_logs(c);
    hle_file_flush_all();
    rumble_mix_emergency_stop();
    rt_platform_cpu_boost_reset();
#ifdef SNX_PGO_GEN
    pgo_dump();
#endif
    fflush(stderr);
#ifdef __SWITCH__
    fflush(NULL);
    svcExitProcess();
#endif
    abort();
}

static u32 on_modal(const char *title, const char *texts)
{
    if (!strstr(title, "Error") && !strstr(title, "error"))
        return 0;
    char hist[4096] = "";
    error_hist(hist, sizeof hist);
    fprintf(stderr, "[boot] %s: %s\n%s", title, hist, texts);
    fflush(stderr);
#ifdef __SWITCH__
    ErrorApplicationConfig cfg;
    char brief[512];
    snprintf(brief, sizeof brief, "Harry Potter 3 NX: %s\n%.400s", title, hist[0] ? hist : texts);
    if (R_SUCCEEDED(errorApplicationCreate(&cfg, brief, hist[0] ? hist : texts)))
        errorApplicationShow(&cfg);
#endif
    return 1;  // IDOK
}

static u64 g_eh_test_ns;

static void eh_test(void)
{
    GuestThread *t = rt_thread_current();
    rt_module *core = rt_module_by_name("Core");
    if (!t || !core)
        return;
    CPU *c = &t->cpu, saved = *c;
    u32 cls_fn = rt_module_export(core, "?StaticClass@UObject@@SAPAVUClass@@XZ", 0);
    u32 load = rt_module_export(core, "?StaticLoadObject@UObject@@SAPAV1@PAVUClass@@PAV1@PBG2KPAVUPackageMap@@@Z", 0);
    static const char name[] = "Engine.NoSuchObjectForEHTest";
    c->esp -= 64;
    for (u32 i = 0; i < sizeof name; i++)
        wr16(g_mem, c->esp + 2 * i, (u8)name[i]);
    u32 args[6] = {rt_guest_call(c, cls_fn, 0, NULL), 0, c->esp, 0, 0, 0};
    u32 r = rt_guest_call(c, load, 6, args);
    fprintf(stderr, "[boot] SNX_EH_TEST: StaticLoadObject -> %08x, esp %08x (was %08x)\n", r, c->esp + 64, saved.esp);
    *c = saved;
}

static u64 g_err_test_ns;

static void err_test(void)
{
    GuestThread *t = rt_thread_current();
    rt_module *core = rt_module_by_name("Core");
    u32 gerr_p = core ? rt_module_export(core, "?GError@@3PAVFOutputDeviceError@@A", 0) : 0;
    u32 gerr = gerr_p ? rd32(g_mem, gerr_p) : 0;
    if (!t || !gerr)
        return;
    CPU *c = &t->cpu;
    static const char text[] = "SNX_ERR_TEST";
    c->esp -= 64;
    for (u32 i = 0; i < sizeof text; i++)
        wr16(g_mem, c->esp + 2 * i, (u8)text[i]);
    u32 args[2] = {c->esp, 0};
    fprintf(stderr, "[boot] SNX_ERR_TEST: GError->Serialize\n");
    c->ecx = gerr;
    rt_guest_call(c, rd32(g_mem, rd32(g_mem, gerr)), 2, args);
}

static u64 g_uo_dump_ns;
static _Atomic int g_pending_focus;  // 0 = none, 1 = lost, 2 = gained
static _Atomic int g_guest_done;
static _Atomic int g_exit_code;
static _Atomic int g_shutdown_done;
static void boot_shutdown(void);

static u64 g_setres_test_ns;
static int g_setres_test_w, g_setres_test_h;

static void apply_live_setres(int w, int h)
{
    static u32 vp_obj, exec_fn, glog_p;
    GuestThread *t = rt_thread_current();
    if (!t || w <= 0 || h <= 0 || !uo_init())
        return;
    if (!exec_fn) {
        rt_module *windrv = rt_module_by_name("WinDrv");
        rt_module *core = rt_module_by_name("Core");
        exec_fn = windrv ? rt_module_export(windrv, "?Exec@UWindowsViewport@@UAEHPBGAAVFOutputDevice@@@Z", 0) : 0;
        glog_p = core ? rt_module_export(core, "?GLog@@3PAVFOutputDevice@@A", 0) : 0;
    }
    if (!exec_fn || !glog_p)
        return;
    if (vp_obj && uo_at(rd32(g_mem, vp_obj + 4u)) != vp_obj)
        vp_obj = 0;
    if (!vp_obj) {
        u32 cls = uo_find_class("WindowsViewport");
        for (u32 i = 0, n = cls ? uo_count() : 0; i < n; i++) {
            u32 o = uo_at(i);
            if (o && uo_is_a_class(o, cls)) {
                vp_obj = o;
                break;
            }
        }
    }
    u32 glog = rd32(g_mem, glog_p);
    if (!vp_obj || !glog || !rd32(g_mem, vp_obj + 0x74u))
        return;
    char cmd[48];
#ifdef __SWITCH__
    int n = snprintf(cmd, sizeof cmd, "SETRES %dx%df", w, h);
#else
    int n = snprintf(cmd, sizeof cmd, "SETRES %dx%d", w, h);
#endif
    if (n <= 0 || (size_t)n >= sizeof cmd)
        return;
    CPU *c = &t->cpu, saved = *c;
    u32 buf = (saved.esp - 128u) & ~15u;
    for (int i = 0; i <= n; i++)
        wr16(g_mem, buf + 2u * (u32)i, (u8)cmd[i]);
    c->esp = buf - 16u;
    c->ecx = vp_obj + 0x30u;  // FExec subobject in UWindowsViewport
    u32 args[2] = {buf, glog};
    u64 t0 = rt_ticks_ns();
    fprintf(stderr, "[boot] live %s...\n", cmd);
    rt_platform_cpu_boost(1);
    rt_guest_call(c, exec_fn, 2, args);
    rt_platform_cpu_boost(0);
    *c = saved;
    fprintf(stderr, "[boot] live %s done in %.0f ms\n", cmd, (double)(rt_ticks_ns() - t0) / 1e6);
}

static void on_focus(int focused)
{
    fprintf(stderr, "[boot] focus %s\n", focused ? "gained" : "lost");
    input_on_focus(focused);
    if (!focused) {
        rumble_mix_stop_all(0);
        rt_clock_reset_scale();
    }
    rt_clock_pause(!focused);
    openal_pause(!focused);
    u32 hwnd = user32_focus();
    if (hwnd) {
        atomic_store(&g_pending_focus, 0);
        user32_post(hwnd, 0x1C /* WM_ACTIVATEAPP */, focused ? 1u : 0u, 0);
    } else {
        atomic_store(&g_pending_focus, focused ? 2 : 1);
    }
}

static void on_resume(void)
{
    fprintf(stderr, "[boot] resume from sleep\n");
    rumble_mix_stop_all(0);
    rt_clock_reset_scale();
    rt_clock_sync();
}

static void on_screen_mode(int w, int h)
{
    fprintf(stderr, "[boot] screen mode changed: %dx%d\n", w, h);
    user32_set_screen(w, h);
}

static void on_exit_request(void)
{
    fprintf(stderr, "[boot] system exit requested\n");
    u32 hwnd = user32_focus();
    if (hwnd)
        user32_post(hwnd, 0x10 /* WM_CLOSE */, 0, 0);
}

static void pump_hook(void)
{
    int pf = atomic_exchange_explicit(&g_pending_focus, 0, memory_order_acq_rel);
    if (pf) {
        u32 hwnd = user32_focus();
        if (hwnd) {
            user32_post(hwnd, 0x1C /* WM_ACTIVATEAPP */, pf == 2 ? 1u : 0u, 0);
        } else {
            int expected = 0;
            atomic_compare_exchange_strong(&g_pending_focus, &expected, pf);
        }
    }
    if (g_eh_test_ns && rt_ticks_ns() >= g_eh_test_ns) {
        g_eh_test_ns = 0;
        eh_test();
    }
    if (g_err_test_ns && rt_ticks_ns() >= g_err_test_ns) {
        g_err_test_ns = 0;
        err_test();
    }
    if (g_uo_dump_ns && rt_ticks_ns() >= g_uo_dump_ns) {
        g_uo_dump_ns = 0;
        uo_explore();
    }
    if (g_setres_test_ns && rt_ticks_ns() >= g_setres_test_ns) {
        unsigned bw = 0, bh = 0;
        if (!bink_is_playing() && d3d8_frame_ready_for_setres(&bw, &bh)) {
            g_setres_test_ns = 0;
            apply_live_setres(g_setres_test_w, g_setres_test_h);
        }
    }
    if (plat_poll_mode_change(rt_ticks_ns())) {
        unsigned bw = 0, bh = 0;
        if (!bink_is_playing() && d3d8_frame_ready_for_setres(&bw, &bh)) {
            int tw = 1280, th = 720;
            if (plat_is_docked())
                input_docked_res(&tw, &th);
            else
                plat_screen_size(&tw, &th);
            if (tw > 0 && th > 0 && ((unsigned)tw != bw || (unsigned)th != bh))
                apply_live_setres(tw, th);
        } else {
            plat_mark_mode_dirty();
        }
    }
    if (!g_deadline_ns || rt_ticks_ns() < g_deadline_ns)
        return;
    GuestThread *t = rt_thread_current();
    fprintf(stderr, "[boot] --seconds elapsed, exiting\n");
    if (t)
        flush_guest_logs(&t->cpu);
    boot_shutdown();
#ifndef __SWITCH__
    stack_report();
#endif
    exit(0);
}

#ifdef __SWITCH__
alignas(16) u8 __nx_exception_stack[0x40000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);
u32 __nx_exception_ignoredebug = 1;

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
    u64 far = ctx->far.x;
    GuestThread *t = rt_thread_current();
    char what[160];
    if (t && far >= (u64)(uintptr_t)g_mem && far < (u64)(uintptr_t)g_mem + (u64)RT_WINDOW) {
#ifdef SNX_PIN
        t->cpu.eax = (u32)ctx->cpu_gprs[19].x, t->cpu.ecx = (u32)ctx->cpu_gprs[20].x;
        t->cpu.edx = (u32)ctx->cpu_gprs[21].x, t->cpu.ebx = (u32)ctx->cpu_gprs[22].x;
        t->cpu.esp = (u32)ctx->cpu_gprs[23].x, t->cpu.ebp = (u32)ctx->cpu_gprs[24].x;
        t->cpu.esi = (u32)ctx->cpu_gprs[25].x, t->cpu.edi = (u32)ctx->cpu_gprs[26].x;
        const char *regs_note = "registers from the fault context";
#else
        const char *regs_note = "registers are stale";
#endif
        snprintf(what, sizeof what, "guest access violation at %08x (host pc %#llx; %s)",
                 (u32)(far - (u64)(uintptr_t)g_mem), (unsigned long long)ctx->pc.x, regs_note);
    } else
        snprintf(what, sizeof what, "host exception %#x at pc %#llx, far %#llx", ctx->error_desc,
                 (unsigned long long)ctx->pc.x, (unsigned long long)far);
    extern char _start[];
    u64 base = (u64)(uintptr_t)_start, fp = ctx->fp.x, sp = ctx->sp.x;
    fprintf(stderr, "[boot] host pc +%#llx, lr +%#llx (hp3_boot.elf), frames:", (unsigned long long)(ctx->pc.x - base),
            (unsigned long long)(ctx->lr.x - base));
    for (int i = 0; i < 12 && fp >= sp && fp < sp + (512ull << 20) && !(fp & 15); i++) {
        u64 next = ((u64 *)(uintptr_t)fp)[0], ret = ((u64 *)(uintptr_t)fp)[1];
        fprintf(stderr, " +%#llx", (unsigned long long)(ret - base));
        if (next <= fp)
            break;
        fp = next;
    }
    fprintf(stderr, "\n");
    if (t)
        on_trap(&t->cpu, 0, what);
    fprintf(stderr, "[boot] %s\n", what);
    fflush(NULL);
    svcExitProcess();
}
#else
static void on_fault(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    u8 *a = (u8 *)si->si_addr;
    GuestThread *t = rt_thread_current();
    if (!t || a < g_mem || a >= g_mem + 0x100000000ull) {
        signal(sig, SIG_DFL);
        return;
    }
    char what[96];
    snprintf(what, sizeof what, "guest access violation at %08x (host signal %d; registers are stale)",
             (u32)(a - g_mem), sig);
    void *bt[48];
    backtrace_symbols_fd(bt, backtrace(bt, 48), 2);
    on_trap(&t->cpu, 0, what);
}
#endif

#ifdef SNX_PGO_GEN
void __gcov_dump(void);

typedef long long gcov_type;
struct gcov_ic_tuple {
    void *callee;
    gcov_type *counters;
};
__thread struct gcov_ic_tuple __gcov_indirect_call;
void __gcov_topn_values_profiler(gcov_type *counters, gcov_type value);
void __gcov_topn_values_profiler_atomic(gcov_type *counters, gcov_type value);

__attribute__((no_profile_instrument_function)) void __gcov_indirect_call_profiler_v4(gcov_type value, void *cur_func)
{
    if (cur_func == __gcov_indirect_call.callee)
        __gcov_topn_values_profiler(__gcov_indirect_call.counters, value);
    __gcov_indirect_call.callee = NULL;
}

__attribute__((no_profile_instrument_function)) void __gcov_indirect_call_profiler_v4_atomic(gcov_type value,
                                                                                            void *cur_func)
{
    if (cur_func == __gcov_indirect_call.callee)
        __gcov_topn_values_profiler_atomic(__gcov_indirect_call.counters, value);
    __gcov_indirect_call.callee = NULL;
}

static void pgo_dump(void)
{
    static int done;
    if (__atomic_fetch_add(&done, 1, __ATOMIC_RELAXED))
        return;
    u64 t0 = rt_ticks_ns();
    fprintf(stderr, "[pgo] writing profile counters...\n");
    mkdir(HP3_SD_DIR "/pgo", 0755);
    __gcov_dump();
    fprintf(stderr, "[pgo] profile written in %.1f s: " HP3_SD_DIR "/pgo\n", (double)(rt_ticks_ns() - t0) / 1e9);
}

static void *pgo_timer(void *arg)
{
    (void)arg;
    struct timespec ts = {(time_t)g_pgo_dump, (long)((g_pgo_dump - (double)(time_t)g_pgo_dump) * 1e9)};
    while (nanosleep(&ts, &ts) != 0) {
    }
    pgo_dump();
    return NULL;
}
#endif

static void boot_shutdown(void)
{
    if (atomic_exchange(&g_shutdown_done, 1))
        return;
    rt_clock_reset_scale();
    rumble_mix_stop_all(0);
    plat_quit();
    cs_stop();
    nxfps_exit();
    openal_shutdown();
    hle_file_flush_all();
    rt_platform_cpu_boost_reset();
    prof_dump();
#ifdef SNX_PGO_GEN
    pgo_dump();
#endif
    fflush(NULL);
}

#ifdef __SWITCH__
static void exit_process(void)
{
    boot_shutdown();
    svcExitProcess();
}
#endif

static void *boot(void *arg)
{
    (void)arg;
    int rc = 1;
    rt_platform_thread_core(1);
    prof_guest_thread();
    if (rt_process_init(boot_modules, g_game, g_user, "C:\\HP3", g_args) != 0) {
        fprintf(stderr, "[boot] process init failed\n");
        goto done;
    }
    boot_config_set_headless(g_headless);
    boot_config_apply(g_res_w, g_res_h);
    rt_module *exe = rt_module_main();
    if (!exe) {
        fprintf(stderr, "[boot] no hppoa.exe among recompiled modules\n");
        goto done;
    }
    if (rt_module_attach(exe) != 0)
        goto done;
    fprintf(stderr, "[boot] static DLLs initialized\n");
    if (g_dlls_only) {
        rc = 0;
        goto done;
    }
    GuestThread *t = rt_thread_current();
    u32 r = rt_guest_call(&t->cpu, exe->desc->entry, 0, NULL);
    fprintf(stderr, "[boot] hppoa.exe entry returned %u\n", r);
    rc = (int)r;
done:
    atomic_store(&g_exit_code, rc);
    atomic_store(&g_guest_done, 1);
    plat_quit();
    return NULL;
}

int main(int argc, char **argv)
{
#ifdef __SWITCH__
    socketInitializeDefault();
    int nxlink = nxlinkStdio();
#endif
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--game") && i + 1 < argc)
            g_game = argv[++i];
        else if (!strcmp(argv[i], "--user") && i + 1 < argc)
            g_user = argv[++i];
        else if (!strcmp(argv[i], "--lang") && i + 1 < argc) {
            g_lang = argv[++i];
            if (!boot_config_set_language(g_lang)) {
                fprintf(stderr, "invalid --lang '%s' (expected eng or rus)\n", g_lang);
                return 2;
            }
        } else if (!strcmp(argv[i], "--dlls-only"))
            g_dlls_only = 1;
        else if (!strcmp(argv[i], "--headless"))
            g_headless = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            g_deadline_ns = rt_ticks_ns() + (u64)(atof(argv[++i]) * 1e9);
        else if (!strcmp(argv[i], "--res") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &g_res_w, &g_res_h) != 2)
                g_res_w = g_res_h = 0;
        } else if (!strcmp(argv[i], "--env") && i + 1 < argc)
            putenv(argv[++i]);
        else if (!strcmp(argv[i], "--prof") && i + 1 < argc)
            g_prof_path = argv[++i];
        else if (!strcmp(argv[i], "--prof-after") && i + 1 < argc)
            g_prof_after = atof(argv[++i]);
        else if (!strcmp(argv[i], "--prof-for") && i + 1 < argc)
            g_prof_for = atof(argv[++i]);
        else if (!strcmp(argv[i], "--pgo-dump") && i + 1 < argc)
            g_pgo_dump = atof(argv[++i]);
        else if (!strcmp(argv[i], "--")) {
            for (i++; i < argc; i++) {
                strncat(g_args, g_args[0] ? " " : "", sizeof g_args - strlen(g_args) - 1);
                strncat(g_args, argv[i], sizeof g_args - strlen(g_args) - 1);
            }
        } else {
            fprintf(stderr,
                    "usage: %s [--game DIR] [--user DIR] [--lang eng|rus] [--dlls-only] [--headless] [--seconds N] "
                    "[--res WxH|0] [--env NAME=VALUE] [--prof FILE [--prof-after S] [--prof-for S]] "
                    "[--pgo-dump S] [-- game args]\n",
                    argv[0]);
            return 2;
        }
    }
#ifdef __SWITCH__
    if (nxlink < 0) {
        char path[1100], old[1100];
        snprintf(path, sizeof path, "%s/hp3.log", g_user);
        snprintf(old, sizeof old, "%s.old", path);
        mkdir(g_user, 0755);
        remove(old);
        rename(path, old);
        if (freopen(path, "w", stderr)) {
            setvbuf(stderr, NULL, _IOLBF, 0);
            dup2(fileno(stderr), fileno(stdout));
        }
    }
    if (!rt_platform_preflight())
        return 1;
#endif
    g_hle_trace = getenv("SNX_HLE_TRACE") != NULL;
    rt_check_abi = getenv("SNX_CHECK_ABI") != NULL;
    rt_trap_hook = on_trap;
    user32_modal_hook = on_modal;
    const char *eh_test_s = getenv("SNX_EH_TEST");
    if (eh_test_s)
        g_eh_test_ns = rt_ticks_ns() + (u64)(atof(eh_test_s) * 1e9);
    if (getenv("SNX_UO_DUMP"))
        g_uo_dump_ns = rt_ticks_ns() + (u64)(atof(getenv("SNX_UO_DUMP")) * 1e9);
    if (getenv("SNX_ERR_TEST"))
        g_err_test_ns = rt_ticks_ns() + (u64)(atof(getenv("SNX_ERR_TEST")) * 1e9);
    if (getenv("SNX_SETRES_TEST")) {
        double at = 0;
        int w = 0, h = 0;
        if (sscanf(getenv("SNX_SETRES_TEST"), "%lf:%dx%d", &at, &w, &h) == 3 && w > 0 && h > 0) {
            g_setres_test_ns = rt_ticks_ns() + (u64)(at * 1e9);
            g_setres_test_w = w;
            g_setres_test_h = h;
        }
    }
    user32_pump_hook = pump_hook;
    rt_file_size_hook = hle_file_size_known;
    snx_save_notify_hook = ov_notify_save;

    pthread_attr_t a;
    pthread_attr_init(&a);
#ifdef __SWITCH__
    pthread_attr_setstacksize(&a, RT_HOST_STACK_MAIN);
#else
    struct sigaction sa = {0};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    g_stack = mmap(NULL, g_stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_stack == MAP_FAILED)
        return 1;
    pthread_attr_setstack(&a, g_stack, g_stack_size);
    if (!g_prof_path)
        g_prof_path = getenv("SNX_PROF");
#endif
    prof_init(g_prof_path, g_prof_after, g_prof_for);
#ifdef SNX_PGO_GEN
    pthread_t pgo_th;
    fprintf(stderr, "[pgo] instrumented build: profile is written after %.0f s or on exit\n", g_pgo_dump);
    if (pthread_create(&pgo_th, NULL, pgo_timer, NULL) == 0)
        pthread_detach(pgo_th);
#endif
    plat_on_focus = on_focus;
    plat_on_resume = on_resume;
    plat_on_screen_mode = on_screen_mode;
    plat_on_exit_request = on_exit_request;
    if (!g_headless && plat_init() != 0) {
        fprintf(stderr, "[boot] no SDL video, running headless\n");
        g_headless = 1;
    }
    if (g_headless)
        plat_quit();  // ensure plat_window_open() never blocks if invoked in headless mode
    input_init(g_user);
    if (g_lang) {
        input_set_language(g_lang);
        boot_config_set_language(g_lang);
    } else {
        boot_config_set_language(input_language());
    }
#ifdef __SWITCH__
    atexit(exit_process);
    if (g_res_w < 0 && !g_headless) {
        if (plat_is_docked())
            input_docked_res(&g_res_w, &g_res_h);
        else
            plat_screen_size(&g_res_w, &g_res_h);
    }
#else
    atexit(boot_shutdown);
    if (g_res_w < 0 && !g_headless) {
        g_res_w = 1280;
        g_res_h = 720;
    }
#endif
    if (g_res_w > 0)
        user32_set_screen(g_res_w, g_res_h);
    plat_on_event = input_event;
    plat_on_tick = input_tick;

    pthread_t th;
    if (pthread_create(&th, &a, boot, NULL) != 0)
        return 1;
    if (g_headless) {
        pthread_join(th, NULL);
        boot_shutdown();
    } else {
        plat_run();
        for (int i = 0; i < 50 && !atomic_load(&g_guest_done); i++)
            usleep(10000);
        if (atomic_load(&g_guest_done)) {
            pthread_join(th, NULL);
            boot_shutdown();
            plat_shutdown();
        } else {
            atomic_store(&g_shutdown_done, 1);
            rt_clock_reset_scale();
            rumble_mix_emergency_stop();
            nxfps_exit();
            openal_shutdown();
            hle_file_flush_all();
            rt_platform_cpu_boost_reset();
            prof_dump();
#ifdef SNX_PGO_GEN
            pgo_dump();
#endif
            fflush(NULL);
#ifdef __SWITCH__
            svcExitProcess();
#else
            _exit(atomic_load(&g_exit_code));
#endif
        }
    }
#ifndef __SWITCH__
    stack_report();
#endif
    return atomic_load(&g_exit_code);
}
