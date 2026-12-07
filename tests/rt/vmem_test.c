// Synthetic test for guest virtual memory manager (runtime/vmem.c).
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "runtime/rt.h"
#include "runtime/vmem.h"

#define PAGE 0x1000u
#define GRAN 0x10000u

static atomic_int g_fails;

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            if (atomic_fetch_add(&g_fails, 1) < 32) {                                                                \
                printf("FAIL (%s:%d): ", __FILE__, __LINE__);                                                        \
                printf(__VA_ARGS__);                                                                                 \
                printf("\n");                                                                                        \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)

static int is_all_zero(u32 addr, u32 size)
{
    for (u32 i = 0; i < size; i++)
        if (g_mem[addr + i] != 0)
            return 0;
    return 1;
}

static void test_basic_and_query(void)
{
    vm_info vi;
    CHECK(vm_query(RT_WINDOW, &vi) == 0, "vm_query out of window");
    CHECK(vm_free(RT_WINDOW, 0, VM_MEM_RELEASE) == 0, "vm_free out of window");
    CHECK(vm_alloc(0, 0, VM_MEM_RESERVE | VM_MEM_COMMIT, 0x04) == 0, "vm_alloc(size=0)");
    CHECK(vm_alloc(0, PAGE, 0, 0x04) == 0, "vm_alloc(type=0)");
    CHECK(vm_alloc(RT_WINDOW - PAGE, 2 * PAGE, VM_MEM_RESERVE, 0x04) == 0, "vm_alloc past window");

    CHECK(vm_query(0x00010000u, &vi) == 1, "vm_query service region");
    CHECK(vi.state == VM_MEM_COMMIT && vi.type == VM_MEM_PRIVATE, "service region state=%x type=%x", vi.state, vi.type);
    CHECK(vm_query(0x01000000u, &vi) == 1, "vm_query free arena");
    CHECK(vi.state == VM_MEM_FREE && vi.protect == 0x01, "free arena state=%x prot=%x", vi.state, vi.protect);

    u32 base = vm_alloc(0, 4 * GRAN, VM_MEM_RESERVE, 0x04);
    CHECK(base != 0 && (base & (GRAN - 1)) == 0, "RESERVE returned %08x", base);
    CHECK(vm_query(base, &vi) == 1, "vm_query after RESERVE");
    CHECK(vi.base == base && vi.alloc_base == base && vi.size == 4 * GRAN && vi.state == VM_MEM_RESERVE &&
              vi.protect == 0 && vi.alloc_protect == 0x04 && vi.type == VM_MEM_PRIVATE,
          "RESERVE info mismatch: base=%08x size=%x state=%x prot=%x", vi.base, vi.size, vi.state, vi.protect);

    u32 caddr = vm_alloc(base + 2 * PAGE, 3 * PAGE, VM_MEM_COMMIT, 0x04);
    CHECK(caddr == base + 2 * PAGE, "partial COMMIT returned %08x want %08x", caddr, base + 2 * PAGE);
    CHECK(is_all_zero(caddr, 3 * PAGE), "newly committed pages not zero");
    memset(g_mem + caddr, 0x5A, 3 * PAGE);

    CHECK(vm_query(base, &vi) == 1 && vi.state == VM_MEM_RESERVE && vi.size == 2 * PAGE,
          "reserve head before COMMIT: state=%x size=%x", vi.state, vi.size);
    CHECK(vm_query(caddr, &vi) == 1 && vi.state == VM_MEM_COMMIT && vi.size == 3 * PAGE && vi.alloc_base == base &&
              vi.protect == 0x04,
          "COMMIT range: state=%x size=%x", vi.state, vi.size);
    CHECK(vm_query(caddr + 3 * PAGE, &vi) == 1 && vi.state == VM_MEM_RESERVE && vi.size == 4 * GRAN - 5 * PAGE,
          "reserve tail after COMMIT: state=%x size=%x", vi.state, vi.size);

    CHECK(vm_free(base + 3 * PAGE, PAGE, VM_MEM_DECOMMIT) == 1, "DECOMMIT middle page");
    CHECK(vm_query(base + 2 * PAGE, &vi) == 1 && vi.state == VM_MEM_COMMIT && vi.size == PAGE, "left neighbor");
    CHECK(vm_query(base + 3 * PAGE, &vi) == 1 && vi.state == VM_MEM_RESERVE && vi.size == PAGE, "decommitted page");
    CHECK(vm_query(base + 4 * PAGE, &vi) == 1 && vi.state == VM_MEM_COMMIT && vi.size == PAGE, "right neighbor");
    CHECK(g_mem[base + 2 * PAGE] == 0x5A && g_mem[base + 4 * PAGE] == 0x5A, "neighbor pages corrupted");
    CHECK(vm_alloc(base + 3 * PAGE, PAGE, VM_MEM_COMMIT, 0x04) == base + 3 * PAGE, "re-COMMIT");
    CHECK(is_all_zero(base + 3 * PAGE, PAGE), "re-COMMIT page not zeroed");

    CHECK(vm_free(base + 4 * GRAN - PAGE, 2 * PAGE, VM_MEM_DECOMMIT) == 0, "DECOMMIT out of bounds");
    CHECK(vm_free(base, PAGE, VM_MEM_RELEASE) == 0, "RELEASE with size!=0");
    CHECK(vm_free(base + GRAN, 0, VM_MEM_RELEASE) == 0, "RELEASE non-base");

    CHECK(vm_free(base, 0, VM_MEM_DECOMMIT) == 1, "full DECOMMIT");
    CHECK(vm_query(base, &vi) == 1 && vi.state == VM_MEM_RESERVE && vi.size == 4 * GRAN, "after full DECOMMIT");
    CHECK(vm_alloc(base, PAGE, VM_MEM_COMMIT, 0x04) == base && is_all_zero(base, PAGE), "zero after full DECOMMIT");
    memset(g_mem + base, 0xCC, PAGE);

    CHECK(vm_free(base, 0, VM_MEM_RELEASE) == 1, "RELEASE region");
    CHECK(vm_query(base, &vi) == 1 && vi.state == VM_MEM_FREE, "FREE after RELEASE");
    CHECK(vm_free(base, 0, VM_MEM_RELEASE) == 0, "double RELEASE");
}

static void test_fixed_collisions_oom_and_image(void)
{
    vm_info vi;
    const u32 fixed = 0x05000000u;
    u32 a = vm_alloc(fixed, 3 * GRAN, VM_MEM_RESERVE | VM_MEM_COMMIT, 0x04);
    CHECK(a == fixed, "fixed addr %08x -> %08x", fixed, a);
    CHECK(is_all_zero(fixed, 3 * GRAN), "fixed region not zero");
    memset(g_mem + fixed, 0xA5, 3 * GRAN);

    CHECK(vm_alloc(fixed, GRAN, VM_MEM_RESERVE, 0x04) == 0, "collision at start");
    CHECK(vm_alloc(fixed + GRAN, GRAN, VM_MEM_RESERVE | VM_MEM_COMMIT, 0x04) == 0, "collision in middle");
    CHECK(vm_alloc(fixed - GRAN, 2 * GRAN, VM_MEM_RESERVE, 0x04) == 0, "partial overlap left");
    CHECK(vm_alloc(0x06000000u, PAGE, VM_MEM_COMMIT, 0x04) == 0, "COMMIT unreserved");

    CHECK(vm_free(fixed, 0, VM_MEM_RELEASE) == 1, "RELEASE fixed");
    a = vm_alloc(fixed, 3 * GRAN, VM_MEM_RESERVE | VM_MEM_COMMIT, 0x04);
    CHECK(a == fixed && is_all_zero(fixed, 3 * GRAN), "re-alloc after RELEASE not zero");
    CHECK(vm_free(fixed, 0, VM_MEM_RELEASE) == 1, "final RELEASE fixed");

    CHECK(vm_alloc(0, 0x30000000u, VM_MEM_RESERVE, 0x04) == 0, "OOM 768 MB");
    u32 huge = vm_alloc(0, 0x20000000u, VM_MEM_RESERVE, 0x04);
    CHECK(huge == 0x20000000u, "reserve 512 MB in heap arena: %08x", huge);
    CHECK(vm_alloc(0, 0x20000000u, VM_MEM_RESERVE, 0x04) == 0, "second 512 MB reserve should OOM");
    CHECK(vm_free(huge, 0, VM_MEM_RELEASE) == 1, "release 512 MB");
    u32 huge2 = vm_alloc(0, 0x20000000u, VM_MEM_RESERVE, 0x04);
    CHECK(huge2 == 0x20000000u, "512 MB available again after release");
    CHECK(vm_free(huge2, 0, VM_MEM_RELEASE) == 1, "release second 512 MB");

    const u32 img_base = 0x12000000u, img_size = 0x35000u;
    vm_mark_image(img_base, img_size);
    CHECK(vm_query(img_base, &vi) == 1, "vm_query image start");
    CHECK(vi.type == VM_MEM_IMAGE && vi.state == VM_MEM_COMMIT && vi.alloc_base == img_base && vi.size == img_size,
          "image start: type=%x state=%x alloc_base=%08x size=%x", vi.type, vi.state, vi.alloc_base, vi.size);
    CHECK(vm_query(img_base + 0x12345u, &vi) == 1, "vm_query image middle");
    CHECK(vi.type == VM_MEM_IMAGE && vi.base == img_base + 0x12000u && vi.alloc_base == img_base &&
              vi.size == img_size - 0x12000u,
          "image middle: base=%08x size=%x", vi.base, vi.size);
    CHECK(vm_free(img_base, 0, VM_MEM_RELEASE) == 0, "vm_free on MEM_IMAGE must fail");
    CHECK(vm_alloc(img_base, GRAN, VM_MEM_RESERVE, 0x04) == 0, "vm_alloc over MEM_IMAGE must fail");
}

typedef struct {
    u32 tid;
} worker_arg;

static void *vm_worker(void *arg)
{
    u32 tid = ((worker_arg *)arg)->tid;
    u64 rng = 0x9E3779B97F4A7C15ull ^ ((u64)(tid + 1) * 0xBF58476D1CE4E5B9ull);
    for (int i = 0; i < 80; i++) {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        u32 pages = 1u + (u32)(rng % 48u);
        u32 sz = pages * PAGE;
        u32 a = vm_alloc(0, sz, VM_MEM_RESERVE | VM_MEM_COMMIT, 0x04);
        CHECK(a != 0 && (a & (GRAN - 1)) == 0, "thread %u iter %d: vm_alloc(%u) -> %08x", tid, i, sz, a);
        if (!a)
            continue;
        CHECK(g_mem[a] == 0 && g_mem[a + sz - 1] == 0, "thread %u: not zeroed", tid);
        u8 pat = (u8)((tid << 4) | (u32)(i & 15) | 1u);
        for (u32 p = 0; p < pages; p++) {
            g_mem[a + p * PAGE] = pat;
            g_mem[a + p * PAGE + PAGE - 1] = (u8)(pat ^ (u8)p);
        }
        CHECK(vm_free(a, PAGE, VM_MEM_DECOMMIT) == 1, "thread %u: DECOMMIT", tid);
        CHECK(vm_alloc(a, PAGE, VM_MEM_COMMIT, 0x04) == a, "thread %u: re-COMMIT", tid);
        CHECK(is_all_zero(a, PAGE), "thread %u: first page not zeroed", tid);
        for (u32 p = 1; p < pages; p++) {
            CHECK(g_mem[a + p * PAGE] == pat && g_mem[a + p * PAGE + PAGE - 1] == (u8)(pat ^ (u8)p),
                  "thread %u: page %u corrupted", tid, p);
        }
        CHECK(vm_free(a, 0, VM_MEM_RELEASE) == 1, "thread %u: RELEASE", tid);
    }
    return NULL;
}

int main(void)
{
    if (rt_mem_init() != 0) {
        printf("rt_mem_init failed\n");
        return 2;
    }
    vm_init();
    test_basic_and_query();
    test_fixed_collisions_oom_and_image();

    pthread_t th[4];
    worker_arg wa[4];
    for (u32 i = 0; i < 4; i++) {
        wa[i].tid = i;
        if (pthread_create(&th[i], NULL, vm_worker, &wa[i]) != 0) {
            printf("pthread_create failed\n");
            return 2;
        }
    }
    for (u32 i = 0; i < 4; i++)
        pthread_join(th[i], NULL);

    int fails = atomic_load(&g_fails);
    printf("vmem_test: %d failed\n", fails);
    return fails != 0;
}
