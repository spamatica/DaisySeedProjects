#pragma once
#ifndef MOBIUS_PHASER_MODULE_H
#define MOBIUS_PHASER_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <cstdint>
#ifdef __cplusplus

/** @file mobius_phaser_module.h */

namespace bkshepherd {

// Mobius Phaser: port of MobiusPhaser by VeePedalDude (CompletedFX, MIT). A barber-pole phaser steered
// by a Moebius strip: two voices travel the strip's front and back laps, the stage fan opens with
// Width, Feedback rings, Drive saturates with a contour shelf and fizz, an optional cut band runs
// linked to the strip, a motion expander deepens the swells, and Tilt shades front/back. The stage
// count (2..12) is a menu parameter; holding the second footswitch spins the strip up. Mono.
// Single-instance only.
class MobiusPhaserModule : public BaseEffectModule {
  public:
    enum Param {
        RATE = 0,
        SPAN,
        WIDTH,
        FEEDBACK,
        MIX,
        DRIVE,
        MOBIUS,
        CUT,
        FALL,
        STAGES,
        PARAM_COUNT
    };

    MobiusPhaserModule();
    ~MobiusPhaserModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    bool AlternateFootswitchForTempo() const override { return false; } // hold the second footswitch: spin up
    void AlternateFootswitchPressed() override;
    void AlternateFootswitchReleased() override;

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    static constexpr int kCtrlStep = 16;
    static constexpr int kPairs = 6;

    // 2 Travel: q runs 0..2 (front lap, back lap)
    struct Travel {
        float speed = 0.0f;
        float q = 0.0f, q_band = 0.0f;
        float gravity = 0.3f, cut_speed_ratio = 0.5f;
        static float Wrap(float x) {
            while (x >= 2.0f) x -= 2.0f;
            while (x < 0.0f) x += 2.0f;
            return x;
        }
        void Advance(float target, float coef, int n, float sr) {
            speed += coef * (target - speed);
            const float lean = 1.0f + gravity * sinf(vpd::kTwoPi * q);
            const float step = speed * lean * (float)n / sr;
            q = Wrap(q + step);
            q_band = Wrap(q_band + cut_speed_ratio * step);
        }
    };

    // 4 Voice: one phaser on the strip. Place() per control step, Process() per sample.
    struct Voice {
        float x1[kPairs] = {0}, x2[kPairs] = {0}, y1[kPairs] = {0}, y2[kPairs] = {0};
        float last = 0.0f, low = 0.0f, frac_prev = 0.0f, twist = 0.0f;
        vpd::Ramp c1[kPairs], c2[kPairs], loud, side, drive, inv_drive;
        float stage_low_hz = 20.0f, stage_high_hz = 16000.0f, width_max_oct = 1.5f, edge_q = 2.5f;
        float drive_twist_depth = 0.5f, drive_side_depth = 0.4f;
        const float pair_pos[kPairs] = {0.5f, 0.0f, 1.0f, 0.25f, 0.75f, 0.6f};

        void Clear() {
            for (int i = 0; i < kPairs; i++) x1[i] = x2[i] = y1[i] = y2[i] = 0.0f;
            last = low = 0.0f;
        }

        void Place(float q, float log2_center, float span_oct, float width_oct, bool one_sided, float side_coef,
                   float drive_amt, float sr, int n) {
            const bool back = q >= 1.0f;
            const float frac = back ? q - 1.0f : q;
            const bool seam = fabsf(frac - frac_prev) > 0.5f;
            frac_prev = frac;
            twist = sinf(vpd::kPi * frac);
            const float side_target = (one_sided && back) ? -1.0f : 1.0f;
            if (seam) side.Jump(side_target);
            else side.To(side.v + side_coef * (side_target - side.v), n);
            loud.To(twist * twist, n);

            float g = drive_amt * (1.0f - drive_twist_depth * (1.0f - twist));
            if (one_sided) g *= 1.0f - drive_side_depth * side.v;
            drive.To(g, n);
            inv_drive.To(g > 1e-4f ? 1.0f / g : 0.0f, n);

            const float height = twist * side.v;
            const float log2_f = log2_center + span_oct * (frac - 0.5f);
            const float spread = width_oct / width_max_oct;
            for (int i = 0; i < kPairs; i++) {
                const float hz = fminf(stage_high_hz, fmaxf(stage_low_hz, exp2f(log2_f + width_oct * pair_pos[i] * height)));
                const float qf = 0.5f * powf(edge_q / 0.5f, pair_pos[i] * spread);
                const float w = vpd::kTwoPi * hz / sr;
                const float alpha = sinf(w) / (2.0f * qf);
                const float a1 = -2.0f * cosf(w) / (1.0f + alpha), a2 = (1.0f - alpha) / (1.0f + alpha);
                if (seam) {
                    c1[i].Jump(a1);
                    c2[i].Jump(a2);
                } else {
                    c1[i].To(a1, n);
                    c2[i].To(a2, n);
                }
            }
        }

        // Returns the full phaser; `allpass` gets the vibrato part alone.
        float Process(float x, float x_low, float feedback, float lowcut, const float *tap, float &allpass) {
            low += lowcut * (last - low);
            const float fb = feedback * side.Next();
            const float g = drive.Next(), ig = inv_drive.Next();
            const float in = vpd::Saturate(x_low + sqrtf(1.0f - fb) * (x - x_low) + fb * (last - low), g, ig);
            float s = in, out = 0.0f;
            for (int i = 0; i < kPairs; i++) {
                const float a1 = c1[i].Next(), a2 = c2[i].Next();
                if (i > 0) s = vpd::Saturate(s, g, ig);
                const float y = a2 * s + a1 * x1[i] + x2[i] - a1 * y1[i] - a2 * y2[i]; // 2nd-order allpass
                x2[i] = x1[i];
                x1[i] = s;
                y2[i] = y1[i];
                y1[i] = y;
                s = y;
                out += tap[i] * y;
            }
            last = out;
            const float l = loud.Next();
            allpass = l * out;
            return l * (in + out);
        }
    };

    // 5 Fizz cut
    struct FizzCut {
        float lp = 0.0f, coef = 0.5f;
        void Init(float fizz_hz, float sr) { coef = 1.0f - expf(-vpd::kTwoPi * fizz_hz / sr); }
        float Process(float x, float amount) {
            lp += coef * (x - lp);
            return x + amount * (lp - x);
        }
        void Reset() { lp = 0.0f; }
    };

    // 8 Tilt
    struct Tilt {
        float lp = 0.0f, coef = 0.1f;
        vpd::Ramp lo, hi;
        void Init(float pivot_hz, float sr) {
            coef = 1.0f - expf(-vpd::kTwoPi * pivot_hz / sr);
            lo.Jump(1.0f);
            hi.Jump(1.0f);
        }
        void Set(float db, int n) {
            lo.To(vpd::DbToGain(-0.5f * db), n);
            hi.To(vpd::DbToGain(0.5f * db), n);
        }
        float Process(float x) {
            lp += coef * (x - lp);
            return lo.Next() * lp + hi.Next() * (x - lp);
        }
        void Reset() {
            lp = 0.0f;
            lo.Jump(1.0f);
            hi.Jump(1.0f);
        }
    };

    // 7 Motion expander: deepens the effect's level swings vs the dry, leaves dynamics alone
    struct MotionExpander {
        float pre_dry = 0.0f, pre_out = 0.0f, env_dry = 0.0f, env_out = 0.0f;
        float coef = 0.001f, floor_pow = 1e-7f, center_db = 0.0f, center_coef = 0.001f;
        float expand = 0.75f, range_db = 9.0f;
        vpd::Ramp gain;
        void Init(float detect_ms, float center_ms, float floor_db, float sr, float ctrlRate) {
            coef = 1.0f - expf(-2.0f / (detect_ms * 0.001f * sr));
            center_coef = vpd::CoefFromMs(center_ms, ctrlRate);
            floor_pow = powf(10.0f, floor_db / 10.0f);
            gain.Jump(1.0f);
        }
        void Update(int n) {
            float g = 1.0f;
            if (env_dry > floor_pow && env_out > floor_pow) {
                const float ratio_db = 10.0f * log10f(env_out / env_dry);
                center_db += center_coef * (ratio_db - center_db);
                const float db = (ratio_db - center_db) * expand;
                g = vpd::DbToGain(fmaxf(-range_db, fminf(range_db, db)));
            }
            gain.To(g, n);
        }
        float Process(float dry, float y) {
            pre_dry += coef * (dry * dry - pre_dry);
            env_dry += coef * (pre_dry - env_dry);
            pre_out += coef * (y * y - pre_out);
            env_out += coef * (pre_out - env_out);
            return y * gain.Next();
        }
        void Reset() {
            pre_dry = pre_out = env_dry = env_out = center_db = 0.0f;
            gain.Jump(1.0f);
        }
    };

    vpd::Conditioner m_inCond, m_outCond;
    vpd::SoftGate m_gate;
    vpd::Shelf m_contourIn, m_contourOutP, m_contourOutA;
    Travel m_travel;
    Voice m_stripA, m_stripB, m_bandA, m_bandB;
    FizzCut m_fizzP, m_fizzA;
    Tilt m_tilt;
    MotionExpander m_motion;
    vpd::OutputLimiter m_limiter;

    // coefficients
    float m_rateCoef = 0.01f, m_rampUpCoef = 0.01f, m_rampDownCoef = 0.01f, m_sideCoef = 0.01f, m_paramCoef = 0.01f,
          m_stageCoef = 0.01f, m_cutCoef = 0.01f, m_lowcutCoef = 0.01f;
    // block-rate smoothed params
    float m_span = 1.5f, m_width = 0.0f, m_fbTarget = 0.0f, m_mixK = 0.5f, m_driveK = 0.5f, m_bandTarget = 0.0f;
    int m_stageIndex = 1;
    bool m_ramping = false, m_bandRunning = false;
    // ramps
    vpd::Ramp m_boost, m_bandMix, m_fb, m_mixX, m_mixP, m_mixA, m_fizzAmt, m_makeup, m_tapW[kPairs];
    float m_tapTarget[kPairs] = {0};
    float m_xcLow = 0.0f;
    uint32_t m_ctrl = 0;
};
} // namespace bkshepherd
#endif
#endif
