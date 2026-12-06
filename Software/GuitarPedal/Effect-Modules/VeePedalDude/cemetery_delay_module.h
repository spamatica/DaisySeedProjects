#pragma once
#ifndef CEMETERY_DELAY_MODULE_H
#define CEMETERY_DELAY_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <cstdint>
#include <cstring>
#include <cmath>
#include <stdint.h>
#ifdef __cplusplus

/** @file cemetery_delay_module.h */

namespace bkshepherd {

// DSP building blocks of CemeteryDelayModule, ported from CemeteryDelay by VeePedalDude
// (https://github.com/VeePedalDude/CompletedFX, MIT): a main delay with whole-sample reads and the
// cemetery IR's 24 strongest echoes as "Busy" taps, plus a grain delay with pitch modes, and the
// Ouija board that lets the playing lift individual taps and lean the grains.
namespace cemetery {

constexpr float kPi = 3.14159265358979f;

// one-pole smoother (same semantics as DaisySP's fonepole)
inline void Fonepole(float &v, float target, float coef) { v += (target - v) * coef; }
inline float CoefFromMs(float ms, float rate) { return 1.0f / (ms * 0.001f * rate); }
inline float DbToGain(float db) { return powf(10.0f, db * 0.05f); }
// xorshift random number in 0..1
inline float XorRand(uint32_t &r) {
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    return (float)(r & 0xFFFFFFu) / 16777216.0f;
}

// Circular buffer on a fixed memory block. Delay 0 = the newest sample.
struct Ring {
    float *buf = nullptr;
    int mask = 0, w = 0;
    void Init(float *mem, int len) {
        buf = mem;
        mask = len - 1;
        w = 0;
        memset(buf, 0, sizeof(float) * len);
    }
    void Write(float x) {
        buf[w] = x;
        w = (w + 1) & mask;
    }
    float At(int d) const { return buf[(w - 1 - d) & mask]; }
    float Read(float d) const { // linear interpolation (grains only)
        const int i = (int)d;
        const float f = d - (float)i;
        const float a = At(i), b = At(i + 1);
        return a + f * (b - a);
    }
};

// RBJ shelf or Butterworth pass biquad, transposed direct form II.
struct ShelfEq {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f, z1 = 0.0f, z2 = 0.0f;
    void Shelf(bool high, float hz, float db, float sr) {
        const float A = powf(10.0f, db / 40.0f), w0 = 2.0f * kPi * hz / sr;
        const float c = cosf(w0), al = sinf(w0) * 0.70710678f, sa = 2.0f * sqrtf(A) * al;
        float nb0, nb1, nb2, na0, na1, na2;
        if (high) {
            nb0 = A * ((A + 1.0f) + (A - 1.0f) * c + sa);
            nb1 = -2.0f * A * ((A - 1.0f) + (A + 1.0f) * c);
            nb2 = A * ((A + 1.0f) + (A - 1.0f) * c - sa);
            na0 = (A + 1.0f) - (A - 1.0f) * c + sa;
            na1 = 2.0f * ((A - 1.0f) - (A + 1.0f) * c);
            na2 = (A + 1.0f) - (A - 1.0f) * c - sa;
        } else {
            nb0 = A * ((A + 1.0f) - (A - 1.0f) * c + sa);
            nb1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * c);
            nb2 = A * ((A + 1.0f) - (A - 1.0f) * c - sa);
            na0 = (A + 1.0f) + (A - 1.0f) * c + sa;
            na1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * c);
            na2 = (A + 1.0f) + (A - 1.0f) * c - sa;
        }
        b0 = nb0 / na0;
        b1 = nb1 / na0;
        b2 = nb2 / na0;
        a1 = na1 / na0;
        a2 = na2 / na0;
    }
    // RBJ 2nd-order Butterworth low cut (high = true) or high cut (high = false)
    void Pass(bool high, float hz, float sr) {
        const float w0 = 2.0f * kPi * hz / sr, c = cosf(w0), al = sinf(w0) * 0.70710678f, na0 = 1.0f + al;
        const float k = high ? (1.0f + c) * 0.5f : (1.0f - c) * 0.5f;
        b0 = k / na0;
        b1 = (high ? -2.0f * k : 2.0f * k) / na0;
        b2 = k / na0;
        a1 = -2.0f * c / na0;
        a2 = (1.0f - al) / na0;
    }
    float Process(float x) {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void Reset() { z1 = z2 = 0.0f; }
};

// 0 / 5 Conditioning: boost, then ultra-low and ultra-high roll-off
struct Conditioner {
    ShelfEq low_cut, high_cut;
    float gain = 1.0f;
    void Init(float boost_db, float low_hz, float high_hz, float sr) {
        gain = DbToGain(boost_db);
        low_cut.Pass(true, low_hz, sr);
        high_cut.Pass(false, high_hz, sr);
    }
    float Process(float x) { return high_cut.Process(low_cut.Process(x * gain)); }
    void Reset() {
        low_cut.Reset();
        high_cut.Reset();
    }
};

// 0 Soft gate: downward expander, so pick and amp hiss don't pile up in long repeats. Never a hard mute.
struct SoftGate {
    float env = 0.0f, gain = 1.0f, target = 1.0f, env_att = 0.02f, env_rel = 0.001f, open_c = 0.02f, close_c = 0.0001f;
    float open_level = 0.001f;
    float gate_threshold_db = -60.0f, gate_ratio = 2.0f, gate_range_db = 18.0f;
    void Init(float threshold_db, float ratio, float range_db, float detect_ms, float open_ms, float close_ms, float sr) {
        gate_threshold_db = threshold_db;
        gate_ratio = ratio;
        gate_range_db = range_db;
        env_att = 1.0f - expf(-1.0f / (0.001f * sr));
        env_rel = 1.0f - expf(-1.0f / (detect_ms * 0.001f * sr));
        open_c = 1.0f - expf(-1.0f / (open_ms * 0.001f * sr));
        close_c = 1.0f - expf(-1.0f / (close_ms * 0.001f * sr));
        open_level = DbToGain(threshold_db);
    }
    void Update() { // once per control step: level -> gain target
        const float level_db = 20.0f * log10f(env + 1e-9f);
        const float under = gate_threshold_db - level_db;
        const float cut_db = under > 0.0f ? fminf(gate_range_db, under * (gate_ratio - 1.0f)) : 0.0f;
        target = DbToGain(-cut_db);
    }
    float Process(float x) {
        const float ax = fabsf(x);
        env += (ax > env ? env_att : env_rel) * (ax - env);
        if (env > open_level) target = 1.0f; // open on the first loud sample, not next control step
        gain += (target > gain ? open_c : close_c) * (target - gain);
        return x * gain;
    }
    void Reset() {
        env = 0.0f;
        gain = 1.0f;
        target = 1.0f;
    }
};

// The IR's 24 strongest early echoes, loudest first: {where in the repeat cycle (0..1 = 0..Time), level}.
// (Their times in the IR, 27..595 ms, are stretched or squeezed to the delay time.)
struct BusyTap {
    float at;
    float level;
};
constexpr int kMaxBusy = 24;
constexpr BusyTap kBusy[kMaxBusy] = {
    {0.5512f, -1.000f}, {0.5042f, -0.992f}, {0.4017f, +0.937f}, {0.3374f, +0.907f}, {0.0451f, -0.880f}, {0.1094f, -0.859f},
    {0.0921f, -0.858f}, {0.4486f, +0.843f}, {0.1563f, -0.838f}, {0.3844f, +0.836f}, {0.6155f, -0.791f}, {0.5685f, -0.711f},
    {0.5981f, +0.624f}, {0.4084f, +0.615f}, {0.6336f, -0.565f}, {0.2033f, +0.548f}, {0.4313f, -0.546f}, {0.1390f, +0.540f},
    {0.1736f, +0.540f}, {0.5283f, -0.537f}, {0.2206f, +0.527f}, {0.9357f, +0.524f}, {0.5926f, -0.521f}, {0.6395f, -0.520f},
};

// 1 Main delay + Busy taps. Reads land on whole samples, so a repeat loses nothing per pass (bold, not
//   smeared). A new Time doesn't slide the read point (that bends pitch and grits): the old and new
//   read points crossfade over the crossfade time, and every Busy tap follows along.
struct MainDelay {
    Ring line;
    int t_now = 4800, t_next = 4800;
    float xf = 0.0f, xf_step = 0.001f;
    bool fading = false;
    int tap_now[kMaxBusy], tap_next[kMaxBusy];
    float tap_gain[kMaxBusy] = {0}, tap_step[kMaxBusy] = {0}; // level x Busy fade-in x Ouija boost; ramps per sample
    int n_taps = 0;                                          // taps with any level (strongest first)
    // once per control step: each tap ramps sample by sample from its gain now to the new one (no zipper)
    void SetGains(const float *target, int n_smp) {
        n_taps = 0;
        for (int k = 0; k < kMaxBusy; k++) {
            tap_step[k] = (target[k] - tap_gain[k]) / (float)n_smp;
            if (target[k] != 0.0f || tap_gain[k] != 0.0f) n_taps = k + 1;
        }
    }

    void Init(float *mem, int len, float xfade_ms, float sr) {
        line.Init(mem, len);
        xf_step = 1.0f / (xfade_ms * 0.001f * sr);
        SetTaps(t_now, tap_now);
        SetTaps(t_now, tap_next);
    }
    void SetTaps(int t, int *taps) {
        for (int k = 0; k < kMaxBusy; k++) taps[k] = 1 + (int)(kBusy[k].at * (float)t);
    }
    // once per control step: a new delay time starts a crossfade (one at a time; the next waits for this one)
    void SetTime(int t) {
        if (fading || t == t_now) return;
        t_next = t;
        SetTaps(t_next, tap_next);
        xf = 0.0f;
        fading = true;
    }
    // reads (before this sample is written): main repeat and the Busy echoes
    void Read(float &repeat, float &busy) {
        for (int k = 0; k < n_taps; k++) tap_gain[k] += tap_step[k];
        float r = line.At(t_now - 1), b = 0.0f;
        for (int k = 0; k < n_taps; k++) b += tap_gain[k] * line.At(tap_now[k] - 1);
        if (fading) {
            float r2 = line.At(t_next - 1), b2 = 0.0f;
            for (int k = 0; k < n_taps; k++) b2 += tap_gain[k] * line.At(tap_next[k] - 1);
            const float c = xf * xf * (3.0f - 2.0f * xf); // S-curve crossfade: no corners, no click
            r += c * (r2 - r);
            b += c * (b2 - b);
            xf += xf_step;
            if (xf >= 1.0f) {
                fading = false;
                t_now = t_next;
                for (int k = 0; k < kMaxBusy; k++) tap_now[k] = tap_next[k];
            }
        }
        repeat = r;
        busy = b;
    }
    void Write(float x) { line.Write(x); }
    void Reset() { // the taps' gains and any crossfade in progress
        for (int k = 0; k < kMaxBusy; k++) {
            tap_gain[k] = 0.0f;
            tap_step[k] = 0.0f;
        }
        n_taps = 0;
        fading = false;
        xf = 0.0f;
        line.w = 0; // writing restarts at 0, behind the chunked clear (which runs ahead of it)
    }
};

// Grain pitch modes. Two ratios per mode: grains alternate between them.
constexpr int kPitchModes = 6;
constexpr float kPitchRatio[kPitchModes][2] = {
    {1.0f, 1.0f},       // Smear (unison; detuned toward Smear CW)
    {2.0f, 2.0f},       // Octave up
    {1.4983f, 1.4983f}, // Fifth up
    {0.5f, 0.5f},       // Octave down
    {2.0f, 0.5f},       // Octaves up + down
    {-1.0f, -1.0f},     // Reverse
};

// 2 Grain delay: grains read the grain buffer around the grain delay time, each with a Hann window.
//   Smear 0: two grains at a time, evenly spaced, all at the same time and pitch: the windows add to
//   exactly 1, so it's a clean delay. Smear 1: more grains, random times and spacing: a cloud.
struct Grain {
    bool on = false;
    float d = 0.0f, rate = 1.0f, pos = 0.0f, len = 1.0f;
};
struct GrainDelay {
    static constexpr int kVoices = 8;
    Ring ring;
    Grain g[kVoices];
    ShelfEq lowpass;
    float sr = 48000.0f, timer = 0.0f, lean = 0.0f;
    uint32_t rng = 22222u;
    int flip = 0;
    float grain_ms = 120.0f, overlap_max = 4.0f, spread_ms = 300.0f, jitter = 0.6f, detune_cents = 8.0f, ouija_grain_lean = 0.5f;
    int len_max = 131072;
    void Init(float *mem, int len, float lowpass_hz, float sr_) {
        sr = sr_;
        len_max = len;
        ring.Init(mem, len);
        lowpass.Pass(false, lowpass_hz, sr);
    }
    float Rand() { return XorRand(rng); }
    void Spawn(int mode, float t_grain, float smear, float len) {
        int v = -1;
        for (int k = 0; k < kVoices; k++)
            if (!g[k].on) {
                v = k;
                break;
            }
        if (v < 0) return;
        float rate = kPitchRatio[mode][flip];
        flip ^= 1;
        if (mode == 0) rate *= powf(2.0f, (2.0f * Rand() - 1.0f) * smear * detune_cents / 1200.0f);
        if (lean != 0.0f && Rand() < fabsf(lean) * ouija_grain_lean) { // Ouija: YES turns grains forward, NO backward
            if (lean > 0.0f) rate = fabsf(rate);
            else rate = -fminf(fabsf(rate), 1.0f); // reversed grains at most real speed (buffer room)
        }
        // the grain is centred on the grain delay time, scattered by Smear; it must never pass the write
        // head (faster grains) or fall off the end of the buffer (slower and reversed grains)
        float d0 = t_grain + (Rand() - 0.5f) * smear * spread_ms * 0.001f * sr;
        d0 = fmaxf(d0, 4.0f + fmaxf(0.0f, (rate - 1.0f) * len));
        const float d_end = d0 + fmaxf(0.0f, (1.0f - rate) * len), d_max = (float)(len_max - 8);
        if (d_end > d_max) d0 -= d_end - d_max;
        g[v].on = true;
        g[v].d = d0;
        g[v].rate = rate;
        g[v].pos = 0.0f;
        g[v].len = len;
    }
    // reads only (call Write afterwards with this sample's input)
    float Process(int mode, float t_grain, float smear) {
        const float len = grain_ms * 0.001f * sr;
        const float overlap = 2.0f + (overlap_max - 2.0f) * smear;
        timer -= 1.0f;
        if (timer <= 0.0f) {
            timer += len / overlap * (1.0f + smear * jitter * (Rand() - 0.5f));
            Spawn(mode, t_grain, smear, len);
        }
        float y = 0.0f;
        for (int k = 0; k < kVoices; k++) {
            Grain &gr = g[k];
            if (!gr.on) continue;
            const float s = sinf(kPi * gr.pos / gr.len);
            y += s * s * ring.Read(gr.d); // Hann window: 0 at both ends
            gr.d += 1.0f - gr.rate;
            gr.pos += 1.0f;
            if (gr.pos >= gr.len) gr.on = false;
        }
        return lowpass.Process(y * (2.0f / overlap)); // Hann windows at overlap N add to N/2
    }
    void Write(float x) { ring.Write(x); }
    void Reset() {
        for (int k = 0; k < kVoices; k++) g[k].on = false;
        timer = 0.0f;
        lowpass.Reset();
        ring.w = 0; // writing restarts at 0, behind the chunked clear
    }
};

// 3 Wet tone: the cemetery's colour on the echoes (low shelf + high shelf)
struct WetTone {
    ShelfEq low, high;
    void Init(float low_hz, float low_db, float high_hz, float high_db, float sr) {
        low.Shelf(false, low_hz, low_db, sr);
        high.Shelf(true, high_hz, high_db, sr);
    }
    float Process(float x) { return high.Process(low.Process(x)); }
    void Reset() {
        low.Reset();
        high.Reset();
    }
};

// 6 Output limiter: smooth gain riding, no waveshaping.
struct OutputLimiter {
    float look[64] = {0};
    int w = 0, delay = 48;
    float ceiling = 1.0f, env = 0.0f, gain = 1.0f, rel = 0.0001f, att = 0.1f;
    void Init(float limit_dbfs, float release_ms, float lookahead_ms, float sr) {
        ceiling = DbToGain(limit_dbfs);
        delay = (int)(lookahead_ms * 0.001f * sr);
        if (delay > 63) delay = 63;
        if (delay < 1) delay = 1;
        rel = 1.0f - expf(-1.0f / (release_ms * 0.001f * sr));
        att = 1.0f - expf(-5.0f / (float)delay); // gain is ~99% down by the time the peak leaves the delay
    }
    float Process(float x) {
        look[w] = x;
        const float delayed = look[(w - delay) & 63];
        w = (w + 1) & 63;
        const float ax = fabsf(x);
        env = ax > env ? ax : env + rel * (ax - env);
        const float target = env > ceiling ? ceiling / env : 1.0f;
        gain += (target < gain ? att : rel) * (target - gain); // fast down, slow up
        return fmaxf(-1.0f, fminf(1.0f, delayed * gain));      // last-resort clamp (codec limit)
    }
    void Reset() {
        for (float &v : look) v = 0.0f;
        w = 0;
        env = 0.0f;
        gain = 1.0f;
    }
};

// 8 Loop protection: low cut, high cut, gain-riding limiter on a feedback path.
//   hold: 0 = normal, 1 = Freeze (filters and limiter step aside so the loop repeats exactly); glides between.
struct LoopGuard {
    ShelfEq low_cut, high_cut;
    float ceiling = 0.5f, env = 0.0f, gain = 1.0f, rel = 0.0001f, att = 0.02f;
    void Init(float low_hz, float high_hz, float ceiling_db, float release_ms, float sr) {
        low_cut.Pass(true, low_hz, sr);
        high_cut.Pass(false, high_hz, sr);
        ceiling = DbToGain(ceiling_db);
        rel = 1.0f - expf(-1.0f / (release_ms * 0.001f * sr));
        att = 1.0f - expf(-1.0f / (0.001f * sr)); // 1 ms down
    }
    float Process(float x, float hold) {
        float y = high_cut.Process(low_cut.Process(x));
        const float ay = fabsf(y);
        env = ay > env ? ay : env + rel * (ay - env);
        const float target = env > ceiling ? ceiling / env : 1.0f;
        gain += (target < gain ? att : rel) * (target - gain);
        y *= gain;
        return y + hold * (x - y);
    }
    void Reset() {
        low_cut.Reset();
        high_cut.Reset();
        env = 0.0f;
        gain = 1.0f;
    }
};

// 9 Ouija board: the guitar pushes a planchette over the board; each letter it touches makes its two
//   Busy echoes louder for a while; YES/NO lean the grains. Board is 0..1 both ways (y = 1 at the top).
constexpr int kOuijaChars = 28; // 0..25 = A..Z, 26 = YES, 27 = NO
struct Ouija {
    float cx[kOuijaChars], cy[kOuijaChars];
    float lp = 0.0f, env_lo = 0.0f, env_hi = 0.0f, split = 0.1f, env_c = 0.001f; // listening (every sample)
    float px = 0.5f, py = 0.3f, vx = 0.0f, vy = 0.0f, wx = 0.5f, wy = 0.4f;        // planchette + idle target
    float letter[26] = {0}, boost[kMaxBusy] = {0}, lean = 0.0f;
    float dt = 0.0003f, k_pull = 6.0f, k_fric = 3.0f, fade_c = 0.999f, lean_c = 0.999f;
    int on_char = -1, wander = 0;
    uint32_t rng = 777u;
    // tunables
    float tap_boost = 0.6f, fade_ms = 3000.0f, pull_hz = 0.4f, friction = 0.6f, hit_size = 0.045f;
    float bright_split_hz = 1200.0f, bright_min = 0.28f, bright_max = 0.58f;
    float level_min_db = -48.0f, level_max_db = -18.0f, grain_lean = 0.5f, lean_fade_ms = 4000.0f;

    void Init(float ctrl_step, float sr) {
        for (int k = 0; k < 13; k++) { // A..M top arc, N..Z lower arc
            const float x = 0.1f + 0.8f * (float)k / 12.0f, arc = 0.1f * sinf(kPi * x);
            cx[k] = x;
            cy[k] = 0.62f + arc;
            cx[k + 13] = x;
            cy[k + 13] = 0.40f + arc;
        }
        cx[26] = 0.1f;
        cy[26] = 0.93f;
        cx[27] = 0.9f;
        cy[27] = 0.93f;
        split = 1.0f - expf(-2.0f * kPi * bright_split_hz / sr);
        env_c = 1.0f - expf(-1.0f / (0.05f * sr)); // 50 ms level followers
        dt = (float)ctrl_step / sr;
        const float w = 2.0f * kPi * pull_hz;
        k_pull = w * w;
        k_fric = 2.0f * friction * w;
        fade_c = expf(-dt / (fade_ms * 0.001f));
        lean_c = expf(-dt / (lean_fade_ms * 0.001f));
    }
    float Rand() { return XorRand(rng); }
    // every sample while on: a dark and a bright level follower
    void Listen(float x) {
        lp += split * (x - lp);
        env_lo += env_c * (fabsf(lp) - env_lo);
        env_hi += env_c * (fabsf(x - lp) - env_hi);
    }
    // every ctrl_step samples. Off: everything fades back to nothing.
    void Step(bool on) {
        if (on) {
            // where the playing pushes: brightness -> x, level -> y. Quiet: drift toward a slowly wandering spot
            const float level = env_lo + env_hi;
            const float level_db = 20.0f * log10f(level + 1e-9f);
            float tx, ty, pull = k_pull;
            if (level_db > level_min_db) {
                tx = (env_hi / (level + 1e-9f) - bright_min) / (bright_max - bright_min);
                ty = (level_db - level_min_db) / (level_max_db - level_min_db);
            } else {
                if (--wander <= 0) {
                    wander = (int)((1.5f + 2.0f * Rand()) / dt);
                    wx = 0.1f + 0.8f * Rand();
                    wy = 0.35f + 0.4f * Rand();
                }
                tx = wx;
                ty = wy;
                pull = k_pull * 0.15f; // nobody's pushing... it moves anyway
            }
            tx = fminf(1.0f, fmaxf(0.0f, tx));
            ty = fminf(1.0f, fmaxf(0.0f, ty));
            vx += ((tx - px) * pull - vx * k_fric) * dt;
            vy += ((ty - py) * pull - vy * k_fric) * dt;
            px = fminf(1.0f, fmaxf(0.0f, px + vx * dt));
            py = fminf(1.0f, fmaxf(0.0f, py + vy * dt));
            int hit = -1;
            float best = hit_size * hit_size; // which character is under the planchette
            for (int k = 0; k < kOuijaChars; k++) {
                const float dx = px - cx[k], dy = py - cy[k], d2 = dx * dx + dy * dy;
                if (d2 < best) {
                    best = d2;
                    hit = k;
                }
            }
            if (hit >= 0 && hit < 26) {                                                     // a letter
                if (hit != on_char) letter[hit] = fmaxf(letter[hit], 0.6f);                  // just arrived: a touch
                letter[hit] = fminf(1.0f, letter[hit] + dt * 0.5f);                         // staying: it grows
            }
            if (hit == 26) lean += (1.0f - lean) * 0.01f; // YES
            if (hit == 27) lean += (-1.0f - lean) * 0.01f; // NO
            on_char = hit;
        }
        lean *= lean_c;
        if (fabsf(lean) < 1e-4f) lean = 0.0f;
        for (int k = 0; k < kMaxBusy; k++) boost[k] = 0.0f;
        for (int k = 0; k < 26; k++) { // each letter owns two Busy echoes
            letter[k] *= fade_c;
            if (letter[k] < 1e-4f) {
                letter[k] = 0.0f;
                continue;
            }
            boost[k % kMaxBusy] += letter[k];
            boost[(k * 7 + 3) % kMaxBusy] += letter[k];
        }
        for (int k = 0; k < kMaxBusy; k++) boost[k] = fminf(1.0f, boost[k]);
    }
    void Reset() {
        for (int k = 0; k < 26; k++) letter[k] = 0.0f;
        for (int k = 0; k < kMaxBusy; k++) boost[k] = 0.0f;
        lean = 0.0f;
        px = 0.5f;
        py = 0.3f;
        vx = vy = 0.0f;
        lp = env_lo = env_hi = 0.0f;
        on_char = -1;
    }
};

// Routing as mix weights, so a change glides instead of jumping:
//   main loop  <- main repeat x mr + grain echo x mg
//   grain line <- your playing x gs + main repeat x gr + its own echo x gf
struct Route {
    float mr, mg, gs, gr, gf;
};
constexpr int kRoutings = 4;
constexpr Route kRoute[kRoutings] = {
    {1.0f, 0.0f, 1.0f, 0.0f, 1.0f}, // 1 Parallel
    {1.0f, 0.0f, 0.0f, 1.0f, 0.0f}, // 2 Main -> Grain
    {1.0f, 1.0f, 1.0f, 0.0f, 0.0f}, // 3 Grain -> Main
    {0.0f, 1.0f, 0.0f, 1.0f, 0.0f}, // 4 Cross
};

} // namespace cemetery

// Cemetery Delay: CemeteryVerb's echo pattern and grains, turned into a delay (port of CemeteryDelay by
// VeePedalDude, CompletedFX, MIT). Two delays that can feed each other: a bold main delay whose Busy knob
// fills each repeat cycle with the cemetery IR's echoes, and a grain delay with pitch modes. Mono: the two
// input channels are averaged, the result goes to both outputs. Single-instance only (SDRAM buffers).
class CemeteryDelayModule : public BaseEffectModule {
  public:
    enum Param {
        MIX = 0,
        TIME,
        REPEATS,
        BUSY,
        GRAIN_LVL,
        SMEAR,
        GRAIN_ON,
        PITCH,
        ROUTING,
        OUIJA,
        FREEZE,
        INFINITE,
        PARAM_COUNT
    };

    CemeteryDelayModule();
    ~CemeteryDelayModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 10.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // the left footswitch is Freeze (while held)
    void AlternateFootswitchPressed() override;                          // Freeze on while the left button is held
    void AlternateFootswitchReleased() override;                         // Freeze back to its previous state
    float GetBrightnessForLED(int led_id) const override;                // the left LED blinks at the Time tempo

    static constexpr int kCtrlStep = 16;     // samples between control updates
    static constexpr int kMainLen = 131072;  // main delay: 2.73 s at 48 kHz (Time max + crossfade room)
    static constexpr int kGrainLen = 131072; // grain delay source: 2.73 s (grain time + spread + pitch room)
    static constexpr int kClearPerSample = 64;

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep(); // every kCtrlStep samples, so the result does not depend on how samples are divided into calls

    // clearing of the delay lines when the effect is switched on (see SetEnabled)
    bool m_clearing = false;
    int m_clearPos = 0;

    cemetery::Conditioner m_inCond, m_outCond;
    cemetery::SoftGate m_gate;
    cemetery::MainDelay m_main;
    cemetery::GrainDelay m_grain;
    cemetery::WetTone m_wetTone;
    cemetery::OutputLimiter m_limiter;
    cemetery::LoopGuard m_guardMain, m_guardGrain;
    cemetery::Ouija m_ouija;

    // coefficients
    float m_cKnob = 0.01f, m_cBlock = 0.05f, m_cFreeze = 0.001f;
    // control-step targets and smoothed values
    float m_dryT = 1.0f, m_wetT = 1.0f, m_repT = 0.4f, m_grainT = 0.0f, m_tGrain = 0.0f;
    bool m_fz = false, m_inf = false, m_ouijaOn = false, m_grainsOn = false;
    int m_mode = 0;
    cemetery::Route m_rtT{1, 0, 1, 0, 1}, m_rt{1, 0, 1, 0, 1};
    float m_dryG = 1.0f, m_wetG = 1.0f, m_repeats = 0.4f, m_busy = 0.0f, m_grainG = 0.0f, m_smear = 0.5f;
    float m_freezeAmt = 0.0f, m_infAmt = 0.0f, m_inG = 1.0f;
    uint32_t m_ctrl = 0;
    bool m_freezeSaved = false;
    vpd::TempoBlink m_ledBlink;
};
} // namespace bkshepherd
#endif
#endif
