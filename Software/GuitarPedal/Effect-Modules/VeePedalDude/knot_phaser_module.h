#pragma once
#ifndef KNOT_PHASER_MODULE_H
#define KNOT_PHASER_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <cstdint>
#ifdef __cplusplus

/** @file knot_phaser_module.h */

namespace bkshepherd {

// Knot Phaser: port of KnotPhaser by VeePedalDude (CompletedFX, MIT). A 6-stage phaser steered by a bead
// winding a (2,3) torus knot: the tube angle sweeps the notches, the ring angle breathes the stage
// spread, the rim leans the octaves and the crush, and ribs on the tube chop a stutter. Mono.
// Single-instance only.
class KnotPhaserModule : public BaseEffectModule {
  public:
    enum Param {
        RATE = 0,
        DEPTH,
        SPREAD,
        DRIVE,
        RES,
        LEVEL,
        CRUSH,
        STUTTER,
        OCT_UP,
        OCT_DOWN,
        FREEZE,
        PARAM_COUNT
    };

    KnotPhaserModule();
    ~KnotPhaserModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    void SetTempo(uint32_t bpm) override; // the left footswitch taps the tempo: one tube winding (Rate) per beat
    float GetBrightnessForLED(int led_id) const override; // the left LED follows the modulation

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    static constexpr int kCtrlStep = 16;
    bool m_firstStep = false;
    float m_tubeNow = 0.0f; // the tube angle within the control step (stutter), as the sketch's per-sample copy
    static constexpr int kStages = 6;
    static constexpr int kKnotP = 2, kKnotQ = 3;

    // 1 Octave down: divide-by-two tracked on the low notes with hysteresis
    struct OctaveDown {
        float lp1 = 0.0f, lp2 = 0.0f, env = 0.0f, state = 1.0f, tone = 0.0f;
        float track_c = 0.03f, tone_c = 0.05f, rel_c = 0.001f;
        bool armed = false;
        void Init(float track_hz, float tone_hz, float hyst, float sr) {
            track_c = vpd::OnePoleCoef(track_hz, sr);
            tone_c = vpd::OnePoleCoef(tone_hz, sr);
            rel_c = 1.0f - expf(-1.0f / (0.05f * sr));
            m_hyst = hyst;
        }
        float Process(float x) {
            lp1 += track_c * (x - lp1);
            lp2 += track_c * (lp1 - lp2);
            const float a = fabsf(lp2);
            env = a > env ? a : env + rel_c * (a - env);
            const float h = m_hyst * env;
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
        float m_hyst = 0.15f;
    };

    // 1 Octave up: full-wave rectifier, body removed, highs tamed
    struct OctaveUp {
        float pre = 0.0f, body = 0.0f, tone = 0.0f, pre_c = 0.3f, body_c = 0.01f, tone_c = 0.3f;
        void Init(float tone_hz, float sr) {
            pre_c = vpd::OnePoleCoef(4000.0f, sr);
            body_c = vpd::OnePoleCoef(20.0f, sr);
            tone_c = vpd::OnePoleCoef(tone_hz, sr);
        }
        float Process(float x) {
            pre += pre_c * (x - pre);
            const float r = fabsf(pre);
            body += body_c * (r - body);
            tone += tone_c * (r - body - tone);
            return 2.0f * tone;
        }
        void Reset() { pre = body = tone = 0.0f; }
    };

    // 3 Knot engine: t runs 0..2pi once per knot; the tube angle is Q t, the ring angle P t
    struct Knot {
        float speed = 0.0f, t = 0.0f, tube = 0.0f, tube_step = 0.0f;
        static float Wrap(float x) {
            while (x >= vpd::kTwoPi) x -= vpd::kTwoPi;
            while (x < 0.0f) x += vpd::kTwoPi;
            return x;
        }
        void SetSpeedStep(float sr) { tube_step = vpd::kTwoPi * speed / sr; }
        // once per control step, as the sketch once per block: tube from t, then t moves on by n samples
        // (per-sample steps of t are too small for float at slow rates and made the sweep uneven)
        void Advance(int n) {
            tube = Wrap((float)kKnotQ * t);
            t = Wrap(t + tube_step * (float)n / (float)kKnotQ);
        }
        float Height() const { return sinf(tube); }          // +1 over the top of the tube, -1 underneath
        float Rim() const { return cosf(tube); }             // +1 outer rim, -1 inner rim
        float Ring() const { return cosf((float)kKnotP * t); } // which side of the ring
    };

    // 4 Phaser: 6 first-order allpass stages; the dry adds back after the feedback point
    struct PhaseStages {
        float x1[kStages] = {0}, y1[kStages] = {0}, last = 0.0f, low = 0.0f;
        vpd::Ramp coef[kStages];
        void Place(float log2_center, float spread_oct, float sr, int n) {
            for (int i = 0; i < kStages; i++) {
                const float u = -1.0f + 2.0f * (float)i / (float)(kStages - 1);
                const float hz = fminf(12000.0f, fmaxf(30.0f, exp2f(log2_center + 0.5f * spread_oct * u)));
                const float k = tanf(vpd::kPi * hz / sr);
                coef[i].To((k - 1.0f) / (k + 1.0f), n);
            }
        }
        // x_low: x below the feedback low cut. sqrt(1 - fb) keeps loudness level as Resonance rises.
        float Process(float x, float x_low, float fb, float lowcut) {
            low += lowcut * (last - low);
            const float in = x_low + sqrtf(1.0f - fb) * (x - x_low) + fb * (last - low);
            float s = in;
            for (int i = 0; i < kStages; i++) {
                const float c = coef[i].Next();
                const float y = c * s + x1[i] - c * y1[i];
                x1[i] = s;
                y1[i] = y;
                s = y;
            }
            last = s;
            return 0.71f * (in + s);
        }
        void Reset() {
            for (int i = 0; i < kStages; i++) {
                x1[i] = y1[i] = 0.0f;
                coef[i].Jump(0.0f);
            }
            last = low = 0.0f;
        }
    };

    // 5 Stutter: chops once per rib on the tube, soft edges
    struct Stutter {
        float gate1 = 1.0f, gate = 1.0f, edge_c = 0.01f;
        int ribs = 8;
        float duty = 0.5f, duty_swing = 0.2f;
        void Init(float edge_ms, float sr) { edge_c = 1.0f - expf(-2.0f / (edge_ms * 0.001f * sr)); }
        float Process(float x, float tube, bool frozen, float amount) {
            float rib = tube * (float)ribs / vpd::kTwoPi;
            rib -= floorf(rib);
            const float d = duty + duty_swing * sinf(tube);
            const float target = (frozen || rib < d) ? 1.0f : 0.0f;
            gate1 += edge_c * (target - gate1);
            gate += edge_c * (gate1 - gate);
            return x * (1.0f - amount + amount * gate);
        }
        void Reset() {
            gate1 = gate = 1.0f;
        }
    };

    // 6 Crush: sample hold + bit reduction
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

    vpd::Conditioner m_inCond, m_outCond;
    vpd::SoftGate m_gate;
    OctaveDown m_octDown;
    OctaveUp m_octUp;
    Knot m_knot;
    PhaseStages m_phaser;
    Stutter m_stutter;
    Crush m_crush;
    vpd::OutputLimiter m_limiter;

    // coefficients
    float m_rateCoef = 0.01f, m_freezeCoef = 0.01f, m_paramCoef = 0.01f, m_switchCoef = 0.01f, m_crushCoef = 0.01f, m_lowcutCoef = 0.01f;
    // block-rate smoothed params
    float m_depth = 0.5f, m_spread = 0.5f, m_fbT = 0.0f, m_driveK = 0.0f, m_levelK = 0.5f;
    float m_upT = 0.0f, m_downT = 0.0f, m_stutT = 0.0f, m_crushT = 0.0f;
    // ramps
    vpd::Ramp m_driveG, m_driveIg, m_makeup, m_fb, m_level, m_upG, m_downG, m_stutAmt, m_crushAmt;
    float m_xLow = 0.0f;
    int m_crushHold = 1;
    float m_crushStep = 0.2f;
    uint32_t m_ctrl = 0;
};
} // namespace bkshepherd
#endif
#endif
