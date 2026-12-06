#pragma once
#ifndef VPD_COMMON_H
#define VPD_COMMON_H

// Shared building blocks for the ports of VeePedalDude's CompletedFX effects
// (https://github.com/VeePedalDude/CompletedFX, MIT): the small DSP modules the sketches all define
// (conditioner, soft gate, biquads, ramps, limiter, saturation). Ported as-is; each sketch's TWEAK
// ZONE constants stay in its own module.
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../base_effect_module.h"

namespace bkshepherd {
namespace vpd {

constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr float kHalfPi = 0.5f * kPi;

inline void Fonepole(float &v, float target, float coef) { v += (target - v) * coef; }
// Fonepole that also arrives: a slow one-pole stops short of its target once (target - v) * coef is
// below half a float step (e.g. ~1e-3 short at 1.0 with a 400 ms glide), so the last stretch moves
// by at least min_step per call and then lands on the target exactly.
inline void GlideTo(float &v, float target, float coef, float min_step) {
    const float d = target - v;
    float step = d * coef;
    if (fabsf(step) < min_step) step = fabsf(d) <= min_step ? d : (d > 0.0f ? min_step : -min_step);
    v += step;
}
inline float CoefFromMs(float ms, float rate) { return fminf(1.0f, 1.0f / (ms * 0.001f * rate)); }
inline float OnePoleCoef(float hz, float sr) { return 1.0f - expf(-kTwoPi * hz / sr); }
inline float DbToGain(float db) { return powf(10.0f, db / 20.0f); }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline float Clamp(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
// linear congruential random in 0..1 (Jetstream's SweepLfo)
inline float LcgRand(uint32_t &seed) {
    seed = seed * 1664525u + 1013904223u;
    return (float)(seed >> 8) * (1.0f / 16777216.0f);
}
// xorshift random in 0..1 (the other sketches)
inline float XorRand(uint32_t &r) {
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    return (float)(r & 0xFFFFFFu) / 16777216.0f;
}

// control value, ramped per sample; To() is called once per control step with the step count, so the
// block and per-sample paths stay identical whatever the call size
struct Ramp {
    float v = 0.0f, step = 0.0f;
    void To(float target, int n) { step = (target - v) / (float)n; }
    void Jump(float target) {
        v = target;
        step = 0.0f;
    }
    float Next() {
        v += step;
        return v;
    }
};

// 12 dB/oct Butterworth low cut (high = true) or high cut, transposed direct form II
struct Pass2 {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f, z1 = 0.0f, z2 = 0.0f;
    void Init(bool high, float hz, float sr) {
        const float w0 = kTwoPi * hz / sr, c = cosf(w0), al = sinf(w0) * 0.70710678f, na0 = 1.0f + al;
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

// RBJ shelf (CemeteryDelay's wet tone)
struct ShelfEq {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f, z1 = 0.0f, z2 = 0.0f;
    void Shelf(bool high, float hz, float db, float sr) {
        const float A = powf(10.0f, db / 40.0f), w0 = kTwoPi * hz / sr;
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
    float Process(float x) {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void Reset() { z1 = z2 = 0.0f; }
};

// 3-coefficient contour shelf (MobiusPhaser): in and out versions are exact inverses
struct Shelf {
    float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    void Init(float hz, float p, float q, float sr) {
        const float k = 1.0f / tanf(kPi * hz / sr);
        b0 = (k + p) / (k + q);
        b1 = (p - k) / (k + q);
        a1 = (q - k) / (k + q);
    }
    float Process(float x) {
        const float y = b0 * x + b1 * x1 - a1 * y1;
        x1 = x;
        y1 = y;
        return y;
    }
    void Reset() { x1 = y1 = 0.0f; }
};

// 0 / output conditioning: optional boost, then ultra-low and ultra-high roll-off
struct Conditioner {
    Pass2 low_cut, high_cut;
    float gain = 1.0f;
    void Init(float boost_db, float low_hz, float high_hz, float sr) {
        gain = DbToGain(boost_db);
        low_cut.Init(true, low_hz, sr);
        high_cut.Init(false, high_hz, sr);
    }
    float Process(float x) { return high_cut.Process(low_cut.Process(x * gain)); }
    void Reset() {
        low_cut.Reset();
        high_cut.Reset();
    }
};

// 0 Soft gate: downward expander; opens on the first loud sample, never a hard mute
struct SoftGate {
    float env = 0.0f, gain = 1.0f, target = 1.0f, env_att = 0.02f, env_rel = 0.001f, open_c = 0.2f, close_c = 0.0001f;
    float open_level = 0.001f;
    float threshold_db = -65.0f, ratio = 2.0f, range_db = 18.0f;
    void Init(float threshold_db_, float ratio_, float range_db_, float detect_ms, float open_ms, float close_ms, float sr) {
        threshold_db = threshold_db_;
        ratio = ratio_;
        range_db = range_db_;
        env_att = 1.0f - expf(-1.0f / (0.001f * sr));
        env_rel = 1.0f - expf(-1.0f / (detect_ms * 0.001f * sr));
        open_c = 1.0f - expf(-1.0f / (open_ms * 0.001f * sr));
        close_c = 1.0f - expf(-1.0f / (close_ms * 0.001f * sr));
        open_level = DbToGain(threshold_db);
    }
    void Update() { // once per control step: level -> gain target
        const float under = threshold_db - 20.0f * log10f(env + 1e-9f);
        target = DbToGain(under > 0.0f ? -fminf(range_db, under * (ratio - 1.0f)) : 0.0f);
    }
    float Process(float x) {
        const float ax = fabsf(x);
        env += (ax > env ? env_att : env_rel) * (ax - env);
        if (env > open_level) target = 1.0f;
        gain += (target > gain ? open_c : close_c) * (target - gain);
        return x * gain;
    }
    void Reset() {
        env = 0.0f;
        gain = 1.0f;
        target = 1.0f;
    }
};

// smooth knee saturation, clean at g = 0 (low aliasing)
constexpr float kSatScale = 0.471f;
constexpr float kSatFlat = 8.0f / 15.0f / kSatScale;
inline float Saturate(float x, float g, float inv_g) {
    const float u = kSatScale * g * x;
    if (u > 1.0f) return kSatFlat * inv_g;
    if (u < -1.0f) return -kSatFlat * inv_g;
    const float u2 = u * u;
    return x * (1.0f - u2 * (2.0f / 3.0f) + u2 * u2 * 0.2f);
}

// rounds off above the ceiling, never clips (Jetstream's loop bound)
inline float SoftBound(float x, float ceiling) {
    const float a = fabsf(x);
    if (a <= ceiling) return x;
    const float r = 1.0f - ceiling;
    return copysignf(ceiling + r * tanhf((a - ceiling) / r), x);
}

// output limiter: gain riding with a short lookahead, no waveshaping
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
        att = 1.0f - expf(-5.0f / (float)delay);
    }
    float Process(float x) {
        look[w] = x;
        const float delayed = look[(w - delay) & 63];
        w = (w + 1) & 63;
        const float ax = fabsf(x);
        env = ax > env ? ax : env + rel * (ax - env);
        const float target = env > ceiling ? ceiling / env : 1.0f;
        gain += (target < gain ? att : rel) * (target - gain);
        return fmaxf(-1.0f, fminf(1.0f, delayed * gain));
    }
    void Reset() {
        for (float &v : look) v = 0.0f;
        w = 0;
        env = 0.0f;
        gain = 1.0f;
    }
};

// Momentary Freeze on the left (alternate) footswitch: Freeze on while the button is held, back to
// its previous state on release. saved holds the state to restore.
inline void FreezePressed(BaseEffectModule &fx, int freeze_param, bool &saved) {
    saved = fx.GetParameterAsBool(freeze_param);
    fx.SetParameterAsBool(freeze_param, true);
}
inline void FreezeReleased(BaseEffectModule &fx, int freeze_param, bool &saved) {
    fx.SetParameterAsBool(freeze_param, saved);
}

// Square-wave blink at a beat rate, for the left LED (led_id 1) of an effect with a time parameter
// (a delay): SetBeat() with the beat period in seconds, Step() once per sample, Value() high for the
// first half of each beat (same convention as the old delay modules' tempo LED).
struct TempoBlink {
    float phase = 0.0f, inc = 0.0f;
    void SetBeat(float seconds, float sr) { inc = seconds > 1e-6f ? 1.0f / (seconds * sr) : 0.0f; }
    void Step() {
        phase += inc;
        if (phase >= 1.0f) phase -= floorf(phase);
    }
    float Value() const { return (inc == 0.0f || phase < 0.5f) ? 1.0f : 0.0f; }
};

// The left LED of a modulation effect: its brightness follows the modulation, pos 0..1 (where the
// sweep is), between 20% and full, as Phaser and Multi Phaser do. base: the framework's on/off level.
inline float SweepLed(float base, float pos) { return base * (0.2f + 0.8f * Clamp(pos, 0.0f, 1.0f)); }

// Inverse of the Exp parameter mapping (param 0..1 -> Hz): the param value for a frequency in Hz.
inline float RateParamFromHz(float hz, float min_hz, float max_hz) {
    return Clamp(logf(hz / min_hz) / logf(max_hz / min_hz), 0.0f, 1.0f);
}

} // namespace vpd
} // namespace bkshepherd
#endif
