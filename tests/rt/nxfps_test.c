// Synthetic test for NX-FPS / SaltyNX telemetry (platform/switch/nxfps.c).
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "platform/switch/nxfps.h"

static int g_fails;

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            if (++g_fails <= 32) {                                                                                   \
                printf("FAIL (%s:%d): ", __FILE__, __LINE__);                                                        \
                printf(__VA_ARGS__);                                                                                 \
                printf("\n");                                                                                        \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)

static float read_fps_avg(const NxFpsSharedBlock *blk)
{
    float v = 0.0f;
    memcpy(&v, &blk->FPSavg, sizeof v);
    return v;
}

static uint32_t read_magic(const NxFpsSharedBlock *blk)
{
    uint32_t v = 0;
    memcpy(&v, &blk->MAGIC, sizeof v);
    return v;
}

static uint32_t read_tick(const NxFpsSharedBlock *blk, size_t idx)
{
    uint32_t v = 0;
    memcpy(&v, &blk->FPSticks[idx], sizeof v);
    return v;
}

static uint64_t read_frame_num(const NxFpsSharedBlock *blk)
{
    uint64_t v = 0;
    memcpy(&v, &blk->frameNumber, sizeof v);
    return v;
}

static void test_layout(void)
{
    CHECK(sizeof(NxFpsResCalls) == 6u, "sizeof(NxFpsResCalls)=%zu", sizeof(NxFpsResCalls));
    CHECK(sizeof(NxFpsSharedBlock) == 174u, "sizeof(NxFpsSharedBlock)=%zu", sizeof(NxFpsSharedBlock));
    CHECK(offsetof(NxFpsSharedBlock, MAGIC) == 0x00u, "offset MAGIC=%zu", offsetof(NxFpsSharedBlock, MAGIC));
    CHECK(offsetof(NxFpsSharedBlock, FPS) == 0x04u, "offset FPS=%zu", offsetof(NxFpsSharedBlock, FPS));
    CHECK(offsetof(NxFpsSharedBlock, FPSavg) == 0x05u, "offset FPSavg=%zu", offsetof(NxFpsSharedBlock, FPSavg));
    CHECK(offsetof(NxFpsSharedBlock, pluginActive) == 0x09u, "offset pluginActive=%zu",
          offsetof(NxFpsSharedBlock, pluginActive));
    CHECK(offsetof(NxFpsSharedBlock, FPSlocked) == 0x0Au, "offset FPSlocked=%zu",
          offsetof(NxFpsSharedBlock, FPSlocked));
    CHECK(offsetof(NxFpsSharedBlock, FPSmode) == 0x0Bu, "offset FPSmode=%zu", offsetof(NxFpsSharedBlock, FPSmode));
    CHECK(offsetof(NxFpsSharedBlock, ZeroSync) == 0x0Cu, "offset ZeroSync=%zu", offsetof(NxFpsSharedBlock, ZeroSync));
    CHECK(offsetof(NxFpsSharedBlock, patchApplied) == 0x0Du, "offset patchApplied=%zu",
          offsetof(NxFpsSharedBlock, patchApplied));
    CHECK(offsetof(NxFpsSharedBlock, API) == 0x0Eu, "offset API=%zu", offsetof(NxFpsSharedBlock, API));
    CHECK(offsetof(NxFpsSharedBlock, FPSticks) == 0x0Fu, "offset FPSticks=%zu", offsetof(NxFpsSharedBlock, FPSticks));
    CHECK(offsetof(NxFpsSharedBlock, Buffers) == 0x37u, "offset Buffers=%zu", offsetof(NxFpsSharedBlock, Buffers));
    CHECK(offsetof(NxFpsSharedBlock, displaySync) == 0x3Bu, "offset displaySync=%zu",
          offsetof(NxFpsSharedBlock, displaySync));
    CHECK(offsetof(NxFpsSharedBlock, renderCalls) == 0x3Cu, "offset renderCalls=%zu",
          offsetof(NxFpsSharedBlock, renderCalls));
    CHECK(offsetof(NxFpsSharedBlock, viewportCalls) == 0x6Cu, "offset viewportCalls=%zu",
          offsetof(NxFpsSharedBlock, viewportCalls));
    CHECK(offsetof(NxFpsSharedBlock, frameNumber) == 0xA5u, "offset frameNumber=%zu",
          offsetof(NxFpsSharedBlock, frameNumber));

    NxFpsSharedBlock blk;
    memset(&blk, 0xAA, sizeof blk);
    nxfps_block_init(&blk, NXFPS_API_OPENGL);
    const uint8_t *raw = (const uint8_t *)&blk;
    CHECK(raw[0] == 0x53u && raw[1] == 0x50u && raw[2] == 0x46u && raw[3] == 0x00u,
          "MAGIC bytes: %02x %02x %02x %02x", raw[0], raw[1], raw[2], raw[3]);
    CHECK(read_magic(&blk) == NXFPS_MAGIC, "MAGIC=%#x", read_magic(&blk));
    CHECK(blk.FPS == 255u, "initial FPS=%u", blk.FPS);
    CHECK(read_fps_avg(&blk) == 0.0f, "initial FPSavg=%f", read_fps_avg(&blk));
    CHECK(blk.pluginActive == true, "initial pluginActive=%d", blk.pluginActive);
    CHECK(blk.API == NXFPS_API_OPENGL, "API=%u", blk.API);
    CHECK(blk.FPSlocked == 0u && blk.patchApplied == 0u, "FPSLocker flags not cleared");
}

static void test_fps_tracking(void)
{
    NxFpsSharedBlock blk;
    NxFpsTracker tr;
    nxfps_block_init(&blk, NXFPS_API_OPENGL);
    nxfps_tracker_init(&tr);

    uint64_t t0 = 10000000000ull;
    for (uint64_t i = 0; i <= 65u; i++) {
        uint64_t now = t0 + (i * 1000000000ull) / 60ull;
        if (i == 15u || i == 60u)
            nxfps_block_set_active(&blk, false);
        nxfps_tracker_present(&tr, &blk, now);
        CHECK(blk.pluginActive == true, "pluginActive not restored at frame %llu", (unsigned long long)i);
    }
    float avg60 = read_fps_avg(&blk);
    CHECK(fabsf(avg60 - 60.0f) < 0.05f, "60 FPS: FPSavg=%.4f", avg60);
    CHECK(blk.FPS == 60u, "60 FPS: FPS=%u", blk.FPS);
    CHECK(read_frame_num(&blk) == 66ull, "frameNumber=%llu", (unsigned long long)read_frame_num(&blk));
    for (size_t k = 0; k < NXFPS_TICKS_LEN; k++) {
        uint32_t tk = read_tick(&blk, k);
        CHECK(tk >= 319999u && tk <= 320001u, "60 FPS: FPSticks[%zu]=%u", k, tk);
    }

    uint64_t t1 = t0 + (65ull * 1000000000ull) / 60ull;
    for (uint64_t i = 1; i <= 65u; i++) {
        uint64_t now = t1 + (i * 1000000000ull) / 30ull;
        nxfps_tracker_present(&tr, &blk, now);
    }
    float avg30 = read_fps_avg(&blk);
    CHECK(fabsf(avg30 - 30.0f) < 0.05f, "30 FPS: FPSavg=%.4f", avg30);
    CHECK(blk.FPS == 30u, "30 FPS: FPS=%u", blk.FPS);
    for (size_t k = 0; k < NXFPS_TICKS_LEN; k++) {
        uint32_t tk = read_tick(&blk, k);
        CHECK(tk >= 639999u && tk <= 640001u, "30 FPS: FPSticks[%zu]=%u", k, tk);
    }

    uint64_t t2 = t1 + (65ull * 1000000000ull) / 30ull + 5000000000ull;
    nxfps_tracker_present(&tr, &blk, t2);
    CHECK(blk.pluginActive == true, "pluginActive after pause");
    CHECK(tr.ticks_count == 0u, "ticks window not cleared after >1s pause");

    for (uint64_t i = 1; i <= 10u; i++) {
        uint64_t now = t2 + (i * 1000000000ull) / 60ull;
        nxfps_tracker_present(&tr, &blk, now);
    }
    float avg_after = read_fps_avg(&blk);
    CHECK(fabsf(avg_after - 60.0f) < 0.05f, "after pause 60 FPS: FPSavg=%.4f", avg_after);

    uint64_t t_now = t2 + (10ull * 1000000000ull) / 60ull;
    nxfps_tracker_present(&tr, &blk, t_now);
    nxfps_tracker_present(&tr, &blk, t_now - 1000ull);
    CHECK(fabsf(read_fps_avg(&blk) - 60.0f) < 0.05f, "non-monotonic time broke FPSavg=%.4f", read_fps_avg(&blk));

    nxfps_block_set_active(&blk, false);
    CHECK(blk.pluginActive == false, "pluginActive reset on pause");
    nxfps_tracker_reset(&tr);
    CHECK(tr.last_ns == 0 && tr.ticks_count == 0 && tr.last_fps == 255u, "nxfps_tracker_reset");
}

static void test_shmem_search_and_alloc(void)
{
    uint8_t page[NXFPS_SHMEM_SIZE];
    memset(page, 0, sizeof page);

    CHECK(nxfps_shmem_find(page, sizeof page) == -1, "find on empty page");
    ptrdiff_t free_off = nxfps_shmem_find_free(page, sizeof page, NXFPS_FALLBACK_MIN_OFF, sizeof(NxFpsSharedBlock));
    CHECK(free_off == (ptrdiff_t)NXFPS_FALLBACK_MIN_OFF, "free slot on empty page: %td", free_off);

    memset(page, 0x11, 0x40u);
    memset(page + 0x40u, 0x22, 0x4Du);
    free_off = nxfps_shmem_find_free(page, sizeof page, NXFPS_FALLBACK_MIN_OFF, sizeof(NxFpsSharedBlock));
    CHECK(free_off == 0x90, "free slot after other block: %td", free_off);

    NxFpsSharedBlock *blk = (NxFpsSharedBlock *)(page + free_off);
    nxfps_block_init(blk, NXFPS_API_OPENGL);
    CHECK(nxfps_shmem_find(page, sizeof page) == 0x90, "find after init: %td", nxfps_shmem_find(page, sizeof page));

    memset(page, 0, sizeof page);
    uint32_t magic = NXFPS_MAGIC;
    memcpy(page + NXFPS_SHMEM_SIZE - 16u, &magic, sizeof magic);
    CHECK(nxfps_shmem_find(page, sizeof page) == -1, "ignore truncated MAGIC near page end");

    memset(page, 0xFF, sizeof page);
    CHECK(nxfps_shmem_find_free(page, sizeof page, NXFPS_FALLBACK_MIN_OFF, sizeof(NxFpsSharedBlock)) == -1,
          "find_free on full page");
}

static void test_cmif_wire_format(void)
{
    uint32_t tls[64];

    nxfps_cmif_build_req(tls, NXFPS_SALTYSD_CMD_GET_SHMEM, true, NULL, 0);
    CHECK(tls[0] == 4u, "cmd7 h0=%#x", tls[0]);
    CHECK(tls[1] == (0x80000000u | 8u), "cmd7 h1=%#x", tls[1]);
    CHECK(tls[2] == 1u, "cmd7 special=%#x", tls[2]);
    CHECK(tls[8] == NXFPS_CMIF_IN_MAGIC && tls[9] == 0u && tls[10] == 7u && tls[11] == 0u,
          "cmd7 CMIF in-header: %#x %#x %#x %#x", tls[8], tls[9], tls[10], tls[11]);

    uint64_t sz = 176ull;
    nxfps_cmif_build_req(tls, NXFPS_SALTYSD_CMD_CHECK_SHMEM, false, &sz, sizeof sz);
    CHECK(tls[0] == 4u, "cmd6 h0=%#x", tls[0]);
    CHECK(tls[1] == 10u, "cmd6 h1=%#x", tls[1]);
    CHECK(tls[4] == NXFPS_CMIF_IN_MAGIC && tls[5] == 0u && tls[6] == 6u && tls[7] == 0u, "cmd6 CMIF in-header");
    CHECK(tls[8] == 176u && tls[9] == 0u, "cmd6 arg size=%u:%u", tls[8], tls[9]);

    nxfps_cmif_build_req(tls, NXFPS_SALTYSD_CMD_TERM, false, NULL, 0);
    CHECK(tls[0] == 4u && tls[1] == 8u, "cmd0 header: %#x %#x", tls[0], tls[1]);
    CHECK(tls[4] == NXFPS_CMIF_IN_MAGIC && tls[6] == 0u, "cmd0 CMIF");

    memset(tls, 0, sizeof tls);
    tls[0] = 0u;
    tls[1] = 0x80000000u | 8u;
    tls[2] = (1u << 1);
    tls[3] = 0x00012345u;
    tls[4] = NXFPS_CMIF_OUT_MAGIC;
    tls[6] = 0u;
    uint32_t res = 1u, h = 0u;
    CHECK(nxfps_cmif_parse_resp(tls, &res, &h, NULL, 0) == 0, "parse copy_handle");
    CHECK(res == 0u && h == 0x00012345u, "copy_handle res=%#x h=%#x", res, h);

    memset(tls, 0, sizeof tls);
    tls[0] = 0u;
    tls[1] = 0x80000000u | 8u;
    tls[2] = (1u << 5);
    tls[3] = 0x00054321u;
    tls[4] = NXFPS_CMIF_OUT_MAGIC;
    tls[6] = 0u;
    res = 1u;
    h = 0u;
    CHECK(nxfps_cmif_parse_resp(tls, &res, &h, NULL, 0) == 0, "parse move_handle");
    CHECK(res == 0u && h == 0x00054321u, "move_handle res=%#x h=%#x", res, h);

    memset(tls, 0, sizeof tls);
    tls[0] = 0u;
    tls[1] = 10u;
    tls[4] = NXFPS_CMIF_OUT_MAGIC;
    tls[6] = 0u;
    tls[8] = 0x120u;
    uint32_t off32 = 0u;
    CHECK(nxfps_cmif_parse_resp(tls, &res, NULL, &off32, sizeof off32) == 0, "parse cmd6 offset");
    CHECK(res == 0u && off32 == 0x120u, "cmd6 res=%#x off=%#x", res, off32);

    tls[4] = 0xDEADBEEFu;
    CHECK(nxfps_cmif_parse_resp(tls, &res, NULL, &off32, sizeof off32) == -1, "invalid SFCO rejected");
}

int main(void)
{
    test_layout();
    test_fps_tracking();
    test_shmem_search_and_alloc();
    test_cmif_wire_format();
    printf("nxfps_test: %d failed\n", g_fails);
    return g_fails != 0;
}
