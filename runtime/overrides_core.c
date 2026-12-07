// Нативные замены функций Core.dll и копий memcpy в модулях (таблица — recomp/overrides.py; game.exe —
// overrides_launch.c).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "runtime/abi.h"
#include "runtime/ini_cache.h"
#include "runtime/process.h"
#include "runtime/rt.h"

// ---------------------------------------------------------------- обход свойств класса
// TFieldIterator<UProperty> (Core.dll, не экспорт): от текущего поля по цепочке Children/Next, затем в
// GetInheritanceSuper, пропускает всё, что не свойство. В цепочке класса после его свойств — его функции, состояния
// и перечисления (у Actor — сотни), и каждое из них — промах кеша: обход свойств объекта (сохранение, сборка мусора,
// копирование значений по умолчанию) у SerializeTaggedProperties при сохранении — четверть кадра. Цепочки полей
// меняются только при загрузке (пакет .u дописывает свойства в уже зарегистрированные нативные классы, UStruct::Link)
// и сборке мусора, и пропуск от первого не-свойства до следующего свойства запоминается: ключ — (структура, поле),
// значение — новые (структура, поле). Link и CollectGarbage сменяют эпоху — кеш забывается; до главного цикла
// (GIsRunning) и пока идёт загрузка (GObjBeginLoadCount) он не используется. Таблица своя у потока.
// SNX_FIELD_CHECK=1 — каждое попадание сверяется с обходом.
#define OBJ_CLASS 0x24u
#define FIELD_NEXT 0x30u
#define STRUCT_CHILDREN 0x40u
#define CLASS_CAST_FLAGS 0x49Cu
#define CAST_PROPERTY 0x8000u
#define VT_INHERITANCE_SUPER 0x80u

#define FN_BITS 14u
#define FN_SIZE (1u << FN_BITS)

typedef struct {
    u32 st, f, st2, f2;
} fn_entry;

typedef struct {
    u32 epoch, used;
    fn_entry e[FN_SIZE];
} fn_cache;

static u32 g_fn_epoch = 1;
static int g_fn_check = -1;
static u32 g_load_count_va, g_running_va;  // Core: UObject::GObjBeginLoadCount, GIsRunning
static __thread fn_cache *t_fn;

static inline int is_property(const u8 *m, u32 f)
{
    return (rd32(m, rd32(m, f + OBJ_CLASS) + CLASS_CAST_FLAGS) & CAST_PROPERTY) != 0;
}

// пропуск оригинала: от (st, f) до свойства или до конца иерархии (0, 0)
static void field_walk(CPU *c, u32 *pst, u32 *pf)
{
    const u8 *m = g_mem;
    u32 st = *pst, f = *pf;
    for (;;) {
        for (; f; f = rd32(m, f + FIELD_NEXT))
            if (is_property(m, f))
                goto out;
        c->ecx = st;
        st = rt_guest_call(c, rd32(m, rd32(m, st) + VT_INHERITANCE_SUPER), 0, NULL);
        if (!st)
            break;
        f = rd32(m, st + STRUCT_CHILDREN);
    }
out:
    *pst = st;
    *pf = f;
}

void ovr_core_field_next(CPU *c)
{
    u8 *m = g_mem;
    u32 it = c->ecx, st = rd32(m, it), f = rd32(m, it + 4);
    c->esp += 4;
    if (!st || (f && is_property(m, f)))
        return;
    if (!g_running_va) {
        rt_module *core = rt_module_by_name("Core");
        g_load_count_va = rt_module_export(core, "?GObjBeginLoadCount@UObject@@0HA", 0);
        g_running_va = rt_module_export(core, "?GIsRunning@@3HA", 0);
        if (!g_load_count_va || !g_running_va)
            g_running_va = 1;  // нет экспортов — кеш выключен (адрес 1 — не ноль)
    }
    fn_cache *t = t_fn;
    if (!g_load_count_va || !rd32(m, g_running_va) || rd32(m, g_load_count_va) ||
        (!t && !(t = t_fn = calloc(1, sizeof *t)))) {
        field_walk(c, &st, &f);
        goto store;
    }
    u32 ep = __atomic_load_n(&g_fn_epoch, __ATOMIC_RELAXED);
    if (t->epoch != ep || t->used > FN_SIZE / 2) {
        memset(t->e, 0, sizeof t->e);
        t->epoch = ep;
        t->used = 0;
    }
    u32 h = ((st * 0x9E3779B1u) ^ (f * 0x85EBCA6Bu)) >> (32 - FN_BITS);
    fn_entry *e;
    for (;; h = (h + 1) & (FN_SIZE - 1)) {
        e = &t->e[h];
        if (e->st == st && e->f == f) {
            if (g_fn_check < 0)
                g_fn_check = getenv("SNX_FIELD_CHECK") != NULL;
            if (g_fn_check) {
                u32 st2 = st, f2 = f;
                field_walk(c, &st2, &f2);
                if (st2 != e->st2 || f2 != e->f2) {
                    fprintf(stderr, "[core] field cache: (%08x, %08x) -> (%08x, %08x), walk (%08x, %08x)\n", st, f,
                            e->st2, e->f2, st2, f2);
                    abort();
                }
            }
            st = e->st2;
            f = e->f2;
            goto store;
        }
        if (!e->st)
            break;
    }
    u32 st0 = st, f0 = f;
    field_walk(c, &st, &f);
    *e = (fn_entry){st0, f0, st, f};
    t->used++;
store:
    wr32(m, it, st);
    wr32(m, it + 4, f);
}

// UObject::CollectGarbage (освобождённые классы) и UStruct::Link (новые поля): кеш обхода свойств устарел
extern void (*const ovr_orig_ovr_core_collect_garbage)(CPU *c);
extern void (*const ovr_orig_ovr_core_struct_link)(CPU *c);

void ovr_core_collect_garbage(CPU *c)
{
    __atomic_add_fetch(&rt_gc_epoch, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_fn_epoch, 1, __ATOMIC_RELAXED);
    RT_ENTER_GEN(c, ovr_orig_ovr_core_collect_garbage);  // оригинал — код гостя
    __atomic_add_fetch(&rt_gc_epoch, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_fn_epoch, 1, __ATOMIC_RELAXED);
}

void ovr_core_struct_link(CPU *c)
{
    __atomic_add_fetch(&g_fn_epoch, 1, __ATOMIC_RELAXED);
    RT_ENTER_GEN(c, ovr_orig_ovr_core_struct_link);  // оригинал — код гостя
    __atomic_add_fetch(&g_fn_epoch, 1, __ATOMIC_RELAXED);
}

// ---------------------------------------------------------------- SaveConfig: перечитывание конфига в умолчания
// UObject::SaveConfig пишет config-свойства объекта в кеш ini (GConfig), сбрасывает изменённые файлы на диск и
// перечитывает конфиг в умолчания всех классов под верхним config-классом цепочки: LoadConfig(1) умолчаний каждого,
// рекурсивно по уровням до верхнего, на каждом — обход всех полей цепочки и GetString на каждое config-свойство. У
// контроллеров это Controller и 51 подкласс. Скрипты SHGame на картах BEANSTALK* (Coin, CoinStack, MoneyBag,
// EnergyKeg, EnergyBar: AnnouncePickup) зовут SaveConfig контроллера героя на каждом подборе: на маке ≈2 мс, три
// четверти из них — это перечитывание. С пропуском ниже и GetString по памяти (overrides_launch.c) — 0,7 мс
// (SNX_CFG_TEST); запись User.ini уходит в фон (runtime/hle/kernel32_file.c).
// LoadConfig умолчаний класса читает только секции [Пакет.Класс] классов своей цепочки (globalconfig — секцию
// класса-владельца, он тоже в цепочке). Перед перечитыванием считается хеш содержимого этих секций во всех файлах
// кеша; совпал с хешем прошлого перечитывания этого класса — значения из ini те же, вызов пропускается. Подбор
// монеты меняет только [ShGame.ShHeroController]: перечитываются 3 класса из 51. Отличие от ПК: умолчание,
// изменённое скриптом без сохранения (default.X = ...), чужой SaveConfig к значению из ini не вернёт.
// SNX_CFG_CHECK=1 — пропусков нет: умолчания пропущенного класса сравниваются до и после LoadConfig.
// Раскладка кеша ini — runtime/ini_cache.h.
extern void (*const ovr_orig_ovr_core_save_config)(CPU *c);
extern void (*const ovr_orig_ovr_core_load_config)(CPU *c);

#define OBJ_INDEX 0x04u
#define OBJ_OUTER 0x18u
#define OBJ_NAME 0x20u
#define FIELD_SUPER 0x2Cu
#define CLASS_DEFAULTS 0x4ECu  // TArray<BYTE> Defaults: данные, число

#define SC_SECS 512u
#define SC_CLASSES 4096u

typedef struct {
    u64 name, body;  // хеш имени (без учёта регистра) и содержимого, body = 0 — ещё не считан
    u32 sec;
} sc_sec;

static struct {
    u32 body_lo, gconfig_va, names_va;  // SaveConfig (тело), адрес GConfig, FName::Names
    int depth, ready;                   // вложенность SaveConfig; таблица секций собрана
    u32 obj;                            // объект текущего SaveConfig (обход классов ниже)
    u32 nsec, loaded, skipped;
    sc_sec sec[SC_SECS];
    struct {
        u32 cls, epoch;
        u64 hash;
    } cls[SC_CLASSES];
} g_sc;

#define FNV_INIT 0xcbf29ce484222325ull
static inline u64 fnv(u64 h, u32 v) { return (h ^ v) * 0x100000001b3ull; }

static u64 hash_wstr(u64 h, u32 p, u32 n, int fold)  // FString гостя: n символов с нулём
{
    for (u32 i = 0; p && i < n; i++) {
        u32 ch = rd16(g_mem, p + 2 * i);
        if (!ch)
            break;
        h = fnv(h, fold && ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    return h;
}

static u64 hash_fname(u64 h, u32 obj)  // имя объекта (FNameEntry: строка с +0xC)
{
    u32 idx = rd32(g_mem, obj + OBJ_NAME), n = rd32(g_mem, g_sc.names_va + TARRAY_NUM);
    u32 e = idx < n ? rd32(g_mem, rd32(g_mem, g_sc.names_va) + 4 * idx) : 0;
    return e ? hash_wstr(h, e + 0xC, 1024, 1) : fnv(h, 0xFFFFFFFFu);
}

// все секции всех файлов кеша: хеш имени; содержимое — при первом запросе
static int sc_collect(void)
{
    u32 cfg = rd32(g_mem, g_sc.gconfig_va), files = rd32(g_mem, cfg + CFG_FILES);
    u32 nf = rd32(g_mem, cfg + CFG_FILES + TARRAY_NUM);
    g_sc.nsec = 0;
    for (u32 i = 0; i < nf; i++) {
        u32 f = files + i * CFG_FILE_SIZE, secs = rd32(g_mem, f + CFG_FILE_SECS);
        u32 ns = rd32(g_mem, f + CFG_FILE_SECS + TARRAY_NUM);
        for (u32 j = 0; j < ns; j++) {
            if (g_sc.nsec == SC_SECS)
                return 0;
            u32 s = secs + j * CFG_SEC_SIZE;
            g_sc.sec[g_sc.nsec++] = (sc_sec){hash_wstr(FNV_INIT, rd32(g_mem, s + 4), rd32(g_mem, s + 8), 1), 0, s};
        }
    }
    return 1;
}

static u64 sc_body(sc_sec *s)
{
    if (!s->body) {
        u32 kv = rd32(g_mem, s->sec + CFG_SEC_PAIRS), n = rd32(g_mem, s->sec + CFG_SEC_PAIRS + TARRAY_NUM);
        u64 h = fnv(FNV_INIT, n);
        for (u32 i = 0; i < n; i++) {
            u32 p = kv + i * CFG_KV_SIZE;
            h = fnv(hash_wstr(h, rd32(g_mem, p + 4), rd32(g_mem, p + 8), 0), '=');
            h = fnv(hash_wstr(h, rd32(g_mem, p + 0x10), rd32(g_mem, p + 0x14), 0), '\n');
        }
        s->body = h | 1;
    }
    return s->body;
}

// GetPathName: имена внешних объектов от самого внешнего через точку
static u64 hash_path(u64 h, u32 obj, int depth)
{
    u32 outer = rd32(g_mem, obj + OBJ_OUTER);
    if (outer && depth < 16)
        h = fnv(hash_path(h, outer, depth + 1), '.');
    return hash_fname(h, obj);
}

// содержимое секций [Пакет.Класс] цепочки класса во всех файлах кеша
static u64 sc_class_hash(u32 cls)
{
    u64 h = FNV_INIT;
    for (u32 k = cls, depth = 0; k && depth < 64; k = rd32(g_mem, k + FIELD_SUPER), depth++) {
        u64 name = hash_path(FNV_INIT, k, 0);
        h = fnv(h, (u32)name);
        for (u32 i = 0; i < g_sc.nsec; i++)
            if (g_sc.sec[i].name == name) {
                u64 b = sc_body(&g_sc.sec[i]);
                h = fnv(fnv(fnv(h, i), (u32)b), (u32)(b >> 32));
            }
    }
    return h;
}

void ovr_core_save_config(CPU *c)
{
    u32 obj = c->ecx;
    if (!g_sc.gconfig_va) {
        rt_module *core = rt_module_by_name("Core");
        u32 ex = rt_module_export(core, "?SaveConfig@UObject@@QAEXKPBG@Z", 0);
        g_sc.gconfig_va = rt_module_export(core, "?GConfig@@3PAVFConfigCache@@A", 0);
        g_sc.names_va = rt_module_export(core, "?Names@FName@@0V?$TArray@PAUFNameEntry@@@@A", 0);
        // экспорт — переходник инкрементальной компоновки (jmp rel32) на тело
        g_sc.body_lo = ex && g_mem[ex] == 0xE9 ? ex + 5 + rd32(g_mem, ex + 1) : ex;
        if (!g_sc.gconfig_va || !g_sc.names_va)
            g_sc.body_lo = 0;  // кеш не найти — без пропусков
    }
    u32 loaded = g_sc.loaded, skipped = g_sc.skipped, outer = g_sc.obj;
    g_sc.obj = obj;
    g_sc.ready = 0;
    g_sc.loaded = g_sc.skipped = 0;
    g_sc.depth++;
    u64 t0 = rt_ticks_ns(), file0 = __atomic_load_n(&rt_file_ns, __ATOMIC_RELAXED);
    RT_ENTER_GEN(c, ovr_orig_ovr_core_save_config);  // оригинал — код гостя
    g_sc.depth--;
    // строка — только для замеров или долгого вызова: на Switch fprintf через nxlink или в snx.log на SD стоит
    // больше миллисекунды, а скрипт зовёт SaveConfig на каждой монете
    static int verbose = -1;
    if (verbose < 0)
        verbose = getenv("SNX_CFG_TEST") || cfg_check();
    double ms = (double)(rt_ticks_ns() - t0) / 1e6;
    if (verbose || ms >= 30) {
        char cls[64] = "";
        u32 k = rd32(g_mem, obj + OBJ_CLASS), idx = rd32(g_mem, k + OBJ_NAME);
        u32 e = g_sc.names_va && idx < rd32(g_mem, g_sc.names_va + 4) ? rd32(g_mem, rd32(g_mem, g_sc.names_va) + 4 * idx) : 0;
        for (u32 i = 0; e && i < sizeof cls - 1; i++)
            if (!(cls[i] = (char)rd16(g_mem, e + 0xC + 2 * i)))
                break;
        fprintf(stderr, "[core] SaveConfig(%s): %.1f ms (files %.1f ms), defaults reloaded for %u of %u classes\n", cls,
                ms, (double)(__atomic_load_n(&rt_file_ns, __ATOMIC_RELAXED) - file0) / 1e6, g_sc.loaded,
                g_sc.loaded + g_sc.skipped);
    }
    g_sc.ready = 0;  // таблица секций — только на время одного SaveConfig (вложенный собирает свою)
    g_sc.loaded = loaded;
    g_sc.obj = outer;
    g_sc.skipped = skipped;
}

void ovr_core_load_config(CPU *c)
{
    u32 obj = c->ecx, ret = rd32(g_mem, c->esp);
    u32 propagate = rd32(g_mem, c->esp + 4), cls_arg = rd32(g_mem, c->esp + 8), file = rd32(g_mem, c->esp + 12);
    // только перечитывание из цикла SaveConfig: LoadConfig(1, NULL, NULL) у умолчаний класса
    if (!g_sc.depth || !g_sc.body_lo || ret - g_sc.body_lo >= 0x600u || propagate != 1 || cls_arg || file ||
        rd32(g_mem, obj + OBJ_INDEX) != 0xFFFFFFFFu) {
        RT_ENTER_GEN(c, ovr_orig_ovr_core_load_config);  // оригинал — код гостя
        return;
    }
    if (!g_sc.ready)
        g_sc.ready = sc_collect() ? 1 : -1;
    u32 cls = rd32(g_mem, obj + OBJ_CLASS);
    if (g_sc.ready < 0) {  // секций больше таблицы — без пропусков
        g_sc.loaded++;
        RT_ENTER_GEN(c, ovr_orig_ovr_core_load_config);  // оригинал — код гостя
        return;
    }
    u64 h = sc_class_hash(cls);
    u32 slot = (cls * 0x9E3779B1u) >> 20;  // 12 бит: SC_CLASSES
    for (u32 n = 0; n < SC_CLASSES && g_sc.cls[slot].cls && g_sc.cls[slot].cls != cls; n++)
        slot = (slot + 1) & (SC_CLASSES - 1);
    if (g_sc.cls[slot].cls && g_sc.cls[slot].cls != cls) {  // таблица полна — заново
        memset(g_sc.cls, 0, sizeof g_sc.cls);
        slot = (cls * 0x9E3779B1u) >> 20;
    }
    u32 gc_ep = __atomic_load_n(&rt_gc_epoch, __ATOMIC_RELAXED);
    int same = g_sc.cls[slot].cls == cls && g_sc.cls[slot].epoch == gc_ep && g_sc.cls[slot].hash == h;
    g_sc.cls[slot].cls = cls;
    g_sc.cls[slot].epoch = gc_ep;
    g_sc.cls[slot].hash = h;
    if (same && !cfg_check()) {
        g_sc.skipped++;
        c->esp += 16;  // thiscall, три аргумента: ret 12
        return;
    }
    if (!same) {
        g_sc.loaded++;
        RT_ENTER_GEN(c, ovr_orig_ovr_core_load_config);  // оригинал — код гостя
        return;
    }
    // SNX_CFG_CHECK: пропустили бы — умолчания должны остаться прежними
    g_sc.skipped++;
    u32 data = rd32(g_mem, cls + CLASS_DEFAULTS), size = rd32(g_mem, cls + CLASS_DEFAULTS + TARRAY_NUM);
    u8 *before = size ? calloc(1, size + 4) : NULL;
    if (before)
        memcpy(before, g_mem + data, size);
    RT_ENTER_GEN(c, ovr_orig_ovr_core_load_config);  // оригинал — код гостя
    for (u32 i = 0; before && i < size && data == rd32(g_mem, cls + CLASS_DEFAULTS); i += 4)
        if (memcmp(before + i, g_mem + data + i, size - i < 4 ? size - i : 4))
            fprintf(stderr, "[core] SNX_CFG_CHECK: class %08x defaults +%x changed: %08x -> %08x\n", cls, i,
                    rd32(before, i), rd32(g_mem, data + i));
    free(before);
}

// ---------------------------------------------------------------- обход классов из SaveConfig
// Core.dll!0x10125a00 — TObjectIterator<T>::operator++ (одна копия шаблона на все T; итератор: Class, Index):
// следующий объект GObjObjects, который IsA(Class), или Index = Num. SaveConfig после записи ini обходит так все
// классы (TObjectIterator<UClass>) и перечитывает умолчания тех, что IsChildOf(верхний config-класс цепочки
// объекта): на каждой монете — весь массив объектов, у каждого читается Class; на Switch ≈2,8 мс промахов кеша.
// Для вызовов из SaveConfig (по адресу возврата) следующий индекс берётся из списка подклассов верхнего класса:
// остальные классы цикл SaveConfig всё равно пропускает. Список строится полным обходом и годен, пока не было
// UStruct::Link и сборки мусора (g_fn_epoch): класс из пакета до исполнения скрипта проходит Link
// (ULinkerLoad::Preload в EndLoad), нативные регистрируются при старте. Каждый индекс из списка проверяется заново
// (объект на месте, IsA, IsChildOf). SNX_CFG_CHECK=1 — каждый шаг сверяется с оригиналом.
extern void (*const ovr_orig_ovr_core_objit_next)(CPU *c);

#define CLASS_FLAGS 0x49Cu
#define CLASS_CONFIG 0x4u

static struct {
    u32 objs_va, uclass;  // GObjObjects (TArray), UClass::PrivateStaticClass; uclass = 1 — не найдены
    u32 base, epoch, n, cap;
    u32 *idx;  // индексы подклассов base по возрастанию (эпоха epoch)
} g_oi;

static int oi_child(u32 k, u32 base)  // UStruct::IsChildOf: цепочка SuperField
{
    for (u32 d = 0; k && d < 64; k = rd32(g_mem, k + FIELD_SUPER), d++)
        if (k == base)
            return 1;
    return 0;
}

// объект i — класс (IsA(UClass)) и подкласс base
static int oi_match(u32 arr, u32 num, u32 i, u32 base)
{
    u32 o = i < num ? rd32(g_mem, arr + 4 * i) : 0;
    return o && oi_child(rd32(g_mem, o + OBJ_CLASS), g_oi.uclass) && oi_child(o, base);
}

void ovr_core_objit_next(CPU *c)
{
    u32 it = c->ecx, ret = rd32(g_mem, c->esp);
    if (g_sc.depth && !g_oi.uclass) {
        rt_module *core = rt_module_by_name("Core");
        g_oi.objs_va = core ? rt_module_export(core, "?GObjObjects@UObject@@0V?$TArray@PAVUObject@@@@A", 0) : 0;
        g_oi.uclass = core ? rt_module_export(core, "?PrivateStaticClass@UClass@@0V1@A", 0) : 0;
        if (!g_oi.objs_va || !g_oi.uclass)
            g_oi.uclass = 1;
    }
    if (!g_sc.depth || !g_sc.obj || !g_sc.body_lo || ret - g_sc.body_lo >= 0x600u || g_oi.uclass <= 1 ||
        rd32(g_mem, it) != g_oi.uclass) {
        RT_ENTER_GEN(c, ovr_orig_ovr_core_objit_next);  // оригинал — код гостя
        return;
    }
    // верхний config-класс, как в SaveConfig (Core.dll!0x10165071): пока у предка есть CLASS_Config
    u32 base = rd32(g_mem, g_sc.obj + OBJ_CLASS);
    for (u32 s, d = 0; d < 64 && (s = rd32(g_mem, base + FIELD_SUPER)) && (rd32(g_mem, s + CLASS_FLAGS) & CLASS_CONFIG); d++)
        base = s;
    u32 arr = rd32(g_mem, g_oi.objs_va), num = rd32(g_mem, g_oi.objs_va + TARRAY_NUM);
    u32 epoch = __atomic_load_n(&g_fn_epoch, __ATOMIC_RELAXED);
    if (!g_oi.idx || g_oi.base != base || g_oi.epoch != epoch) {
        g_oi.n = 0;
        for (u32 i = 0; i < num; i++)
            if (oi_match(arr, num, i, base)) {
                if (g_oi.n == g_oi.cap) {
                    u32 *p = realloc(g_oi.idx, (g_oi.cap = g_oi.cap ? 2 * g_oi.cap : 64) * sizeof *p);
                    if (!p) {
                        free(g_oi.idx);
                        g_oi.idx = NULL, g_oi.n = g_oi.cap = 0;
                        RT_ENTER_GEN(c, ovr_orig_ovr_core_objit_next);  // оригинал — код гостя
                        return;
                    }
                    g_oi.idx = p;
                }
                g_oi.idx[g_oi.n++] = i;
            }
        g_oi.base = base, g_oi.epoch = epoch;
    }
    s32 index = (s32)rd32(g_mem, it + 4);
    u32 lo = 0, hi = g_oi.n;  // первый индекс списка больше index
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if ((s64)g_oi.idx[mid] <= (s64)index)
            lo = mid + 1;
        else
            hi = mid;
    }
    u32 next = num;
    for (; lo < g_oi.n; lo++)
        if (oi_match(arr, num, g_oi.idx[lo], base)) {
            next = g_oi.idx[lo];
            break;
        }
    if (cfg_check()) {  // оригинал: шаги до подкласса base или конца
        u32 sp = c->esp, want;
        for (;;) {
            RT_ENTER_GEN(c, ovr_orig_ovr_core_objit_next);  // оригинал — код гостя; адрес возврата остаётся на sp
            c->esp = sp;
            want = rd32(g_mem, it + 4);
            if (want >= num || oi_match(arr, num, want, base))
                break;
        }
        if (want != next)
            fprintf(stderr, "[core] SNX_CFG_CHECK: class iterator after %d: %u, original %u\n", index, next, want);
    }
    wr32(g_mem, it + 4, next);
    c->eax = next < num ? g_oi.uclass : next;  // как у оригинала: найденный класс цепочки или индекс конца
    c->edx = g_oi.uclass;
    c->esp += 4;
}

// ---------------------------------------------------------------- memcpy модулей
// Своя копия у каждой DLL (из статического CRT, cdecl dst, src, n): на SSE — выравнивание и хвост переходами по
// вычисленному адресу (jmp ecx), а это поиск функции по адресу на каждом переходе. Зовут её и на 1–4 байта
// (FArchiveFileWriter::Serialize на каждое поле при сохранении).
void ovr_memcpy(CPU *c)
{
    u32 dst = rd32(g_mem, c->esp + 4), src = rd32(g_mem, c->esp + 8), n = rd32(g_mem, c->esp + 12);
    memmove(g_mem + dst, g_mem + src, n);
    c->eax = dst;
    c->esp += 4;
}

// ---------------------------------------------------------------- быстрые листья Core.dll (appMemcmp, FBox, FVector)
// Слабые определения NULL вынесены в runtime/ovr_orig_weak.c (чтобы GCC с -fvisibility=hidden не сворачивал
// const-указатели в NULL в этом TU). В сборках с Core.dll сильные определения из core_table.c их перекрывают.
extern void (*const ovr_orig_ovr_core_box_add_vec)(CPU *c);
extern void (*const ovr_orig_ovr_core_vec_safe_normal)(CPU *c);
extern void (*const ovr_orig_ovr_core_vec_normalize)(CPU *c);

static inline int core_math_check(void)
{
    static int v = -1;
    if (v < 0)
        v = getenv("SNX_MATH_CHECK") != NULL;
    return v;
}

// Core.dll!0x101286b0 (экспорт 0x101028a6, appMemcmp): cdecl int appMemcmp(const void *a, const void *b, int n).
// Оригинал через repe cmpsb + sbb возвращает строго -1, 0 или +1 (а не разность байтов).
void ovr_core_memcmp(CPU *c)
{
    u32 a = rd32(g_mem, c->esp + 4u);
    u32 b = rd32(g_mem, c->esp + 8u);
    u32 n = rd32(g_mem, c->esp + 12u);
    int r = n ? memcmp(g_mem + a, g_mem + b, n) : 0;
    c->eax = r < 0 ? 0xFFFFFFFFu : r > 0 ? 1u : 0u;
    c->esp += 4u;
}

// Core.dll!0x101186c0 (экспорт 0x10101aff, FBox::operator+=(const FVector &)): thiscall, ret 4, eax = this.
// Раскладка FBox: +0x00 Min (3 float), +0x0C Max (3 float), +0x18 IsValid (u8).
static void box_add_vec_apply(u8 *m, u32 box, u32 vec)
{
    if (m[box + 0x18u]) {
        float vx = rdf32(m, vec), vy = rdf32(m, vec + 4u), vz = rdf32(m, vec + 8u);
        float minx = rdf32(m, box), miny = rdf32(m, box + 4u), minz = rdf32(m, box + 8u);
        float maxx = rdf32(m, box + 0x0Cu), maxy = rdf32(m, box + 0x10u), maxz = rdf32(m, box + 0x14u);
        // Побитово как x87 fcomp/fnstsw в оригинале (включая NaN): Min = (Min <= V ? Min : V), Max = (Max >= V ? Max : V)
        wrf32(m, box, minx <= vx ? minx : vx);
        wrf32(m, box + 4u, miny <= vy ? miny : vy);
        wrf32(m, box + 8u, minz <= vz ? minz : vz);
        wrf32(m, box + 0x0Cu, maxx >= vx ? maxx : vx);
        wrf32(m, box + 0x10u, maxy >= vy ? maxy : vy);
        wrf32(m, box + 0x14u, maxz >= vz ? maxz : vz);
    } else {
        u32 x = rd32(m, vec), y = rd32(m, vec + 4u), z = rd32(m, vec + 8u);
        wr32(m, box, x);
        wr32(m, box + 4u, y);
        wr32(m, box + 8u, z);
        wr32(m, box + 0x0Cu, x);
        wr32(m, box + 0x10u, y);
        wr32(m, box + 0x14u, z);
        m[box + 0x18u] = 1u;
    }
}

void ovr_core_box_add_vec(CPU *c)
{
    u8 *m = g_mem;
    u32 box = c->ecx, vec = rd32(m, c->esp + 4u);
    if (core_math_check() && ovr_orig_ovr_core_box_add_vec) {
        u8 before[25], ours[25];
        memcpy(before, m + box, sizeof before);
        box_add_vec_apply(m, box, vec);
        memcpy(ours, m + box, sizeof ours);
        memcpy(m + box, before, sizeof before);
        RT_ENTER_GEN(c, ovr_orig_ovr_core_box_add_vec);
        if (c->eax != box || memcmp(ours, m + box, sizeof ours) != 0)
            fprintf(stderr, "[core] SNX_MATH_CHECK: FBox::+= mismatch (eax %08x vs %08x)\n", c->eax, box);
        return;
    }
    box_add_vec_apply(m, box, vec);
    c->eax = box;
    c->esp += 8u;  // thiscall, один аргумент: ret 4
}

// Core.dll!0x1014ad30 (экспорт 0x10103c97, FVector::SafeNormal): thiscall с sret [esp+4], ret 4, eax = out.
// Порог — константа double 1e-8 (Core.dll!0x101904c8). Для X и Y масштаб усечён до float (fst [esp+4] в 1014ad8c),
// для Z — double; при sq < 1e-8 возвращается {0, 0, 0}.
static void vec_safe_normal_apply(u8 *m, u32 v, u32 out)
{
    double x = (double)rdf32(m, v);
    double y = (double)rdf32(m, v + 4u);
    double z = (double)rdf32(m, v + 8u);
    double sq = x * x + y * y + z * z;
    if (sq < 1e-8) {
        wr32(m, out, 0u);
        wr32(m, out + 4u, 0u);
        wr32(m, out + 8u, 0u);
        return;
    }
    double s = 1.0 / sqrt(sq);
    float sf = (float)s;
    wrf32(m, out, (float)((double)sf * x));
    wrf32(m, out + 4u, (float)((double)sf * y));
    wrf32(m, out + 8u, (float)(s * z));
}

void ovr_core_vec_safe_normal(CPU *c)
{
    u8 *m = g_mem;
    u32 v = c->ecx, out = rd32(m, c->esp + 4u);
    if (core_math_check() && ovr_orig_ovr_core_vec_safe_normal) {
        u8 before_out[12], ours[12];
        memcpy(before_out, m + out, sizeof before_out);
        vec_safe_normal_apply(m, v, out);
        memcpy(ours, m + out, sizeof ours);
        memcpy(m + out, before_out, sizeof before_out);
        RT_ENTER_GEN(c, ovr_orig_ovr_core_vec_safe_normal);
        if (c->eax != out || memcmp(ours, m + out, sizeof ours) != 0)
            fprintf(stderr, "[core] SNX_MATH_CHECK: FVector::SafeNormal mismatch (eax %08x vs %08x)\n", c->eax, out);
        return;
    }
    vec_safe_normal_apply(m, v, out);
    c->eax = out;
    c->esp += 8u;  // thiscall, sret: ret 4
}

// Core.dll!0x1010cd60 (экспорт 0x101010b4, FVector::Normalize): thiscall без аргументов, ret, eax = 1/0.
// Порог — double 1e-8 (Core.dll!0x101904c8); при sq < 1e-8 или NaN возвращает 0 и не меняет вектор.
static u32 vec_normalize_apply(u8 *m, u32 v)
{
    double x = (double)rdf32(m, v);
    double y = (double)rdf32(m, v + 4u);
    double z = (double)rdf32(m, v + 8u);
    double sq = x * x + y * y + z * z;
    if (!(sq >= 1e-8))
        return 0u;
    double s = 1.0 / sqrt(sq);
    wrf32(m, v, (float)(s * x));
    wrf32(m, v + 4u, (float)(s * y));
    wrf32(m, v + 8u, (float)(s * z));
    return 1u;
}

void ovr_core_vec_normalize(CPU *c)
{
    u8 *m = g_mem;
    u32 v = c->ecx;
    if (core_math_check() && ovr_orig_ovr_core_vec_normalize) {
        u8 before[12], ours[12];
        memcpy(before, m + v, sizeof before);
        u32 r = vec_normalize_apply(m, v);
        memcpy(ours, m + v, sizeof ours);
        memcpy(m + v, before, sizeof before);
        RT_ENTER_GEN(c, ovr_orig_ovr_core_vec_normalize);
        if (c->eax != r || memcmp(ours, m + v, sizeof ours) != 0)
            fprintf(stderr, "[core] SNX_MATH_CHECK: FVector::Normalize mismatch (got %u, orig %u)\n", r, c->eax);
        return;
    }
    c->eax = vec_normalize_apply(m, v);
    c->esp += 4u;  // thiscall без аргументов: ret
}

// ---------------------------------------------------------------- Core: рефлексия, FMemStack, FMatrix, FCoords, VM
extern void (*const ovr_orig_ovr_core_matrix_mul)(CPU *c);
extern void (*const ovr_orig_ovr_core_matrix_mul_eq)(CPU *c);
extern void (*const ovr_orig_ovr_core_coords_mul_eq)(CPU *c);
extern void (*const ovr_orig_ovr_core_find_func_checked)(CPU *c);
extern void (*const ovr_orig_ovr_core_memstack_push)(CPU *c);
extern void (*const ovr_orig_ovr_core_struct_copy)(CPU *c);
extern void (*const ovr_orig_ovr_core_exec_instance_var)(CPU *c);
extern void (*const ovr_orig_ovr_core_exec_local_var)(CPU *c);
extern void (*const ovr_orig_ovr_core_exec_default_var)(CPU *c);

static inline int core_float_near(float a, float b, float abs_eps, float rel_eps)
{
    if (a == b)
        return 1;
    if (isnan(a) && isnan(b))
        return 1;
    float d = fabsf(a - b);
    float s = fmaxf(fabsf(a), fabsf(b));
    return d <= fmaxf(abs_eps, rel_eps * s);
}

// Core.dll!0x1013eaf0 (UObject::FindObjectField, thiscall, ret 8): поиск в 256-бакетной хеш-таблице StateNode / Class.
static inline u32 find_object_field_impl(const u8 *m, u32 obj, u32 fname, u32 global)
{
    u32 bucket_off = 0x9Cu + (fname & 0xFFu) * 4u;
    u32 sf = rd32(m, obj + 0x0Cu);
    if (sf && !global) {
        u32 sn = rd32(m, sf + 0x1Cu);
        if (sn) {
            for (u32 f = rd32(m, sn + bucket_off); f; f = rd32(m, f + 0x34u))
                if (rd32(m, f + 0x20u) == fname)
                    return f;
        }
    }
    u32 cls = rd32(m, obj + 0x24u);
    if (cls) {
        for (u32 f = rd32(m, cls + bucket_off); f; f = rd32(m, f + 0x34u))
            if (rd32(m, f + 0x20u) == fname)
                return f;
    }
    return 0u;
}

void ovr_core_find_object_field(CPU *c)
{
    const u8 *m = g_mem;
    u32 fname = rd32(m, c->esp + 4u);
    u32 global = rd32(m, c->esp + 8u);
    c->eax = find_object_field_impl(m, c->ecx, fname, global);
    c->esp += 12u;  // thiscall, 2 аргумента: ret 8
}

// Core.dll!0x1013eb60 (UObject::FindFunction, thiscall, ret 8): FindObjectField + CASTCLASS_UFunction (0x80000).
void ovr_core_find_func(CPU *c)
{
    const u8 *m = g_mem;
    u32 fname = rd32(m, c->esp + 4u);
    u32 global = rd32(m, c->esp + 8u);
    u32 f = find_object_field_impl(m, c->ecx, fname, global);
    if (f && (rd32(m, rd32(m, f + OBJ_CLASS) + CLASS_CAST_FLAGS) & 0x80000u) == 0u)
        f = 0u;
    c->eax = f;
    c->esp += 12u;
}

// Core.dll!0x10141070 (UObject::FindFunctionChecked, thiscall, ret 8): быстрый путь без лога ошибки.
static u32 g_is_scriptable_va;

void ovr_core_find_func_checked(CPU *c)
{
    const u8 *m = g_mem;
    if (!g_is_scriptable_va) {
        rt_module *core = rt_module_by_name("Core");
        g_is_scriptable_va = core ? rt_module_export(core, "?GIsScriptable@@3HA", 0) : 0u;
        if (!g_is_scriptable_va)
            g_is_scriptable_va = 1u;
    }
    if (g_is_scriptable_va <= 1u) {
        if (ovr_orig_ovr_core_find_func_checked)
            RT_ENTER_GEN(c, ovr_orig_ovr_core_find_func_checked);
        else {
            c->eax = 0u;
            c->esp += 12u;
        }
        return;
    }
    if (!rd32(m, g_is_scriptable_va)) {
        c->eax = 0u;
        c->esp += 12u;
        return;
    }
    u32 fname = rd32(m, c->esp + 4u);
    u32 global = rd32(m, c->esp + 8u);
    u32 f = find_object_field_impl(m, c->ecx, fname, global);
    if (f && (rd32(m, rd32(m, f + OBJ_CLASS) + CLASS_CAST_FLAGS) & 0x80000u) != 0u) {
        c->eax = f;
        c->esp += 12u;
        return;
    }
    // Функция не найдена — отдаём оригиналу (он запишет предупреждение в лог и вернёт 0).
    if (ovr_orig_ovr_core_find_func_checked)
        RT_ENTER_GEN(c, ovr_orig_ovr_core_find_func_checked);
    else {
        c->eax = 0u;
        c->esp += 12u;
    }
}

// Core.dll!0x10103650 (UObject::IsProbing, thiscall, ret 4): 64-битная маска ProbeMask без __allshl.
void ovr_core_is_probing(CPU *c)
{
    const u8 *m = g_mem;
    s32 fn = (s32)rd32(m, c->esp + 4u);
    u32 res = 1u;
    if (fn >= 0x12c && fn < 0x16c) {
        u32 sf = rd32(m, c->ecx + 0x0Cu);
        if (sf) {
            u64 mask = (u64)rd32(m, sf + 0x20u) | ((u64)rd32(m, sf + 0x24u) << 32);
            res = (mask & (1ull << (u32)(fn - 0x12c))) != 0ull ? 1u : 0u;
        }
    }
    c->eax = res;
    c->esp += 8u;  // thiscall, 1 аргумент: ret 4
}

// Core.dll!0x10103aa0 (FMemStack::PushBytes, thiscall, ret 8): быстрый bump-аллокатор; при нехватке чанка — оригинал.
void ovr_core_memstack_push(CPU *c)
{
    u8 *m = g_mem;
    u32 st = c->ecx;
    u32 alloc = rd32(m, c->esp + 4u);
    u32 align = rd32(m, c->esp + 8u);
    u32 top = rd32(m, st);
    u32 end = rd32(m, st + 4u);
    u32 aligned = (top + align - 1u) & ~(align - 1u);
    u32 ntop = aligned + alloc;
    if (align && aligned >= top && ntop >= aligned && ntop <= end) {
        wr32(m, st, ntop);
        c->eax = aligned;
        c->esp += 12u;  // thiscall, 2 аргумента: ret 8
        return;
    }
    if (ovr_orig_ovr_core_memstack_push)
        RT_ENTER_GEN(c, ovr_orig_ovr_core_memstack_push);
    else {
        c->eax = 0u;
        c->esp += 12u;
    }
}

// Core.dll!0x10107e80 (FMatrix::operator*, ret 0x44) и 0x10108130 (FMatrix::operator*=, ret 0x40): NEON 4×4.
static inline void matrix_mul_impl(const float a[16], const float b[16], float out[16])
{
#if defined(__aarch64__)
    float32x4_t b0 = vld1q_f32(b + 0);
    float32x4_t b1 = vld1q_f32(b + 4);
    float32x4_t b2 = vld1q_f32(b + 8);
    float32x4_t b3 = vld1q_f32(b + 12);
    for (int i = 0; i < 4; i++) {
        float32x4_t ai = vld1q_f32(a + i * 4);
        float32x4_t r = vmulq_laneq_f32(b0, ai, 0);
        r = vfmaq_laneq_f32(r, b1, ai, 1);
        r = vfmaq_laneq_f32(r, b2, ai, 2);
        r = vfmaq_laneq_f32(r, b3, ai, 3);
        vst1q_f32(out + i * 4, r);
    }
#else
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            out[i * 4 + j] = a[i * 4 + 0] * b[0 + j] + a[i * 4 + 1] * b[4 + j] +
                             a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
        }
    }
#endif
}

static __attribute__((noinline)) void matrix_mul_check_slow(CPU *c, u32 out_va, const float r[16],
                                                            void (*const orig)(CPU *), const char *tag)
{
    u8 *m = g_mem;
    RT_ENTER_GEN(c, orig);
    float w[16];
    memcpy(w, m + out_va, sizeof w);
    static int logged = 0;
    for (int i = 0; i < 16; i++) {
        if (!core_float_near(r[i], w[i], 1e-4f, 1e-4f)) {
            if (logged++ < 32)
                fprintf(stderr, "[core] SNX_MATH_CHECK: %s [%d] got %.6f orig %.6f\n", tag, i, r[i], w[i]);
            break;
        }
    }
}

void ovr_core_matrix_mul(CPU *c)
{
    u8 *m = g_mem;
    u32 a_va = c->ecx;
    u32 out_va = rd32(m, c->esp + 4u);
    u32 b_va = c->esp + 8u;
    float a[16], b[16], r[16];
    memcpy(a, m + a_va, sizeof a);
    memcpy(b, m + b_va, sizeof b);
    matrix_mul_impl(a, b, r);
    if (__builtin_expect(core_math_check() && ovr_orig_ovr_core_matrix_mul != NULL, 0)) {
        matrix_mul_check_slow(c, out_va, r, ovr_orig_ovr_core_matrix_mul, "FMatrix::*");
        return;
    }
    memcpy(m + out_va, r, sizeof r);
    c->eax = out_va;
    c->esp += 0x48u;  // thiscall, sret + FMatrix(64 Б): ret 0x44
}

void ovr_core_matrix_mul_eq(CPU *c)
{
    u8 *m = g_mem;
    u32 a_va = c->ecx;
    u32 b_va = c->esp + 4u;
    float a[16], b[16], r[16];
    memcpy(a, m + a_va, sizeof a);
    memcpy(b, m + b_va, sizeof b);
    matrix_mul_impl(a, b, r);
    if (__builtin_expect(core_math_check() && ovr_orig_ovr_core_matrix_mul_eq != NULL, 0)) {
        matrix_mul_check_slow(c, a_va, r, ovr_orig_ovr_core_matrix_mul_eq, "FMatrix::*=");
        return;
    }
    memcpy(m + a_va, r, sizeof r);
    c->esp += 0x44u;  // thiscall, FMatrix(64 Б): ret 0x40
}

// Core.dll!0x10106d00 (FCoords::operator*=(const FCoords &), thiscall, ret 4, eax = this): NEON 3×3 + Origin.
static inline void coords_mul_eq_impl(const float a[12], const float b[12], float out[12])
{
    float d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
#if defined(__aarch64__)
    // Столбцы матрицы [XAxis; YAxis; ZAxis] (строки b+3, b+6, b+9): c0={Xx,Yx,Zx,0}, c1={Xy,Yy,Zy,0}, c2={Xz,Yz,Zz,0}
    const float c0a[4] = {b[3], b[6], b[9], 0.0f};
    const float c1a[4] = {b[4], b[7], b[10], 0.0f};
    const float c2a[4] = {b[5], b[8], b[11], 0.0f};
    float32x4_t c0 = vld1q_f32(c0a), c1 = vld1q_f32(c1a), c2 = vld1q_f32(c2a);
    float tmp[4];
    vst1q_f32(tmp, vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(c0, d0), c1, d1), c2, d2));
    out[0] = tmp[0]; out[1] = tmp[1]; out[2] = tmp[2];
    for (int k = 3; k < 12; k += 3) {
        vst1q_f32(tmp, vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(c0, a[k]), c1, a[k + 1]), c2, a[k + 2]));
        out[k] = tmp[0]; out[k + 1] = tmp[1]; out[k + 2] = tmp[2];
    }
#else
    out[0] = d0 * b[3] + d1 * b[4] + d2 * b[5];
    out[1] = d0 * b[6] + d1 * b[7] + d2 * b[8];
    out[2] = d0 * b[9] + d1 * b[10] + d2 * b[11];
    for (int k = 3; k < 12; k += 3) {
        out[k + 0] = a[k] * b[3] + a[k + 1] * b[4] + a[k + 2] * b[5];
        out[k + 1] = a[k] * b[6] + a[k + 1] * b[7] + a[k + 2] * b[8];
        out[k + 2] = a[k] * b[9] + a[k + 1] * b[10] + a[k + 2] * b[11];
    }
#endif
}

static __attribute__((noinline)) void coords_mul_check_slow(CPU *c, u32 a_va, const float r[12])
{
    u8 *m = g_mem;
    RT_ENTER_GEN(c, ovr_orig_ovr_core_coords_mul_eq);
    float w[12];
    memcpy(w, m + a_va, sizeof w);
    static int logged = 0;
    for (int i = 0; i < 12; i++) {
        if (!core_float_near(r[i], w[i], 1e-3f, 1e-4f)) {
            if (logged++ < 32)
                fprintf(stderr, "[core] SNX_MATH_CHECK: FCoords::*= [%d] got %.6f orig %.6f\n", i, r[i], w[i]);
            break;
        }
    }
}

void ovr_core_coords_mul_eq(CPU *c)
{
    u8 *m = g_mem;
    u32 a_va = c->ecx;
    u32 b_va = rd32(m, c->esp + 4u);
    if (__builtin_expect(a_va == b_va, 0)) {
        if (ovr_orig_ovr_core_coords_mul_eq)
            RT_ENTER_GEN(c, ovr_orig_ovr_core_coords_mul_eq);
        else {
            c->eax = a_va;
            c->esp += 8u;
        }
        return;
    }
    float a[12], b[12], r[12];
    memcpy(a, m + a_va, sizeof a);
    memcpy(b, m + b_va, sizeof b);
    coords_mul_eq_impl(a, b, r);
    if (__builtin_expect(core_math_check() && ovr_orig_ovr_core_coords_mul_eq != NULL, 0)) {
        coords_mul_check_slow(c, a_va, r);
        return;
    }
    memcpy(m + a_va, r, sizeof r);
    c->eax = a_va;
    c->esp += 8u;  // thiscall, 1 аргумент: ret 4
}

// ---------------------------------------------------------------- Core: POD-копия UStruct и горячие exec* VM
// execInstanceVariable (2,6%), execLocalVariable (1,3%), UStructProperty::CopySingleValue (1,2% + обход полей и
// виртуальные вызовы CopyCompleteValue) — главные потребители UnrealScript VM на Core 1.
// Для POD-структур (FVector, FRotator, FPlane, FColor, FCoords, FMatrix и др.) один раз за эпоху g_fn_epoch строим
// слитый список точных интервалов (off, len) без затрагивания padding-байтов; структуры с не-POD полями (UBoolProperty,
// UStrProperty, UArrayProperty, UObjectProperty с флагом CPF_ExportObject 0x400000 при SuperObject != 0) идут в оригинал.
#define PROP_ARRAY_DIM 0x38u
#define PROP_ELEM_SIZE 0x3Cu
#define PROP_FLAGS 0x40u
#define PROP_OFFSET 0x4Cu
#define STRUCT_PROP_STRUCT 0x70u
#define CPF_EXPORT_OBJECT 0x400000u

#define SP_BITS 10u
#define SP_SIZE (1u << SP_BITS)
#define SP_MAX_SPANS 4

typedef struct {
    u16 off, len;
} sp_span;

typedef struct {
    u32 st;
    s8 n_spans;      // < 0 — не POD (откат на оригинал), 0..SP_MAX_SPANS — число интервалов
    u8 needs_super;  // содержит UObjectProperty с CPF_ExportObject: быстрый путь только при SuperObject == 0
    u16 pad;
    sp_span spans[SP_MAX_SPANS];
} sp_entry;

typedef struct {
    u32 epoch, used;
    sp_entry e[SP_SIZE];
} sp_cache;

static struct {
    int ready;  // 0 — не инициализирован, 1 — готов, -1 — не все экспорты найдены
    u32 g_property, g_prop_addr, g_prop_obj;
    u32 vt_byte, vt_int, vt_float, vt_name, vt_obj, vt_cls, vt_struct, vt_ufunc;
} g_vm;

static __thread sp_cache *t_sp;

static __attribute__((noinline)) int vm_init_slow(void)
{
    if (g_vm.ready)
        return g_vm.ready > 0;
    if (g_fn_check < 0)
        g_fn_check = getenv("SNX_FIELD_CHECK") != NULL;
    rt_module *core = rt_module_by_name("Core");
    if (!core) {
        g_vm.ready = -1;
        return 0;
    }
    g_vm.g_property = rt_module_export(core, "?GProperty@@3PAVUProperty@@A", 0);
    g_vm.g_prop_addr = rt_module_export(core, "?GPropAddr@@3PAEA", 0);
    g_vm.g_prop_obj = rt_module_export(core, "?GPropObject@@3PAVUObject@@A", 0);
    g_vm.vt_byte = rt_module_export(core, "??_7UByteProperty@@6B@", 0);
    g_vm.vt_int = rt_module_export(core, "??_7UIntProperty@@6B@", 0);
    g_vm.vt_float = rt_module_export(core, "??_7UFloatProperty@@6B@", 0);
    g_vm.vt_name = rt_module_export(core, "??_7UNameProperty@@6B@", 0);
    g_vm.vt_obj = rt_module_export(core, "??_7UObjectProperty@@6B@", 0);
    g_vm.vt_cls = rt_module_export(core, "??_7UClassProperty@@6B@", 0);
    g_vm.vt_struct = rt_module_export(core, "??_7UStructProperty@@6B@", 0);
    g_vm.vt_ufunc = rt_module_export(core, "??_7UFunction@@6B@", 0);
    if (!g_running_va) {
        g_load_count_va = rt_module_export(core, "?GObjBeginLoadCount@UObject@@0HA", 0);
        g_running_va = rt_module_export(core, "?GIsRunning@@3HA", 0);
        if (!g_load_count_va || !g_running_va)
            g_running_va = 1u;
    }
    if (!g_vm.g_property || !g_vm.g_prop_addr || !g_vm.g_prop_obj || !g_vm.vt_byte || !g_vm.vt_int ||
        !g_vm.vt_float || !g_vm.vt_name || !g_vm.vt_obj || !g_vm.vt_cls || !g_vm.vt_struct) {
        g_vm.ready = -1;
        return 0;
    }
    g_vm.ready = 1;
    return 1;
}

static inline int vm_ready(void)
{
    if (__builtin_expect(g_vm.ready > 0, 1))
        return 1;
    return vm_init_slow();
}

typedef struct {
    sp_span s[64];
    int n;
    u8 needs_super;
} sp_raw_spans;

static int sp_collect_struct(const u8 *m, u32 st, u32 base_off, int depth, sp_raw_spans *out)
{
    if (depth > 4)
        return 0;
    for (u32 cur = st, hop = 0; cur && hop < 32; hop++) {
        for (u32 f = rd32(m, cur + STRUCT_CHILDREN); f; f = rd32(m, f + FIELD_NEXT)) {
            if (!is_property(m, f))
                continue;
            s32 dim = (s32)rd32(m, f + PROP_ARRAY_DIM);
            if (dim <= 0)
                continue;
            if (dim > 256)
                return 0;
            u32 vt = rd32(m, f);
            u32 off = base_off + rd32(m, f + PROP_OFFSET);
            u32 len = 0u;
            if (vt == g_vm.vt_byte) {
                len = (u32)dim;
            } else if (vt == g_vm.vt_int || vt == g_vm.vt_float || vt == g_vm.vt_name) {
                len = (u32)dim * 4u;
            } else if (vt == g_vm.vt_obj || vt == g_vm.vt_cls) {
                if (rd32(m, f + PROP_FLAGS) & CPF_EXPORT_OBJECT)
                    out->needs_super = 1u;
                len = (u32)dim * 4u;
            } else if (vt == g_vm.vt_struct) {
                u32 inner = rd32(m, f + STRUCT_PROP_STRUCT);
                if (!inner)
                    continue;
                u32 esz = rd32(m, f + PROP_ELEM_SIZE);
                for (s32 k = 0; k < dim; k++) {
                    if (!sp_collect_struct(m, inner, off + (u32)k * esz, depth + 1, out))
                        return 0;
                }
                continue;
            } else {
                return 0;  // UBoolProperty, UStrProperty, UArrayProperty, UDelegateProperty и т.п.
            }
            if (off + len > 65535u || out->n >= 64)
                return 0;
            out->s[out->n++] = (sp_span){(u16)off, (u16)len};
        }
        if (g_vm.vt_ufunc && rd32(m, cur) == g_vm.vt_ufunc)
            break;
        cur = rd32(m, cur + FIELD_SUPER);
    }
    return 1;
}

static __attribute__((noinline)) const sp_entry *sp_lookup_slow(const u8 *m, sp_cache *t, u32 st, sp_entry *e)
{
    sp_raw_spans raw;
    raw.n = 0;
    raw.needs_super = 0u;
    e->st = st;
    e->needs_super = 0u;
    e->pad = 0u;
    if (!sp_collect_struct(m, st, 0u, 0, &raw)) {
        e->n_spans = -1;
        t->used++;
        return e;
    }
    for (int i = 1; i < raw.n; i++) {
        sp_span key = raw.s[i];
        int j = i - 1;
        while (j >= 0 && raw.s[j].off > key.off) {
            raw.s[j + 1] = raw.s[j];
            j--;
        }
        raw.s[j + 1] = key;
    }
    sp_span merged[SP_MAX_SPANS];
    int nm = 0;
    for (int i = 0; i < raw.n; i++) {
        u32 o = raw.s[i].off, end = o + raw.s[i].len;
        if (nm > 0 && o <= (u32)merged[nm - 1].off + (u32)merged[nm - 1].len) {
            u32 prev_end = (u32)merged[nm - 1].off + (u32)merged[nm - 1].len;
            if (end > prev_end)
                merged[nm - 1].len = (u16)(end - (u32)merged[nm - 1].off);
        } else {
            if (nm >= SP_MAX_SPANS) {
                e->n_spans = -1;
                t->used++;
                return e;
            }
            merged[nm++] = raw.s[i];
        }
    }
    e->n_spans = (s8)nm;
    e->needs_super = raw.needs_super;
    for (int i = 0; i < nm; i++)
        e->spans[i] = merged[i];
    t->used++;
    return e;
}

static inline const sp_entry *sp_lookup(const u8 *m, u32 st)
{
    if (__builtin_expect(!g_load_count_va || !rd32(m, g_running_va) || rd32(m, g_load_count_va), 0))
        return NULL;
    sp_cache *t = t_sp;
    if (__builtin_expect(!t && !(t = t_sp = calloc(1, sizeof *t)), 0))
        return NULL;
    u32 ep = __atomic_load_n(&g_fn_epoch, __ATOMIC_RELAXED);
    if (__builtin_expect(t->epoch != ep || t->used > SP_SIZE / 2u, 0)) {
        memset(t->e, 0, sizeof t->e);
        t->epoch = ep;
        t->used = 0u;
    }
    u32 h = (st * 0x9E3779B1u) >> (32u - SP_BITS);
    sp_entry *e;
    for (;; h = (h + 1u) & (SP_SIZE - 1u)) {
        e = &t->e[h];
        if (__builtin_expect(e->st == st, 1))
            return e;
        if (!e->st)
            break;
    }
    return sp_lookup_slow(m, t, st, e);
}

static inline void sp_apply(u8 *m, const sp_entry *e, u32 dst, u32 src)
{
    if (dst == src)
        return;
    int n = e->n_spans;
    for (int i = 0; i < n; i++) {
        u32 o = e->spans[i].off, len = e->spans[i].len;
        if (len == 12u && (dst + o + 12u <= src + o || src + o + 12u <= dst + o)) {
            memcpy(m + dst + o, m + src + o, 12u);
        } else if (len == 16u && (dst + o + 16u <= src + o || src + o + 16u <= dst + o)) {
            memcpy(m + dst + o, m + src + o, 16u);
        } else {
            memmove(m + dst + o, m + src + o, len);
        }
    }
}

static inline int prop_copy_fast(u8 *m, u32 prop, u32 dst, u32 src, u32 super_obj)
{
    u32 vt = rd32(m, prop);
    s32 dim = (s32)rd32(m, prop + PROP_ARRAY_DIM);
    if (__builtin_expect(vt == g_vm.vt_int || vt == g_vm.vt_float || vt == g_vm.vt_name || vt == g_vm.vt_obj ||
                             vt == g_vm.vt_cls,
                         1)) {
        if (__builtin_expect((vt == g_vm.vt_obj || vt == g_vm.vt_cls) && super_obj != 0u &&
                                 (rd32(m, prop + PROP_FLAGS) & CPF_EXPORT_OBJECT) != 0u,
                             0))
            return 0;
        if (__builtin_expect(dim == 1, 1)) {
            wr32(m, dst, rd32(m, src));
            return 1;
        }
        if (dim > 1)
            memmove(m + dst, m + src, (u32)dim * 4u);
        return 1;
    }
    if (vt == g_vm.vt_byte) {
        if (dim == 1) {
            m[dst] = m[src];
            return 1;
        }
        if (dim > 1)
            memmove(m + dst, m + src, (u32)dim);
        return 1;
    }
    if (vt == g_vm.vt_struct) {
        if (dim <= 0)
            return 1;
        u32 st = rd32(m, prop + STRUCT_PROP_STRUCT);
        if (!st)
            return 1;
        const sp_entry *e = sp_lookup(m, st);
        if (!e || e->n_spans < 0 || (super_obj != 0u && e->needs_super))
            return 0;
        if (dim == 1) {
            sp_apply(m, e, dst, src);
            return 1;
        }
        u32 esz = rd32(m, prop + PROP_ELEM_SIZE);
        for (s32 k = 0; k < dim; k++)
            sp_apply(m, e, dst + (u32)k * esz, src + (u32)k * esz);
        return 1;
    }
    return 0;
}

static __attribute__((noinline)) void struct_copy_check_slow(CPU *c, u32 prop, u32 st, const sp_entry *e, u32 dst,
                                                             u32 src)
{
    u8 *m = g_mem;
    u32 esz = rd32(m, prop + PROP_ELEM_SIZE);
    if (esz > 0u && esz <= 256u) {
        u8 before[256], ours[256];
        memcpy(before, m + dst, esz);
        sp_apply(m, e, dst, src);
        memcpy(ours, m + dst, esz);
        memcpy(m + dst, before, esz);
        RT_ENTER_GEN(c, ovr_orig_ovr_core_struct_copy);
        static int logged = 0;
        if (memcmp(ours, m + dst, esz) != 0 && logged++ < 32)
            fprintf(stderr, "[core] SNX_FIELD_CHECK: UStructProperty::CopySingleValue mismatch st=%08x esz=%u\n", st,
                    esz);
        return;
    }
    sp_apply(m, e, dst, src);
    c->esp += 16u;
}

// Core.dll!0x101515b0 (UStructProperty::CopySingleValue, thiscall, ret 0xc)
void ovr_core_struct_copy(CPU *c)
{
    u8 *m = g_mem;
    if (__builtin_expect(!vm_ready(), 0)) {
        if (ovr_orig_ovr_core_struct_copy)
            RT_ENTER_GEN(c, ovr_orig_ovr_core_struct_copy);
        else
            c->esp += 16u;
        return;
    }
    u32 prop = c->ecx;
    u32 dst = rd32(m, c->esp + 4u);
    u32 src = rd32(m, c->esp + 8u);
    u32 super_obj = rd32(m, c->esp + 12u);
    u32 st = rd32(m, prop + STRUCT_PROP_STRUCT);
    if (!st) {
        c->esp += 16u;  // thiscall, 3 аргумента: ret 0xc
        return;
    }
    const sp_entry *e = sp_lookup(m, st);
    if (__builtin_expect(!e || e->n_spans < 0 || (super_obj != 0u && e->needs_super), 0)) {
        if (ovr_orig_ovr_core_struct_copy)
            RT_ENTER_GEN(c, ovr_orig_ovr_core_struct_copy);
        else
            c->esp += 16u;
        return;
    }
    if (__builtin_expect(g_fn_check > 0 && ovr_orig_ovr_core_struct_copy != NULL, 0)) {
        struct_copy_check_slow(c, prop, st, e, dst, src);
        return;
    }
    sp_apply(m, e, dst, src);
    c->esp += 16u;  // ret 0xc
}

static __attribute__((noinline)) void exec_var_check_slow(CPU *c, int kind, void (*const orig)(CPU *), u32 stack,
                                                          u32 result, u32 code, u32 prop, u32 src, u32 prop_obj)
{
    u8 *m = g_mem;
    u32 dim = rd32(m, prop + PROP_ARRAY_DIM);
    u32 esz = rd32(m, prop + PROP_ELEM_SIZE);
    u32 bytes = (result && dim > 0u && dim <= 64u && esz <= 256u) ? dim * esz : 0u;
    u8 before[256], ours[256];
    int chk = (result == 0u) || (bytes > 0u && bytes <= sizeof before);
    if (chk) {
        if (result)
            memcpy(before, m + result, bytes);
        if (!result || prop_copy_fast(m, prop, result, src, 0u)) {
            if (result) {
                memcpy(ours, m + result, bytes);
                memcpy(m + result, before, bytes);
            }
            RT_ENTER_GEN(c, orig);
            static int logged = 0;
            int bad = rd32(m, stack + 0x0Cu) != code + 4u || rd32(m, g_vm.g_property) != prop ||
                      rd32(m, g_vm.g_prop_addr) != src || rd32(m, g_vm.g_prop_obj) != prop_obj ||
                      (result && memcmp(ours, m + result, bytes) != 0);
            if (bad && logged++ < 32)
                fprintf(stderr, "[core] SNX_FIELD_CHECK: execVar(kind=%d) mismatch prop=%08x\n", kind, prop);
            return;
        }
    }
    RT_ENTER_GEN(c, orig);
}

static __attribute__((always_inline)) inline void exec_var_common(CPU *c, int kind, void (*const orig)(CPU *))
{
    u8 *m = g_mem;
    if (__builtin_expect(!vm_ready(), 0)) {
        if (orig)
            RT_ENTER_GEN(c, orig);
        else
            c->esp += 12u;
        return;
    }
    u32 stack = rd32(m, c->esp + 4u);
    u32 result = rd32(m, c->esp + 8u);
    u32 code = rd32(m, stack + 0x0Cu);
    u32 prop = rd32(m, code);
    u32 off = rd32(m, prop + PROP_OFFSET);
    u32 src, prop_obj;
    if (kind == 0) {  // InstanceVariable
        src = c->ecx + off;
        prop_obj = c->ecx;
    } else if (kind == 1) {  // LocalVariable
        src = rd32(m, stack + 0x10u) + off;
        prop_obj = 0u;
    } else {  // DefaultVariable
        u32 cls = rd32(m, c->ecx + OBJ_CLASS);
        src = rd32(m, cls + CLASS_DEFAULTS) + off;
        prop_obj = 0u;
    }

    if (__builtin_expect(g_fn_check > 0 && orig != NULL, 0)) {
        exec_var_check_slow(c, kind, orig, stack, result, code, prop, src, prop_obj);
        return;
    }

    if (result && __builtin_expect(!prop_copy_fast(m, prop, result, src, 0u), 0)) {
        if (orig)
            RT_ENTER_GEN(c, orig);
        else
            c->esp += 12u;
        return;
    }
    wr32(m, stack + 0x0Cu, code + 4u);
    wr32(m, g_vm.g_property, prop);
    wr32(m, g_vm.g_prop_addr, src);
    wr32(m, g_vm.g_prop_obj, prop_obj);
    c->esp += 12u;  // thiscall, 2 аргумента: ret 8
}

void ovr_core_exec_instance_var(CPU *c) { exec_var_common(c, 0, ovr_orig_ovr_core_exec_instance_var); }
void ovr_core_exec_local_var(CPU *c) { exec_var_common(c, 1, ovr_orig_ovr_core_exec_local_var); }
void ovr_core_exec_default_var(CPU *c) { exec_var_common(c, 2, ovr_orig_ovr_core_exec_default_var); }
