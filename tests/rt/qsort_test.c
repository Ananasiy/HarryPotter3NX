// Synthetic test for active Phase-2 CRT qsort & static memcpy overrides (runtime/overrides_crt.c, overrides_core.c).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime/abi.h"
#include "runtime/rt.h"

extern void ovr_crt_qsort(CPU *c);
extern void ovr_memcpy(CPU *c);

#define STACK 0x00200000u
#define ARENA 0x00300000u
#define CMP_FAST_VA 0x00180000u
#define CMP_GEN_VA 0x00180100u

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

static u32 rng_u32(u32 *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s;
}

static void mock_fast_dummy(CPU *c)
{
    CHECK(0, "fast16 called guest comparator instead of native path");
    c->eax = 0;
    c->esp += 4u;
}

static int g_gen_cmp_calls;
static void mock_gen_cmp_asc(CPU *c)
{
    u32 a = rd32(g_mem, c->esp + 4u), b = rd32(g_mem, c->esp + 8u);
    s32 ka = (s32)rd32(g_mem, a), kb = (s32)rd32(g_mem, b);
    g_gen_cmp_calls++;
    c->eax = (ka < kb) ? 0xFFFFFFFFu : (ka > kb) ? 1u : 0u;
    c->esp += 4u;
}

static void call_qsort(u32 base, u32 num, u32 width, u32 comp)
{
    CPU c = {0};
    c.esp = STACK - 20u;
    c.ebx = 0xAABBCCDDu;
    c.esi = 0x11223344u;
    c.edi = 0x55667788u;
    c.ebp = 0x99AABBCCu;
    wr32(g_mem, c.esp, 0xDEADBEEFu);
    wr32(g_mem, c.esp + 4u, base);
    wr32(g_mem, c.esp + 8u, num);
    wr32(g_mem, c.esp + 12u, width);
    wr32(g_mem, c.esp + 16u, comp);
    ovr_crt_qsort(&c);
    CHECK(c.esp == STACK - 16u, "qsort esp=%08x", c.esp);
    CHECK(c.ebx == 0xAABBCCDDu && c.esi == 0x11223344u && c.edi == 0x55667788u && c.ebp == 0x99AABBCCu,
          "qsort clobbered callee-saved regs");
}

static void test_qsort(void)
{
    static const u8 k_cmp_bytes[13] = {0x8B, 0x44, 0x24, 0x08, 0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x00, 0x2B, 0x01, 0xC3};
    memcpy(g_mem + CMP_FAST_VA, k_cmp_bytes, sizeof k_cmp_bytes);
    const rt_func_entry tab[] = {
        {CMP_FAST_VA, mock_fast_dummy, 0u},
        {CMP_GEN_VA, mock_gen_cmp_asc, 1u},
    };
    rt_register_functions(tab, 2u);

    const u32 sizes[] = {0, 1, 2, 3, 5, 16, 17, 33, 128, 1000};
    u32 seed = 0xCAFEBABEu;
    for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
        u32 n = sizes[si];
        u32 base = ARENA + 0x1000u;
        u64 sum_before = 0;
        for (u32 i = 0; i < n; i++) {
            s32 key;
            if (si == 5)
                key = (s32)(i % 3u) - 1;
            else if (si == 6)
                key = (s32)i - 8;
            else if (si == 7)
                key = 100 - (s32)i;
            else
                key = (s32)(rng_u32(&seed) & 0x3FFFFFFFu) - 0x1FFFFFFF;
            u32 p1 = (u32)key ^ 0xA5A5A5A5u;
            u32 p2 = i * 2654435761u;
            u32 p3 = (u32)key + p2;
            wr32(g_mem, base + i * 16u + 0u, (u32)key);
            wr32(g_mem, base + i * 16u + 4u, p1);
            wr32(g_mem, base + i * 16u + 8u, p2);
            wr32(g_mem, base + i * 16u + 12u, p3);
            sum_before += (u64)(u32)key + p1 + p2 + p3;
        }
        call_qsort(base, n, 16u, CMP_FAST_VA);
        u64 sum_after = 0;
        for (u32 i = 0; i < n; i++) {
            s32 key = (s32)rd32(g_mem, base + i * 16u + 0u);
            u32 p1 = rd32(g_mem, base + i * 16u + 4u);
            u32 p2 = rd32(g_mem, base + i * 16u + 8u);
            u32 p3 = rd32(g_mem, base + i * 16u + 12u);
            CHECK(p1 == ((u32)key ^ 0xA5A5A5A5u) && p3 == (u32)key + p2, "fast16 payload corrupt [%u]", i);
            sum_after += (u64)(u32)key + p1 + p2 + p3;
            if (i > 0) {
                s32 prev = (s32)rd32(g_mem, base + (i - 1u) * 16u);
                CHECK(prev >= key, "fast16 order broken (n=%u, i=%u: %d < %d)", n, i, prev, key);
            }
        }
        CHECK(sum_before == sum_after, "fast16 checksum mismatch (n=%u)", n);
    }

    u32 base2 = ARENA + 0x20000u;
    u32 n2 = 150u;
    g_gen_cmp_calls = 0;
    for (u32 i = 0; i < n2; i++) {
        s32 key = (s32)(rng_u32(&seed) % 200u) - 100;
        wr32(g_mem, base2 + i * 20u + 0u, (u32)key);
        wr32(g_mem, base2 + i * 20u + 4u, (u32)key ^ 0x13579BDFu);
        wr32(g_mem, base2 + i * 20u + 16u, (u32)key + 77u);
    }
    call_qsort(base2, n2, 20u, CMP_GEN_VA);
    CHECK(g_gen_cmp_calls > 0, "general qsort must invoke comparator");
    for (u32 i = 0; i < n2; i++) {
        s32 key = (s32)rd32(g_mem, base2 + i * 20u + 0u);
        u32 p1 = rd32(g_mem, base2 + i * 20u + 4u);
        u32 p4 = rd32(g_mem, base2 + i * 20u + 16u);
        CHECK(p1 == ((u32)key ^ 0x13579BDFu) && p4 == (u32)key + 77u, "qsort gen payload corrupt [%u]", i);
        if (i > 0) {
            s32 prev = (s32)rd32(g_mem, base2 + (i - 1u) * 20u);
            CHECK(prev <= key, "qsort gen order broken [%u]: %d > %d", i, prev, key);
        }
    }
}

static void test_memcpy(void)
{
    u32 src = ARENA + 0x40000u;
    u32 dst = ARENA + 0x41000u;
    for (u32 i = 0; i < 512; i++)
        g_mem[src + i] = (u8)((i * 73u + 19u) & 0xFFu);
    memset(g_mem + dst, 0xCC, 512);

    CPU c = {0};
    c.esp = STACK - 16u;
    wr32(g_mem, c.esp, 0xDEADBEEFu);
    wr32(g_mem, c.esp + 4u, dst);
    wr32(g_mem, c.esp + 8u, src);
    wr32(g_mem, c.esp + 12u, 333u);
    ovr_memcpy(&c);
    CHECK(c.eax == dst && c.esp == STACK - 12u, "ovr_memcpy eax=%08x esp=%08x", c.eax, c.esp);
    CHECK(memcmp(g_mem + dst, g_mem + src, 333u) == 0 && g_mem[dst + 333u] == 0xCC, "ovr_memcpy data");
}

int main(void)
{
    if (rt_mem_init() != 0)
        return 2;
    test_qsort();
    test_memcpy();
    printf("qsort_test: %d failed\n", g_fails);
    return g_fails != 0;
}
