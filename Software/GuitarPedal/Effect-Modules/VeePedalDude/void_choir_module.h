#pragma once
#ifndef VOID_CHOIR_MODULE_H
#define VOID_CHOIR_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <cstdint>
#ifdef __cplusplus

/** @file void_choir_module.h */

namespace bkshepherd {

// Void Choir: port of VoidChoir by VeePedalDude (CompletedFX, MIT) — "the Ancient Void Choir of
// Discarded Gears". A 12-voice stepped-LFO chorus with a grain arpeggiator gated by two PWM LFOs, a
// sub octave, a tight low lane, a feedback swell into self-oscillation, crush and a 6-step rotor
// arpeggiator (Rotor); the left footswitch taps the tempo. Mono. Single-instance only.
class VoidChoirModule : public BaseEffectModule {
  public:
    enum Param {
        BASE = 0,
        DEPTH,
        MIX,
        RATE,
        DRIVE,
        DUTY,
        CRUSH,
        SUB,
        LINK_A,
        LINK_B,
        ROTOR,
        SWELL,
        PARAM_COUNT
    };

    VoidChoirModule();
    ~VoidChoirModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 4.0f; }
    void SetTempo(uint32_t bpm) override; // no Freeze parameter: the left footswitch taps the tempo (Rate)
    float GetBrightnessForLED(int led_id) const override; // the left LED follows the modulation

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    static constexpr int kCtrlStep = 16;
    static constexpr int kVoices = 12;
    static constexpr int kBufSize = 4096; // samples per delay / grain buffer (85 ms at 48 kHz)
    static constexpr int kBufMask = kBufSize - 1;
    static constexpr int kRotorSteps = 6;

    static float Frac(float x) { return x - (float)(int)x; }
    static float Square(float phase, float duty) { return phase < duty ? 1.0f : -1.0f; }
    // stepped triangle, -1..+1, snapped to 'steps' levels each side (the NES bass channel trick)
    static float SteppedTri(float phase, int steps) {
        const int i = (int)(phase * 256.0f) & 0xFF;
        const float t = (float)(i < 128 ? i : 255 - i) * (2.0f / 127.0f) - 1.0f;
        const float q = t * (float)steps;
        return (float)(int)(q + (q >= 0.0f ? 0.5f : -0.5f)) / (float)steps;
    }
    // stepped triangle window, 0..1
    static float SteppedWindow(float phase, int steps) {
        const int i = (int)(phase * 256.0f) & 0xFF;
        const float t = (float)(i < 128 ? i : 255 - i) * (1.0f / 127.0f);
        return (float)(int)(t * (float)steps + 0.5f) / (float)steps;
    }

    // circular buffer with fractional read
    struct Buffer {
        float data[kBufSize] = {0};
        int w = 0;
        void Write(float x) {
            data[w] = x;
            w = (w + 1) & kBufMask;
        }
        float At(float idx) const { // absolute index
            const int i0 = (int)floorf(idx);
            const float f = idx - (float)i0;
            const float a = data[i0 & kBufMask];
            return a + (data[(i0 + 1) & kBufMask] - a) * f;
        }
        float Delayed(float samples) const { return At((float)w - samples); }
        void Clear() {
            for (int i = 0; i < kBufSize; i++) data[i] = 0.0f;
            w = 0;
        }
    };

    // 1 Sub: flip-flop divide-by-two, tracked on the low notes with hysteresis (no chatter)
    struct SubOctave {
        float lp1 = 0.0f, lp2 = 0.0f, env = 0.0f, state = 1.0f, tone = 0.0f;
        float track_c = 0.03f, tone_c = 0.05f, rel_c = 0.001f, hyst = 0.15f;
        bool armed = false;
        void Init(float track_hz, float tone_hz, float hyst_, float sr) {
            track_c = vpd::OnePoleCoef(track_hz, sr);
            tone_c = vpd::OnePoleCoef(tone_hz, sr);
            rel_c = 1.0f - expf(-1.0f / (0.05f * sr));
            hyst = hyst_;
        }
        float Process(float x) {
            lp1 += track_c * (x - lp1);
            lp2 += track_c * (lp1 - lp2);
            const float a = fabsf(lp2);
            env = a > env ? a : env + rel_c * (a - env);
            const float h = hyst * env;
            if (lp2 < -h) armed = true;
            else if (armed && lp2 > h) {
                armed = false;
                state = -state;
            }
            tone += tone_c * (state * env - tone);
            return tone;
        }
        void Reset() {
            lp1 = lp2 = env = tone = 0.0f;
            state = 1.0f;
            armed = false;
        }
    };

    // 2 Feedback: fixed tap off the main buffer, bass and fizz trimmed, soft-bounded
    struct Feedback {
        float low = 0.0f, high = 0.0f, low_c = 0.01f, high_c = 0.5f, tap = 960.0f;
        void Init(float lowcut_hz, float hicut_hz, float tap_ms, float samples_per_ms, float sr) {
            low_c = vpd::OnePoleCoef(lowcut_hz, sr);
            high_c = vpd::OnePoleCoef(hicut_hz, sr);
            tap = tap_ms * samples_per_ms;
        }
        float Process(const Buffer &main, float amount) {
            high += high_c * (main.Delayed(tap) - high);
            low += low_c * (high - low);
            return vpd::Saturate(amount * (high - low), 1.0f, 1.0f);
        }
        void Reset() { low = high = 0.0f; }
    };

    // 3 Low lane: Linkwitz-Riley split (the two halves add back flat); only the highs get choired.
    //   The dry gets the same phase turn, so dry and low lane stay in step when Mix blends them.
    struct LowLane {
        vpd::Pass2 lp1, lp2, hp1, hp2, dry_align;
        void Init(float hz, float sr) {
            lp1.Init(false, hz, sr);
            lp2.Init(false, hz, sr);
            hp1.Init(true, hz, sr);
            hp2.Init(true, hz, sr);
            // flat level, same phase turn as a Linkwitz-Riley split
            const float w0 = vpd::kTwoPi * hz / sr, c = cosf(w0), al = sinf(w0) * 0.70710678f, na0 = 1.0f + al;
            dry_align.b0 = (1.0f - al) / na0;
            dry_align.b1 = -2.0f * c / na0;
            dry_align.b2 = 1.0f;
            dry_align.a1 = dry_align.b1;
            dry_align.a2 = dry_align.b0;
        }
        float Dry(float x) { return dry_align.Process(x); }
        float Low(float x) { return lp2.Process(lp1.Process(x)); }
        float High(float x) { return hp2.Process(hp1.Process(x)); }
        void Reset() {
            lp1.Reset();
            lp2.Reset();
            hp1.Reset();
            hp2.Reset();
            dry_align.Reset();
        }
    };

    // LFO bank: every phase divides down from one master clock
    struct LfoBank {
        float tri = 0.0f, pwm_a = 0.0f, pwm_b = 0.0f, drift = 0.0f, inc = 0.0f;
        float pwm_a_speed = 1.37f, pwm_b_speed = 0.787f, drift_speed = 0.23f;
        void Advance() {
            tri = Frac(tri + inc);
            pwm_a = Frac(pwm_a + inc * pwm_a_speed);
            pwm_b = Frac(pwm_b + inc * pwm_b_speed);
            drift = Frac(drift + inc * drift_speed);
        }
    };

    // Rotor clock: ticks a fixed number of times per drift cycle, runs all the time
    struct Rotor {
        float phase = 0.0f, steps_per_drift = 12.0f;
        int step = 0;
        void Advance(float inc, float drift_speed) {
            phase += inc * drift_speed * steps_per_drift;
            while (phase >= 1.0f) {
                phase -= 1.0f;
                if (++step >= kRotorSteps) step = 0;
            }
        }
    };

    // 4 Grain lane: two overlapping grains under stepped windows. Each grain picks up a new
    //   speed only as it starts (window at zero), so rotor steps land hard but never click.
    struct GrainLane {
        float phase = 0.0f, inc = 0.001f, len = 512.0f, span[2] = {1024.0f, 1024.0f}, lp = 0.0f, lp_c = 0.5f, gate = 0.0f;
        int win_steps = 16;
        void Init(float start_phase, float speed, float grain_ms, float hicut_hz, float samples_per_ms, float sr) {
            phase = start_phase;
            len = grain_ms * samples_per_ms;
            inc = 1.0f / len;
            span[0] = span[1] = speed * len;
            lp_c = vpd::OnePoleCoef(hicut_hz, sr);
        }
        float Process(const Buffer &buf, float speed, float gate_target, float gate_c) {
            phase += inc;
            if (phase >= 1.0f) phase -= 1.0f;
            const float ph0 = phase, ph1 = Frac(phase + 0.5f);
            if (ph0 < inc) span[0] = speed * len;
            if (ph1 < inc) span[1] = speed * len;
            const float w0 = SteppedWindow(ph0, win_steps), w1 = SteppedWindow(ph1, win_steps);
            const float now = (float)buf.w;
            const float s0 = buf.At(now - span[0] - 2.0f + ph0 * span[0]);
            const float s1 = buf.At(now - span[1] - 2.0f - 0.5f * len + ph1 * span[1]);
            lp += lp_c * ((s0 * w0 + s1 * w1) / fmaxf(w0 + w1, 0.0005f) - lp);
            gate += gate_c * (gate_target - gate);
            return lp * (0.5f + 0.5f * gate);
        }
        void Reset() {
            lp = 0.0f;
            gate = 0.0f;
        }
    };

    // 5 Choir: 12 voices, each with its own spread, depth, speed, phase and mod source
    //   (stepped triangle on the main buffer, PWM A or PWM B on the grain-fed PWM buffer)
    struct Choir {
        float off[kVoices], depth[kVoices], speed[kVoices], phase[kVoices], duty_bias[kVoices], pwm[kVoices], delay[kVoices];
        int src[kVoices], steps[kVoices];
        float pwm_c = 0.004f, delay_c = 0.002f, samples_per_ms = 48.0f;
        void Init(float edge_ms, float glide_ms, float spread_ms, float samples_per_ms, float sr) {
            this->samples_per_ms = samples_per_ms;
            uint32_t seed = 0xC0A1BEEF; // fixed seed: same choir every boot
            const float mid = 0.5f * (float)(kVoices - 1);
            for (int v = 0; v < kVoices; v++) {
                float u[4];
                for (int k = 0; k < 4; k++) {
                    seed = seed * 1664525u + 1013904223u;
                    u[k] = (float)((seed >> 8) & 0xFFFF) / 65535.0f;
                }
                src[v] = v % 3;
                off[v] = (((float)v - mid) * spread_ms + (u[0] - 0.5f) * 0.25f) * samples_per_ms;
                depth[v] = 0.70f + 0.55f * u[1];
                speed[v] = 0.82f + 0.40f * u[2];
                phase[v] = u[3];
                const int pick = (int)(u[0] * 3.0f);
                steps[v] = pick == 0 ? 15 : pick == 1 ? 11 : 7;
                duty_bias[v] = (u[2] - 0.5f) * 0.08f;
                pwm[v] = 0.0f;
                delay[v] = 18.0f * samples_per_ms;
            }
            pwm_c = 1.0f - expf(-1.0f / (edge_ms * 0.001f * sr));
            delay_c = 1.0f - expf(-1.0f / (glide_ms * 0.001f * sr));
        }
        float Process(const Buffer &main, const Buffer &pwm_buf, const LfoBank &lfo, float rotor_phase, float base,
                      float depth_s, float duty_a, float duty_b, float link_a, float link_b, float delay_min,
                      float delay_max, float duty_min, float duty_max) {
            float sum = 0.0f;
            for (int v = 0; v < kVoices; v++) {
                float mod;
                if (src[v] == 0) mod = SteppedTri(Frac(lfo.tri * speed[v] + phase[v]), steps[v]);
                else {
                    const bool a = src[v] == 1;
                    const float duty = fminf(duty_max, fmaxf(duty_min, (a ? duty_a : duty_b) + duty_bias[v]));
                    const float free_sq = Square(Frac((a ? lfo.pwm_a : lfo.pwm_b) * speed[v] + phase[v]), duty);
                    const float link_sq = Square(Frac(rotor_phase * speed[v] + phase[v]), duty);
                    pwm[v] += pwm_c * (vpd::Lerp(free_sq, link_sq, a ? link_a : link_b) - pwm[v]);
                    mod = pwm[v];
                }
                const float target = fminf(delay_max, fmaxf(delay_min, base + off[v] + depth_s * depth[v] * mod));
                delay[v] += delay_c * (target - delay[v]);
                sum += (src[v] == 0 ? main : pwm_buf).Delayed(delay[v]);
            }
            return sum * (1.0f / (float)kVoices);
        }
        void Reset() {
            for (int v = 0; v < kVoices; v++) {
                pwm[v] = 0.0f;
                delay[v] = 18.0f * samples_per_ms;
            }
        }
    };

    // 6 Crush: sample hold + bit reduction, centred on zero (silence stays silent)
    struct Crush {
        float held = 0.0f;
        int count = 0;
        float Process(float x, int hold, float step, float amount) {
            if (--count <= 0) {
                count = hold;
                held = floorf(x / step + 0.5f) * step;
            }
            return x + amount * (held - x);
        }
        void Reset() {
            held = 0.0f;
            count = 0;
        }
    };

    // 7 Character: a little odd-harmonic grit and a swaying mud cut
    struct Character {
        float lp = 0.0f, hp = 0.0f;
        float harm_soft = 0.084f, harm_cube = 0.042f, mud_cut = 0.245f;
        float Process(float x, float lp_c, float hp_c) {
            const float y = x + harm_soft * x * fabsf(x) + harm_cube * x * x * x;
            lp += lp_c * (y - lp);
            hp += hp_c * (lp - hp);
            return y - mud_cut * (lp - hp);
        }
        void Reset() { lp = hp = 0.0f; }
    };

    vpd::Conditioner m_inCond, m_outCond;
    vpd::SoftGate m_gate;
    SubOctave m_sub;
    Feedback m_feedback;
    LowLane m_lowLane;
    Buffer m_mainBuf, m_pwmBuf, m_grainBuf;
    LfoBank m_lfo;
    Rotor m_rotor;
    GrainLane m_laneA, m_laneB;
    Choir m_choir;
    Crush m_crush;
    Character m_character;
    vpd::OutputLimiter m_limiter;

    float m_samplesPerMs = 48.0f, m_gateCoef = 0.01f, m_mudLoC = 0.02f, m_mudHiC = 0.04f, m_choirGain = 1.0f;
    float m_riseStep = 0.001f, m_fallStep = 0.002f;
    // coefficients
    float m_paramCoef = 0.01f, m_switchCoef = 0.01f, m_linkCoef = 0.01f, m_crushCoef = 0.01f, m_rotorCoef = 0.01f, m_rotorBaseCoef = 0.01f;
    // block-rate smoothed params
    float m_baseK = 0.5f, m_depthK = 0.5f, m_mixK = 0.5f, m_rateK = 0.5f, m_driveK = 0.0f, m_dutyK = 0.5f;
    float m_dutyA = 0.5f, m_dutyB = 0.5f, m_crushStep = 0.1f; // from the smoothed Duty/Drive (ControlStep)
    int m_crushHold = 1;
    float m_linkA = 0.0f, m_linkB = 0.0f, m_rotorOn = 0.0f, m_swell = 0.0f, m_subT = 0.0f, m_crushT = 0.0f;
    float m_rotorBaseMs = 0.0f;
    // ramps
    vpd::Ramp m_driveG, m_driveIg, m_makeup, m_fbAmt, m_subG, m_crushAmt, m_mixR, m_baseR, m_depthR;
    uint32_t m_ctrl = 0;
};
} // namespace bkshepherd
#endif
#endif
