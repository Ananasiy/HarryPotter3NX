// Декодер звука Bink (вариант DCT — все файлы игры, ревизия 'i'). Пакет кадра — последовательность блоков,
// каждый выровнен на 32 бита; биты читаются младшими вперёд. Блок: 2 бита (пропуск), затем на канал:
// коэффициенты 0 и 1 (float: 5 бит степени, 23 мантиссы, знак), 8-битные индексы шага квантования полос
// (границы — критические частоты слуха), остальные коэффициенты группами (длина группы — 8 или по таблице
// RLE, ширина значений 4 бита, знак отдельным битом), DCT-III длины N и плавный переход первых N/16 сэмплов
// от хвоста предыдущего блока. Выход блока — N − N/16 сэмплов на канал.
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__) && !defined(BINK_AUDIO_SCALAR)
#include <arm_neon.h>
#define BINK_USE_NEON 1
#else
#define BINK_USE_NEON 0
#endif

#include "runtime/hle/bink.h"

#define MAX_N 2048

static const u16 crit_freq[25] = {100,  200,  300,  400,  510,  630,  770,  920,  1080, 1270, 1480,  1720, 2000,
                                  2320, 2700, 3150, 3700, 4400, 5300, 6400, 7700, 9500, 12000, 15500, 24500};
static const u8 rle_len[16] = {2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 32, 64};

// floor(56 / (width + 1)): макс. число коэффициентов, гарантированно помещающихся в >= 57 валидных бит u64
static const u8 max_per_56[16] = {0, 28, 18, 14, 11, 9, 8, 7, 6, 5, 5, 4, 4, 4, 3, 3};

// Компактные LUT (4 КиБ всего) для width=1 (4 коэфф./шаг) и width=2 (3 коэфф./шаг); для width>=3 быстрее чистый ALU
typedef struct {
    s8 c[4];
    u8 bits;
    u8 pad[3];
} lut4;

typedef struct {
    s8 c[3];
    u8 bits;
} lut3;

typedef struct {
    lut4 w1[256];
    lut3 w2[512];
} bink_luts;

static bink_luts g_luts;
static _Atomic int g_luts_state;

static const bink_luts *get_luts(void)
{
    if (atomic_load_explicit(&g_luts_state, memory_order_acquire) == 2)
        return &g_luts;
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(&g_luts_state, &expected, 1, memory_order_acq_rel,
                                                memory_order_acquire)) {
        for (u32 b = 0; b < 256u; b++) {
            u32 x = b, used = 0;
            for (int k = 0; k < 4; k++) {
                if (x & 1u) {
                    g_luts.w1[b].c[k] = (x & 2u) ? -1 : 1;
                    x >>= 2;
                    used += 2;
                } else {
                    g_luts.w1[b].c[k] = 0;
                    x >>= 1;
                    used += 1;
                }
            }
            g_luts.w1[b].bits = (u8)used;
        }
        for (u32 b = 0; b < 512u; b++) {
            u32 x = b, used = 0;
            for (int k = 0; k < 3; k++) {
                u32 v = x & 3u;
                if (v) {
                    g_luts.w2[b].c[k] = (s8)((x & 4u) ? -(int)v : (int)v);
                    x >>= 3;
                    used += 3;
                } else {
                    g_luts.w2[b].c[k] = 0;
                    x >>= 2;
                    used += 2;
                }
            }
            g_luts.w2[b].bits = (u8)used;
        }
        atomic_store_explicit(&g_luts_state, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&g_luts_state, memory_order_acquire) != 2) {
        }
    }
    return &g_luts;
}

// Общие неизменяемые тригонометрические таблицы для трёх возможных длин блока (N = 512, 1024, 2048)
typedef struct {
    float root;
    float quant_table[96];
    _Alignas(16) float tw_re[MAX_N];
    _Alignas(16) float tw_im[MAX_N];
    _Alignas(16) float fft_re[MAX_N / 2];
    _Alignas(16) float fft_im[MAX_N / 2];
    _Alignas(16) float st_re[MAX_N / 2];  // W_{2*half}^j по смещению half
    _Alignas(16) float st_im[MAX_N / 2];
    _Alignas(16) float w3_re[MAX_N / 4];  // W_{4*m}^{3j} для radix-4 по смещению m (m <= h/4)
    _Alignas(16) float w3_im[MAX_N / 4];
    u16 rev[MAX_N / 2];
} bink_tables;

static bink_tables g_tabs[3];
static _Atomic int g_tab_state[3];

static const bink_tables *get_tables(u32 nbits)
{
    u32 idx = nbits - 9u;
    if (atomic_load_explicit(&g_tab_state[idx], memory_order_acquire) == 2)
        return &g_tabs[idx];
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(&g_tab_state[idx], &expected, 1, memory_order_acq_rel,
                                                memory_order_acquire)) {
        bink_tables *t = &g_tabs[idx];
        u32 n = 1u << nbits, h = n / 2u;
        t->root = (float)n / (sqrtf((float)n) * 32768.0f);
        for (int i = 0; i < 96; i++)
            t->quant_table[i] = expf((float)i * 0.15289164787221953823f) * t->root;
        const double pi = 3.14159265358979323846;
        for (u32 k = 0; k < n; k++) {
            t->tw_re[k] = (float)cos(pi * k / (2.0 * n));
            t->tw_im[k] = (float)sin(pi * k / (2.0 * n));
        }
        for (u32 k = 0; k < h; k++) {
            t->fft_re[k] = (float)cos(2.0 * pi * k / n);
            t->fft_im[k] = (float)sin(2.0 * pi * k / n);
            u32 r = 0;
            for (u32 b = 0; b + 1 < nbits; b++)
                r |= ((k >> b) & 1u) << (nbits - 2u - b);
            t->rev[k] = (u16)r;
        }
        for (u32 len = 2; len <= h; len <<= 1) {
            u32 half = len / 2u, step = n / len;
            for (u32 j = 0; j < half; j++) {
                t->st_re[half + j] = t->fft_re[j * step];
                t->st_im[half + j] = t->fft_im[j * step];
            }
        }
        for (u32 m = 4; m * 4u <= h; m <<= 1) {
            for (u32 j = 0; j < m; j++) {
                double ang = 2.0 * pi * (double)(3u * j) / (double)(4u * m);
                t->w3_re[m + j] = (float)cos(ang);
                t->w3_im[m + j] = (float)sin(ang);
            }
        }
        atomic_store_explicit(&g_tab_state[idx], 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&g_tab_state[idx], memory_order_acquire) != 2) {
        }
    }
    return &g_tabs[idx];
}

struct bink_audio {
    u32 channels, n, nbits, overlap, nbands;
    u32 bands[26];
    const bink_tables *tab;
    const bink_luts *luts;
    int first;
    _Alignas(16) float prev[2][MAX_N / 16];
    _Alignas(16) float coef[2][MAX_N];
};

typedef struct {
    const u8 *p;
    u32 pos, end;  // в битах
} bits;

static inline u64 load_bits(const u8 *p, u32 pos)
{
    u64 w;
    memcpy(&w, p + (pos >> 3), 8);
    return w >> (pos & 7u);
}

// n <= 23 бит; за концом пакета — нули. Внутри пакета — одно чтение 8 байт (хост little-endian), у конца — по биту
static inline u32 get(bits *b, u32 n)
{
    u32 pos = b->pos;
    if (pos + n <= b->end && (pos >> 3) + 8 <= (b->end >> 3)) {
        b->pos = pos + n;
        return (u32)load_bits(b->p, pos) & (u32)((1ull << n) - 1);
    }
    u32 v = 0;
    for (u32 i = 0; i < n; i++, b->pos++)
        if (b->pos < b->end)
            v |= (u32)((b->p[b->pos >> 3] >> (b->pos & 7)) & 1) << i;
    return v;
}

static float get_float(bits *b)
{
    int power = (int)get(b, 5);
    float f = ldexpf((float)get(b, 23), power - 23);
    return get(b, 1) ? -f : f;
}

bink_audio *bink_audio_new(u32 rate, u32 channels, int dct, int revision)
{
    if (!dct || revision == 'b' || channels < 1 || channels > 2 || !rate) {
        fprintf(stderr, "[bink] audio %u Hz x%u %s rev '%c': not supported\n", rate, channels, dct ? "DCT" : "RDFT",
                revision);
        return NULL;
    }
    bink_audio *a = calloc(1, sizeof *a);
    if (!a)
        return NULL;
    a->nbits = rate < 22050 ? 9 : rate < 44100 ? 10 : 11;
    a->n = 1u << a->nbits;
    a->overlap = a->n / 16u;
    a->channels = channels;
    a->tab = get_tables(a->nbits);
    a->luts = get_luts();
    u64 half = ((u64)rate + 1ull) / 2ull;
    for (a->nbands = 1; a->nbands < 25; a->nbands++)
        if (half <= crit_freq[a->nbands - 1])
            break;
    a->bands[0] = 2;
    for (u32 i = 1; i < a->nbands; i++) {
        u32 bi = (u32)(((u64)crit_freq[i - 1] * a->n / half) & ~1ull);
        if (bi < a->bands[i - 1])
            bi = a->bands[i - 1];
        if (bi > a->n)
            bi = a->n;
        a->bands[i] = bi;
    }
    a->bands[a->nbands] = a->n;
    a->first = 1;
    return a;
}

void bink_audio_free(bink_audio *a) { free(a); }

void bink_audio_reset(bink_audio *a)
{
    if (a)
        a->first = 1;
}

#if BINK_USE_NEON
static inline float32x4_t rev4_f32(float32x4_t v)
{
    float32x4_t t = vrev64q_f32(v);
    return vextq_f32(t, t, 2);
}
#endif

// x[i] = 2/N · (X0 + Σ_{k≥1} X_k cos(πk(2i+1)/2N)) — обратное DCT-II через ОБПФ длины h = N/2 (radix-4 + NEON)
static void idct(bink_audio *a, float *x)
{
    const bink_tables *tab = a->tab;
    const float *tw_re = tab->tw_re, *tw_im = tab->tw_im;
    const float *fft_re = tab->fft_re, *fft_im = tab->fft_im;
    const u16 *rev = tab->rev;
    u32 n = a->n, h = n / 2u;
    _Alignas(16) float re[MAX_N / 2], im[MAX_N / 2];

    x[0] *= 2.0f;
#if BINK_USE_NEON
    for (u32 k = 0; k < 4u; k++) {
        u32 k2 = k + h;
        float xr = x[k], xi = k ? -x[n - k] : 0.0f, yr = x[k2], yi = -x[n - k2];
        float vr = xr * tw_re[k] - xi * tw_im[k], vi = xr * tw_im[k] + xi * tw_re[k];
        float ur = yr * tw_re[k2] - yi * tw_im[k2], ui = yr * tw_im[k2] + yi * tw_re[k2];
        float dr = vr - ur, di = vi - ui, wr = fft_re[k], wi = fft_im[k];
        float odr = dr * wr - di * wi, odi = dr * wi + di * wr;
        u32 r = rev[k];
        re[r] = vr + ur - odi;
        im[r] = vi + ui + odr;
    }
    for (u32 k = 4u; k < h; k += 4u) {
        u32 k2 = k + h;
        float32x4_t xr = vld1q_f32(x + k);
        float32x4_t xi = vnegq_f32(rev4_f32(vld1q_f32(x + n - k - 3u)));
        float32x4_t yr = vld1q_f32(x + k2);
        float32x4_t yi = vnegq_f32(rev4_f32(vld1q_f32(x + h - k - 3u)));
        float32x4_t tr0 = vld1q_f32(tw_re + k), ti0 = vld1q_f32(tw_im + k);
        float32x4_t tr1 = vld1q_f32(tw_re + k2), ti1 = vld1q_f32(tw_im + k2);
        float32x4_t vr = vfmsq_f32(vmulq_f32(xr, tr0), xi, ti0);
        float32x4_t vi = vfmaq_f32(vmulq_f32(xr, ti0), xi, tr0);
        float32x4_t ur = vfmsq_f32(vmulq_f32(yr, tr1), yi, ti1);
        float32x4_t ui = vfmaq_f32(vmulq_f32(yr, ti1), yi, tr1);
        float32x4_t dr = vsubq_f32(vr, ur), di = vsubq_f32(vi, ui);
        float32x4_t wr = vld1q_f32(fft_re + k), wi = vld1q_f32(fft_im + k);
        float32x4_t odr = vfmsq_f32(vmulq_f32(dr, wr), di, wi);
        float32x4_t odi = vfmaq_f32(vmulq_f32(dr, wi), di, wr);
        float32x4_t orv = vsubq_f32(vaddq_f32(vr, ur), odi);
        float32x4_t oiv = vaddq_f32(vaddq_f32(vi, ui), odr);
        vst1q_lane_f32(re + rev[k + 0u], orv, 0);
        vst1q_lane_f32(im + rev[k + 0u], oiv, 0);
        vst1q_lane_f32(re + rev[k + 1u], orv, 1);
        vst1q_lane_f32(im + rev[k + 1u], oiv, 1);
        vst1q_lane_f32(re + rev[k + 2u], orv, 2);
        vst1q_lane_f32(im + rev[k + 2u], oiv, 2);
        vst1q_lane_f32(re + rev[k + 3u], orv, 3);
        vst1q_lane_f32(im + rev[k + 3u], oiv, 3);
    }

    // Стадии len=2 и len=4 объединены в radix-4 без умножений
    for (u32 s = 0; s < h; s += 16u) {
        float32x4x4_t r = vld4q_f32(re + s);
        float32x4x4_t m = vld4q_f32(im + s);
        float32x4_t a0r = vaddq_f32(r.val[0], r.val[1]), a1r = vsubq_f32(r.val[0], r.val[1]);
        float32x4_t a2r = vaddq_f32(r.val[2], r.val[3]), a3r = vsubq_f32(r.val[2], r.val[3]);
        float32x4_t a0i = vaddq_f32(m.val[0], m.val[1]), a1i = vsubq_f32(m.val[0], m.val[1]);
        float32x4_t a2i = vaddq_f32(m.val[2], m.val[3]), a3i = vsubq_f32(m.val[2], m.val[3]);
        float32x4x4_t out_r = {{vaddq_f32(a0r, a2r), vsubq_f32(a1r, a3i), vsubq_f32(a0r, a2r), vaddq_f32(a1r, a3i)}};
        float32x4x4_t out_i = {{vaddq_f32(a0i, a2i), vaddq_f32(a1i, a3r), vsubq_f32(a0i, a2i), vsubq_f32(a1i, a3r)}};
        vst4q_f32(re + s, out_r);
        vst4q_f32(im + s, out_i);
    }

    u32 m = 4u;
    if (a->nbits == 10u) {
        // Для h=512 (нечётное число оставшихся стадий): стадия len=8, затем чистый radix-4 до 512
        float32x4_t wr = vld1q_f32(tab->st_re + 4u);
        float32x4_t wi = vld1q_f32(tab->st_im + 4u);
        for (u32 s = 0; s < h; s += 8u) {
            float32x4_t pr = vld1q_f32(re + s), pi = vld1q_f32(im + s);
            float32x4_t qr = vld1q_f32(re + s + 4u), qi = vld1q_f32(im + s + 4u);
            float32x4_t tr = vfmsq_f32(vmulq_f32(qr, wr), qi, wi);
            float32x4_t ti = vfmaq_f32(vmulq_f32(qr, wi), qi, wr);
            vst1q_f32(re + s, vaddq_f32(pr, tr));
            vst1q_f32(im + s, vaddq_f32(pi, ti));
            vst1q_f32(re + s + 4u, vsubq_f32(pr, tr));
            vst1q_f32(im + s + 4u, vsubq_f32(pi, ti));
        }
        m = 8u;
    }

    // Объединённые стадии radix-4 (3 комплексных умножения на 4 элемента, вдвое меньше проходов по памяти)
    for (; m * 4u <= h; m <<= 2) {
        u32 step = m * 4u, m2 = m * 2u, m3 = m * 3u;
        const float *w2r = tab->st_re + m, *w2i = tab->st_im + m;
        const float *w1r = tab->st_re + m2, *w1i = tab->st_im + m2;
        const float *w3r = tab->w3_re + m, *w3i = tab->w3_im + m;
        for (u32 s = 0; s < h; s += step) {
            float *r0 = re + s, *i0 = im + s;
            for (u32 j = 0; j < m; j += 4u) {
                float32x4_t z0r = vld1q_f32(r0 + j), z0i = vld1q_f32(i0 + j);
                float32x4_t z1r = vld1q_f32(r0 + m + j), z1i = vld1q_f32(i0 + m + j);
                float32x4_t z2r = vld1q_f32(r0 + m2 + j), z2i = vld1q_f32(i0 + m2 + j);
                float32x4_t z3r = vld1q_f32(r0 + m3 + j), z3i = vld1q_f32(i0 + m3 + j);
                float32x4_t a2r = vld1q_f32(w2r + j), a2i = vld1q_f32(w2i + j);
                float32x4_t a1r = vld1q_f32(w1r + j), a1i = vld1q_f32(w1i + j);
                float32x4_t a3r = vld1q_f32(w3r + j), a3i = vld1q_f32(w3i + j);
                float32x4_t t1r = vfmsq_f32(vmulq_f32(z1r, a2r), z1i, a2i);
                float32x4_t t1i = vfmaq_f32(vmulq_f32(z1r, a2i), z1i, a2r);
                float32x4_t t2r = vfmsq_f32(vmulq_f32(z2r, a1r), z2i, a1i);
                float32x4_t t2i = vfmaq_f32(vmulq_f32(z2r, a1i), z2i, a1r);
                float32x4_t t3r = vfmsq_f32(vmulq_f32(z3r, a3r), z3i, a3i);
                float32x4_t t3i = vfmaq_f32(vmulq_f32(z3r, a3i), z3i, a3r);
                float32x4_t u0r = vaddq_f32(z0r, t1r), u0i = vaddq_f32(z0i, t1i);
                float32x4_t u1r = vsubq_f32(z0r, t1r), u1i = vsubq_f32(z0i, t1i);
                float32x4_t u2r = vaddq_f32(t2r, t3r), u2i = vaddq_f32(t2i, t3i);
                float32x4_t u3r = vsubq_f32(t2r, t3r), u3i = vsubq_f32(t2i, t3i);
                vst1q_f32(r0 + j, vaddq_f32(u0r, u2r));
                vst1q_f32(i0 + j, vaddq_f32(u0i, u2i));
                vst1q_f32(r0 + m + j, vsubq_f32(u1r, u3i));
                vst1q_f32(i0 + m + j, vaddq_f32(u1i, u3r));
                vst1q_f32(r0 + m2 + j, vsubq_f32(u0r, u2r));
                vst1q_f32(i0 + m2 + j, vsubq_f32(u0i, u2i));
                vst1q_f32(r0 + m3 + j, vaddq_f32(u1r, u3i));
                vst1q_f32(i0 + m3 + j, vsubq_f32(u1i, u3r));
            }
        }
    }

    float32x4_t vscale = vdupq_n_f32(1.0f / (float)n);
    for (u32 j = 0; j < h / 2u; j += 4u) {
        u32 rj = h - 4u - j;
        float32x4x4_t o = {{
            vmulq_f32(vld1q_f32(re + j), vscale),
            vmulq_f32(rev4_f32(vld1q_f32(im + rj)), vscale),
            vmulq_f32(vld1q_f32(im + j), vscale),
            vmulq_f32(rev4_f32(vld1q_f32(re + rj)), vscale),
        }};
        vst4q_f32(x + 4u * j, o);
    }
#else
    for (u32 k = 0; k < h; k++) {
        u32 k2 = k + h;
        float xr = x[k], xi = k ? -x[n - k] : 0.0f, yr = x[k2], yi = -x[n - k2];
        float vr = xr * tw_re[k] - xi * tw_im[k], vi = xr * tw_im[k] + xi * tw_re[k];
        float ur = yr * tw_re[k2] - yi * tw_im[k2], ui = yr * tw_im[k2] + yi * tw_re[k2];
        float dr = vr - ur, di = vi - ui, wr = fft_re[k], wi = fft_im[k];
        float odr = dr * wr - di * wi, odi = dr * wi + di * wr;
        u32 r = rev[k];
        re[r] = vr + ur - odi;
        im[r] = vi + ui + odr;
    }
    for (u32 s = 0; s < h; s += 4u) {
        float a0r = re[s] + re[s + 1], a1r = re[s] - re[s + 1];
        float a2r = re[s + 2] + re[s + 3], a3r = re[s + 2] - re[s + 3];
        float a0i = im[s] + im[s + 1], a1i = im[s] - im[s + 1];
        float a2i = im[s + 2] + im[s + 3], a3i = im[s + 2] - im[s + 3];
        re[s + 0] = a0r + a2r;
        im[s + 0] = a0i + a2i;
        re[s + 1] = a1r - a3i;
        im[s + 1] = a1i + a3r;
        re[s + 2] = a0r - a2r;
        im[s + 2] = a0i - a2i;
        re[s + 3] = a1r + a3i;
        im[s + 3] = a1i - a3r;
    }
    for (u32 len = 8u; len <= h; len <<= 1) {
        u32 half = len / 2u;
        const float *wre = tab->st_re + half, *wim = tab->st_im + half;
        for (u32 s = 0; s < h; s += len)
            for (u32 j = 0; j < half; j++) {
                float wr = wre[j], wi = wim[j];
                u32 p = s + j, q = p + half;
                float tr = re[q] * wr - im[q] * wi, ti = re[q] * wi + im[q] * wr;
                re[q] = re[p] - tr;
                im[q] = im[p] - ti;
                re[p] += tr;
                im[p] += ti;
            }
    }
    float scale = 1.0f / (float)n;
    for (u32 m = 0; m < h; m++) {
        u32 t = n - 1 - m;
        x[2 * m] = (m & 1 ? im[m >> 1] : re[m >> 1]) * scale;
        x[2 * m + 1] = (t & 1 ? im[t >> 1] : re[t >> 1]) * scale;
    }
#endif
}

static int decode_block(bink_audio *a, bits *b)
{
    const bink_tables *tab = a->tab;
    const bink_luts *luts = a->luts;
    const u8 *bp = b->p;
    u32 end_bytes = b->end >> 3;
    get(b, 2);
    for (u32 ch = 0; ch < a->channels; ch++) {
        float *c = a->coef[ch], quant[25];
        if (b->pos > b->end || b->end - b->pos < 58 + a->nbands * 8)
            return 0;
        c[0] = get_float(b) * tab->root;
        c[1] = get_float(b) * tab->root;
        for (u32 i = 0; i < a->nbands; i++) {
            u32 v = get(b, 8);
            quant[i] = tab->quant_table[v < 95 ? v : 95];
        }
        u32 k = 0, i = 2;
        float q = quant[0];
        while (i < a->n) {
            u32 j = i + (get(b, 1) ? rle_len[get(b, 4)] * 8u : 8u);
            if (j > a->n)
                j = a->n;
            u32 width = get(b, 4);
            if (!width) {
                memset(c + i, 0, (j - i) * sizeof *c);
                i = j;
                while (k < a->nbands && a->bands[k] < i)
                    q = quant[k++];
                continue;
            }
            u32 pos = b->pos;
            while (i < j && pos <= b->end && (pos >> 3) + 8u <= end_bytes) {
                while (k < a->nbands && a->bands[k] <= i)
                    q = quant[k++];
                u32 stop = (k < a->nbands && a->bands[k] < j) ? a->bands[k] : j;
                u32 rem_bits = b->end - pos;
                if (width == 1u) {
                    u32 max_batches = rem_bits >> 3;
                    if (!max_batches || stop - i < 4u) {
                        u32 batch = stop - i;
                        if (batch > rem_bits >> 1)
                            batch = rem_bits >> 1;
                        if (!batch)
                            break;
                        u64 acc = load_bits(bp, pos);
                        float mq = -q;
                        u32 used = 0;
                        for (u32 r = 0; r < batch; r++, i++) {
                            u32 x = (u32)acc, v = x & 1u, step = 1u + v;
                            acc >>= step;
                            used += step;
                            c[i] = v ? ((x & 2u) ? mq : q) : 0.0f;
                        }
                        pos += used;
                    } else {
                        u32 batch = (stop - i) >> 2;
                        if (batch > 7u)
                            batch = 7u;
                        if (batch > max_batches)
                            batch = max_batches;
                        u64 acc = load_bits(bp, pos);
                        u32 used = 0;
                        for (u32 r = 0; r < batch; r++, i += 4u) {
                            const lut4 *e = &luts->w1[acc & 0xFFu];
                            acc >>= e->bits;
                            used += e->bits;
                            c[i + 0u] = (float)e->c[0] * q;
                            c[i + 1u] = (float)e->c[1] * q;
                            c[i + 2u] = (float)e->c[2] * q;
                            c[i + 3u] = (float)e->c[3] * q;
                        }
                        pos += used;
                    }
                } else if (width == 2u) {
                    u32 max_batches = rem_bits / 9u;
                    if (!max_batches || stop - i < 3u) {
                        u32 batch = stop - i;
                        u32 fit = rem_bits / 3u;
                        if (batch > fit)
                            batch = fit;
                        if (!batch)
                            break;
                        u64 acc = load_bits(bp, pos);
                        float mq = -q;
                        u32 used = 0;
                        for (u32 r = 0; r < batch; r++, i++) {
                            u32 x = (u32)acc, v = x & 3u, step = 2u + (v != 0u);
                            acc >>= step;
                            used += step;
                            c[i] = (float)v * ((x & 4u) ? mq : q);
                        }
                        pos += used;
                    } else {
                        u32 batch = (stop - i) / 3u;
                        if (batch > 6u)
                            batch = 6u;
                        if (batch > max_batches)
                            batch = max_batches;
                        u64 acc = load_bits(bp, pos);
                        u32 used = 0;
                        for (u32 r = 0; r < batch; r++, i += 3u) {
                            const lut3 *e = &luts->w2[acc & 0x1FFu];
                            acc >>= e->bits;
                            used += e->bits;
                            c[i + 0u] = (float)e->c[0] * q;
                            c[i + 1u] = (float)e->c[1] * q;
                            c[i + 2u] = (float)e->c[2] * q;
                        }
                        pos += used;
                    }
                } else {
                    u32 mask = (1u << width) - 1u, sgn_bit = 1u << width;
                    u32 max_w = width + 1u;
                    u32 mper = max_per_56[width];
                    u32 batch = stop - i;
                    if (batch > mper)
                        batch = mper;
                    if (batch * max_w > rem_bits) {
                        batch = rem_bits / max_w;
                        if (!batch)
                            break;
                    }
                    u64 acc = load_bits(bp, pos);
                    float mq = -q;
                    u32 used = 0;
                    for (u32 r = 0; r < batch; r++, i++) {
                        u32 x = (u32)acc, v = x & mask, step = width + (v != 0u);
                        acc >>= step;
                        used += step;
                        c[i] = (float)v * ((x & sgn_bit) ? mq : q);
                    }
                    pos += used;
                }
            }
            b->pos = pos;
            for (; i < j; i++) {
                while (k < a->nbands && a->bands[k] <= i)
                    q = quant[k++];
                u32 v = get(b, width);
                c[i] = v ? (get(b, 1) ? -q : q) * (float)v : 0.0f;
            }
        }
        idct(a, c);
    }
    // плавный переход: веса считаются по чередующимся сэмплам (как у исходного декодера с чередованием каналов)
    u32 count = a->overlap * a->channels;
    float inv_count = 1.0f / (float)count;
    for (u32 ch = 0; ch < a->channels; ch++) {
        float *c = a->coef[ch];
        if (!a->first)
            for (u32 i = 0, j = ch; i < a->overlap; i++, j += a->channels)
                c[i] = (a->prev[ch][i] * (float)(count - j) + c[i] * (float)j) * inv_count;
        memcpy(a->prev[ch], c + a->n - a->overlap, a->overlap * sizeof *c);
    }
    a->first = 0;
    return 1;
}

static s16 to_s16(float f)
{
    if (!(f == f))  // NaN из повреждённого потока
        return 0;
    if (f >= 1.0f)
        return 32767;
    if (f <= -1.0f)
        return -32768;
    long v = lrintf(f * 32768.0f);
    return (s16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

u32 bink_audio_decode(bink_audio *a, const u8 *packet, u32 bytes, s16 *out, u32 max)
{
    // Предел 0x0FFFFFFF байт (< 2^31 бит) оставляет запас до UINT32_MAX, чтобы b.pos в decode_block не переполнял u32
    if (!a || !packet || !out || !bytes || !max || bytes > 0x0FFFFFFFu)
        return 0;
    bits b = {packet, 0, bytes * 8u};
    u32 got = 0, per = a->n - a->overlap;
    while (b.pos <= b.end && b.end - b.pos >= 32 && decode_block(a, &b)) {
        u32 avail_frames = (max - got) / a->channels;
        u32 nframes = per < avail_frames ? per : avail_frames;
        u32 i = 0;
#if BINK_USE_NEON
        float32x4_t v32768 = vdupq_n_f32(32768.0f);
        if (a->channels == 1u) {
            const float *c0 = a->coef[0];
            for (; i + 4u <= nframes; i += 4u) {
                int16x4_t s0 = vqmovn_s32(vcvtnq_s32_f32(vmulq_f32(vld1q_f32(c0 + i), v32768)));
                vst1_s16(out + got, s0);
                got += 4u;
            }
        } else {
            const float *c0 = a->coef[0], *c1 = a->coef[1];
            for (; i + 4u <= nframes; i += 4u) {
                int16x4x2_t pair = {{
                    vqmovn_s32(vcvtnq_s32_f32(vmulq_f32(vld1q_f32(c0 + i), v32768))),
                    vqmovn_s32(vcvtnq_s32_f32(vmulq_f32(vld1q_f32(c1 + i), v32768))),
                }};
                vst2_s16(out + got, pair);
                got += 8u;
            }
        }
#endif
        for (; i < nframes; i++)
            for (u32 ch = 0; ch < a->channels; ch++)
                out[got++] = to_s16(a->coef[ch][i]);
        if (b.pos > b.end)
            break;
        b.pos = (b.pos + 31u) & ~31u;
    }
    return got;
}
