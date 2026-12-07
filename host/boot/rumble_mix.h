// Multi-channel HD Rumble 2.0 mixer (Switch libnx hid + desktop SDL):
// 6 slots (4 prioritized one-shots + 2 continuous with 80 ms TTL), ADSR envelope,
// soft L/R mixing 1 - prod(1 - a), stereo panning, dominant-slot LRA frequency selection,
// strict anti-IPC throttling (0 calls when idle, <= 60 Hz Switch / <= 45 Hz SDL), safe emergency stop.
#pragma once
#include "runtime/abi.h"
#include "runtime/game/rumble.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RUMBLE_MIX_ONESHOT 4
#define RUMBLE_MIX_CONT 2
#define RUMBLE_MIX_SLOTS (RUMBLE_MIX_ONESHOT + RUMBLE_MIX_CONT)

#define RUMBLE_MIX_CONT_TTL_MS 80u
#define RUMBLE_MIX_NX_INTERVAL_NS 16000000ull   // <= 60 Hz on Switch
#define RUMBLE_MIX_SDL_INTERVAL_NS 22000000ull  // <= ~45 Hz on desktop SDL
#define RUMBLE_MIX_SDL_HOLD_MS 80u              // SDL_GameControllerRumble timeout

typedef struct {
    float amp_low, freq_low;
    float amp_high, freq_high;
} rumble_motor_out;

typedef struct {
    rumble_motor_out left;
    rumble_motor_out right;
    int active;  // 1 if any motor is non-zero
} rumble_mix_out;

typedef int (*rumble_mix_sdl_fn)(u16 low, u16 high, u32 ms, void *ctx);
typedef int (*rumble_mix_lra_fn)(const rumble_mix_out *out, void *ctx);

void rumble_mix_reset(void);
void rumble_mix_set_sdl_sink(rumble_mix_sdl_fn fn, void *ctx);
void rumble_mix_set_lra_sink(rumble_mix_lra_fn fn, void *ctx);

// Strength 0..150% (step 10%, 0 = off, default 100%)
void rumble_mix_set_strength(int percent);
int rumble_mix_strength(void);
void rumble_mix_set_enabled(int on);
int rumble_mix_enabled(void);

// Thread-safe event submission
void rumble_mix_push(const snx_rumble_ev *ev);
void rumble_mix_push_legacy(u16 low, u16 high, u32 ms);
void rumble_mix_ui_tick(int strong);  // 0 = Quick Menu nav, 1 = toggle / slider step

// Main-thread tick (from input_tick)
void rumble_mix_tick(u64 now_ns);

void rumble_mix_stop_all(int keep_ui);
void rumble_mix_emergency_stop(void);

// Pure helpers (unit-tested)
float rumble_mix_envelope(u64 elapsed_ms, u16 attack_ms, u16 hold_ms, u16 decay_ms);
int rumble_mix_priority(u8 kind);
void rumble_mix_collapse_mono(const rumble_mix_out *stereo, rumble_motor_out *mono);
void rumble_mix_to_sdl(const rumble_mix_out *stereo, u16 *low_out, u16 *high_out);

#ifdef __cplusplus
}
#endif
