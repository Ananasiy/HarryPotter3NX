// Unit test for smooth guest clock scaling (runtime/rt.c).
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "runtime/rt.h"

static int g_fail;

#define CHECK(cond, ...)                                                                             \
    do {                                                                                             \
        if (!(cond)) {                                                                               \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                     \
            fprintf(stderr, __VA_ARGS__);                                                            \
            fprintf(stderr, "\n");                                                                   \
            g_fail++;                                                                                \
        }                                                                                            \
    } while (0)

#define MS(x) ((u64)(x) * 1000000ull)

static u64 g_fake_raw;
static u64 fake_raw(void) { return g_fake_raw; }

static int g_mt_stop;
static int g_mt_mono_err;

static void *mt_reader(void *arg)
{
    (void)arg;
    u64 prev_g = rt_guest_ticks_ns();
    u64 prev_r = rt_rdtsc();
    while (!__atomic_load_n(&g_mt_stop, __ATOMIC_ACQUIRE)) {
        u64 g = rt_guest_ticks_ns();
        u64 r = rt_rdtsc();
        if (g < prev_g || r < prev_r)
            __atomic_store_n(&g_mt_mono_err, 1, __ATOMIC_RELAXED);
        prev_g = g;
        prev_r = r;
        float sc = rt_clock_scale();
        if (!(sc >= RT_CLOCK_SCALE_MIN - 1e-4f && sc <= 1.0f + 1e-4f))
            __atomic_store_n(&g_mt_mono_err, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}

static void test_realtime_multithread(void)
{
    CHECK(rt_clock_scale() == 1.0f, "initial scale %.4f != 1.0", rt_clock_scale());
    CHECK(__atomic_load_n(&rt_clock_slow_active, __ATOMIC_RELAXED) == 0, "initial slow_active != 0");

    pthread_t th;
    CHECK(pthread_create(&th, NULL, mt_reader, NULL) == 0, "pthread_create failed");
    for (int i = 0; i < 12; i++) {
        rt_clock_set_target_scale(0.22f);
        usleep(4000);
        if (i % 3 == 0) {
            rt_clock_pause(1);
            usleep(2000);
            rt_clock_sync();
            rt_clock_pause(0);
        }
        if (i % 2 == 0)
            rt_clock_reset_scale();
        else
            rt_clock_set_target_scale(1.0f);
        usleep(4000);
    }
    rt_clock_reset_scale();
    __atomic_store_n(&g_mt_stop, 1, __ATOMIC_RELEASE);
    pthread_join(th, NULL);

    CHECK(!__atomic_load_n(&g_mt_mono_err, __ATOMIC_RELAXED), "monotonicity or scale range violated in MT test");
    CHECK(rt_clock_scale() == 1.0f, "scale after reset %.4f != 1.0", rt_clock_scale());
    CHECK(__atomic_load_n(&rt_clock_slow_active, __ATOMIC_RELAXED) == 0, "slow_active after reset != 0");
}

static void test_steady_scale_small_steps(void)
{
    g_fake_raw = rt_ticks_ns() + MS(100000);
    rt_clock_raw_hook = fake_raw;
    rt_clock_reset_scale();
    (void)rt_guest_ticks_ns();

    rt_clock_set_target_scale(0.22f);
    g_fake_raw += MS(120);
    u64 t0 = rt_guest_ticks_ns();
    CHECK(fabsf(rt_clock_scale() - 0.22f) < 1e-5f, "expected steady 0.22, got %.6f", rt_clock_scale());

    u64 prev = t0;
    for (int i = 0; i < 1000; i++) {
        g_fake_raw += MS(1);
        u64 cur = rt_guest_ticks_ns();
        CHECK(cur >= prev, "non-monotonic 1ms step %d: %llu < %llu", i, (unsigned long long)cur,
              (unsigned long long)prev);
        prev = cur;
    }
    u64 elapsed_1ms = prev - t0;
    CHECK(llabs((long long)elapsed_1ms - (long long)MS(220)) <= 10,
          "1ms steps: got %llu ns, expected %llu ns", (unsigned long long)elapsed_1ms,
          (unsigned long long)MS(220));

    u64 t1 = prev;
    for (int i = 0; i < 400; i++) {
        g_fake_raw += MS(5);
        u64 cur = rt_rdtsc();
        CHECK(cur >= prev, "non-monotonic 5ms rdtsc step %d", i);
        prev = cur;
    }
    u64 elapsed_5ms = prev - t1;
    CHECK(llabs((long long)elapsed_5ms - (long long)MS(440)) <= 10,
          "5ms steps: got %llu ns, expected %llu ns", (unsigned long long)elapsed_5ms,
          (unsigned long long)MS(440));

    u64 t2 = prev;
    for (int i = 0; i < 3000; i++) {
        g_fake_raw += 333000ull;
        u64 cur = rt_guest_ticks_ns();
        CHECK(cur >= prev, "non-monotonic 333us step %d", i);
        prev = cur;
    }
    u64 expected_us = (u64)llround(3000.0 * 333000.0 * 0.22);
    CHECK(llabs((long long)(prev - t2) - (long long)expected_us) <= 10,
          "333us steps: got %llu ns, expected %llu ns", (unsigned long long)(prev - t2),
          (unsigned long long)expected_us);
}

static void test_smooth_ramp_in_out(void)
{
    rt_clock_reset_scale();
    g_fake_raw += MS(10);
    u64 start = rt_guest_ticks_ns();
    CHECK(rt_clock_scale() == 1.0f, "reset scale != 1.0");
    CHECK(__atomic_load_n(&rt_clock_slow_active, __ATOMIC_RELAXED) == 0, "slow_active should be 0 at 1.0");

    rt_clock_set_target_scale(0.22f);
    CHECK(__atomic_load_n(&rt_clock_slow_active, __ATOMIC_RELAXED) == 1, "slow_active should be 1 during ramp");
    float prev_sc = rt_clock_scale();
    CHECK(fabsf(prev_sc - 1.0f) < 1e-5f, "ramp must start smoothly from 1.0, got %.4f", prev_sc);

    u64 prev_t = start;
    for (int step = 1; step <= 20; step++) {
        g_fake_raw += MS(5);
        u64 cur_t = rt_guest_ticks_ns();
        float sc = rt_clock_scale();
        CHECK(cur_t >= prev_t, "ramp-in non-monotonic at step %d", step);
        CHECK(sc <= prev_sc + 1e-6f, "ramp-in scale rose at step %d: %.4f -> %.4f", step, prev_sc, sc);
        if (step == 9)
            CHECK(sc > 0.45f && sc < 0.75f, "mid ramp-in scale out of range: %.4f", sc);
        prev_t = cur_t;
        prev_sc = sc;
    }
    CHECK(fabsf(rt_clock_scale() - 0.22f) < 1e-5f, "ramp-in did not reach 0.22 in 100 ms: %.4f", rt_clock_scale());
    double ramp_ms = (double)(prev_t - start) / 1e6;
    CHECK(fabs(ramp_ms - 56.983) < 0.2, "ramp-in integral %.3f ms != ~56.983 ms", ramp_ms);

    u64 out_start = prev_t;
    rt_clock_set_target_scale(1.0f);
    for (int step = 1; step <= 20; step++) {
        g_fake_raw += MS(5);
        u64 cur_t = rt_guest_ticks_ns();
        float sc = rt_clock_scale();
        CHECK(cur_t >= prev_t, "ramp-out non-monotonic at step %d", step);
        CHECK(sc >= prev_sc - 1e-6f, "ramp-out scale dropped at step %d: %.4f -> %.4f", step, prev_sc, sc);
        prev_t = cur_t;
        prev_sc = sc;
    }
    CHECK(rt_clock_scale() == 1.0f, "ramp-out did not reach 1.0 in 100 ms: %.4f", rt_clock_scale());
    CHECK(__atomic_load_n(&rt_clock_slow_active, __ATOMIC_RELAXED) == 0,
          "slow_active must return to 0 after ramp-out completes");
    double out_ms = (double)(prev_t - out_start) / 1e6;
    CHECK(fabs(out_ms - 65.017) < 0.2, "ramp-out integral %.3f ms != ~65.017 ms", out_ms);

    u64 a = rt_rdtsc();
    g_fake_raw += MS(50);
    u64 b = rt_rdtsc();
    CHECK(b - a == MS(50), "fast-path 1:1 after ramp-out failed: %llu != %llu", (unsigned long long)(b - a),
          (unsigned long long)MS(50));
    g_fake_raw += MS(10000);
    u64 c = rt_rdtsc();
    CHECK(c - b == MS(10000), "fast-path 10s failed: %llu", (unsigned long long)(c - b));
    g_fake_raw += MS(10);
    rt_clock_set_target_scale(0.22f);
    g_fake_raw += MS(10);
    u64 d = rt_rdtsc();
    CHECK(d >= c + MS(10), "transition fast->slow lost time or went backwards: c=%llu d=%llu",
          (unsigned long long)c, (unsigned long long)d);
}

static void test_pause_sync_and_reset(void)
{
    rt_clock_reset_scale();
    g_fake_raw += MS(10);
    (void)rt_guest_ticks_ns();

    rt_clock_set_target_scale(0.22f);
    g_fake_raw += MS(45);
    u64 before_pause = rt_guest_ticks_ns();
    float sc_before = rt_clock_scale();
    CHECK(sc_before > 0.45f && sc_before < 0.75f, "unexpected scale before pause: %.4f", sc_before);

    rt_clock_pause(1);
    g_fake_raw += MS(5000);
    u64 during_pause = rt_guest_ticks_ns();
    u64 rdtsc_pause = rt_rdtsc();
    CHECK(during_pause == before_pause, "guest clock moved during pause: %llu != %llu",
          (unsigned long long)during_pause, (unsigned long long)before_pause);
    CHECK(rdtsc_pause == before_pause, "rdtsc moved during pause: %llu != %llu",
          (unsigned long long)rdtsc_pause, (unsigned long long)before_pause);
    CHECK(fabsf(rt_clock_scale() - sc_before) < 1e-5f, "scale changed during pause: %.4f -> %.4f",
          sc_before, rt_clock_scale());

    rt_clock_pause(0);
    u64 right_after = rt_guest_ticks_ns();
    CHECK(right_after == before_pause, "guest clock jumped on unpause: %llu != %llu",
          (unsigned long long)right_after, (unsigned long long)before_pause);

    g_fake_raw += MS(3600000);
    rt_clock_sync();
    u64 after_sync = rt_guest_ticks_ns();
    CHECK(after_sync == before_pause, "rt_clock_sync shifted guest clock: %llu != %llu",
          (unsigned long long)after_sync, (unsigned long long)before_pause);

    g_fake_raw += MS(100);
    u64 pre_reset = rt_guest_ticks_ns();
    CHECK(fabsf(rt_clock_scale() - 0.22f) < 1e-5f, "expected 0.22 before reset, got %.4f", rt_clock_scale());
    rt_clock_reset_scale();
    CHECK(rt_clock_scale() == 1.0f, "reset_scale did not immediately set 1.0f: %.4f", rt_clock_scale());
    CHECK(__atomic_load_n(&rt_clock_slow_active, __ATOMIC_RELAXED) == 0, "slow_active != 0 after reset_scale");
    u64 post_reset = rt_guest_ticks_ns();
    CHECK(post_reset == pre_reset, "reset_scale jumped clock: %llu != %llu",
          (unsigned long long)post_reset, (unsigned long long)pre_reset);
    g_fake_raw += MS(25);
    u64 after_25 = rt_guest_ticks_ns();
    CHECK(after_25 - post_reset == MS(25), "after reset_scale clock not 1:1: %llu",
          (unsigned long long)(after_25 - post_reset));

    u64 fast_t0 = rt_rdtsc();
    g_fake_raw += MS(1000000);
    rt_clock_sync();
    u64 fast_t1 = rt_rdtsc();
    CHECK(fast_t1 == fast_t0, "rt_clock_sync on fast path failed: %llu != %llu",
          (unsigned long long)fast_t1, (unsigned long long)fast_t0);

    rt_clock_set_target_scale(0.22f);
    g_fake_raw += MS(150);
    u64 slow_now = rt_guest_ticks_ns();
    rt_clock_reset_scale();
    u64 lf = __atomic_load_n(&rt_clock_last_fast, __ATOMIC_ACQUIRE);
    CHECK(lf >= slow_now, "clock_publish_fast_locked did not advance rt_clock_last_fast: %llu < %llu",
          (unsigned long long)lf, (unsigned long long)slow_now);

    u64 saved_raw = g_fake_raw;
    g_fake_raw = saved_raw - MS(50);
    u64 stale_rd = rt_rdtsc();
    CHECK(stale_rd >= slow_now, "rt_rdtsc went backward on stale raw: %llu < %llu",
          (unsigned long long)stale_rd, (unsigned long long)slow_now);
    g_fake_raw = saved_raw;
}

static void test_clamp_and_bounds(void)
{
    rt_clock_reset_scale();
    g_fake_raw += MS(10);
    (void)rt_guest_ticks_ns();

    rt_clock_set_target_scale(-5.0f);
    g_fake_raw += MS(200);
    CHECK(fabsf(rt_clock_scale() - RT_CLOCK_SCALE_MIN) < 1e-5f, "negative scale not clamped to min: %.4f",
          rt_clock_scale());

    rt_clock_set_target_scale(0.0f);
    g_fake_raw += MS(50);
    CHECK(fabsf(rt_clock_scale() - RT_CLOCK_SCALE_MIN) < 1e-5f, "zero scale not clamped to min: %.4f",
          rt_clock_scale());

    rt_clock_set_target_scale(5.0f);
    g_fake_raw += MS(200);
    CHECK(rt_clock_scale() == 1.0f, ">1 scale not clamped to 1.0: %.4f", rt_clock_scale());

    rt_clock_set_target_scale(0.22f);
    g_fake_raw += MS(200);
    CHECK(fabsf(rt_clock_scale() - 0.22f) < 1e-5f, "expected 0.22 before NaN test");
    rt_clock_set_target_scale(NAN);
    g_fake_raw += MS(200);
    CHECK(rt_clock_scale() == 1.0f, "NaN scale should safely target 1.0: %.4f", rt_clock_scale());

    rt_clock_set_target_scale(0.22f);
    g_fake_raw += MS(200);
    u64 before_spike = rt_guest_ticks_ns();
    g_fake_raw += MS(10000);
    u64 after_spike = rt_guest_ticks_ns();
    CHECK(llabs((long long)(after_spike - before_spike) - (long long)MS(110)) <= 10,
          "500ms clamp in slow-mo: got %llu ns, expected %llu ns",
          (unsigned long long)(after_spike - before_spike), (unsigned long long)MS(110));

    rt_clock_reset_scale();
    rt_clock_raw_hook = NULL;
}

int main(void)
{
    test_realtime_multithread();
    test_steady_scale_small_steps();
    test_smooth_ramp_in_out();
    test_pause_sync_and_reset();
    test_clamp_and_bounds();
    if (g_fail) {
        fprintf(stderr, "clock_scale_test: %d failures\n", g_fail);
        return 1;
    }
    printf("clock_scale_test: all checks passed\n");
    return 0;
}
