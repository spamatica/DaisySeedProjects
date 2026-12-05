#pragma once
#ifndef JETSTREAM_MODULE_H
#define JETSTREAM_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include "daisysp.h"
#include <cstdint>
#ifdef __cplusplus

/** @file jetstream_module.h */

namespace bkshepherd {

// Jetstream: port of Jetstream by VeePedalDude (CompletedFX, MIT). A classic flanger: the copy is
// delayed by a fraction of a millisecond to ~20 ms and mixed back; sweeping the delay sweeps the
// notches. Seven sweep shapes, optional envelope follower, through-zero, negative regen, tap tempo
// (the pedal's tap tempo sets one sweep per beat) and hold-to-freeze. Mono. Single-instance only.
class JetstreamModule : public BaseEffectModule {
  public:
    enum Param {
        MANUAL = 0,
        WIDTH,
        RATE,
        REGEN,
        COLOR,
        MIX,
        NEGATIVE,
        THROUGH_ZERO,
        ENVELOPE,
        SHAPE,
        FREEZE,
        PARAM_COUNT
    };

    JetstreamModule();
    ~JetstreamModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    void SetTempo(uint32_t bpm) override; // tap tempo: one sweep per beat
    float GetMaxTrailSeconds() const override { return 4.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // the left footswitch is Freeze (while held)
    void AlternateFootswitchPressed() override;                          // Freeze on while the left button is held
    void AlternateFootswitchReleased() override;                         // Freeze back to its previous state
    float GetBrightnessForLED(int led_id) const override; // the left LED blinks at the Rate (or the tapped tempo)

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    static constexpr int kCtrlStep = 16;
    bool m_freezeSaved = false;
    static constexpr int kLineSize = 1024; // samples per delay line (21 ms at 48 kHz)

    // 1 Sweep LFO: 0 = bottom of the sweep, 1 = top. Seven shapes; a new shape crossfades in.
    struct SweepLfo {
        float phase = 0.25f, from = 0.5f, to = 0.5f, fade = 1.0f, fade_step = 0.001f, round1 = 0.5f, round2 = 0.5f;
        int shape = 0, old_shape = 0;
        uint32_t seed = 22222u;
        bool wrapped = false;
        float ramp_return = 0.15f, square_edge = 0.25f, step_glide = 0.12f;
        void Init(float shape_fade_ms, float sr) { fade_step = 1.0f / (shape_fade_ms * 0.001f * sr); }
        float Random() { return vpd::LcgRand(seed); }
        void SetShape(int s) {
            old_shape = shape;
            shape = s;
            fade = 0.0f;
        }
        float Steepness() const { // fastest the shape moves, per cycle
            switch (shape) {
            case 1: return vpd::kPi;                                     // SINE
            case 2:
            case 3: return vpd::kHalfPi / ramp_return;                   // RISE, FALL
            case 4: return vpd::kPi / (square_edge * tanhf(1.0f / square_edge)); // SQUARE
            case 5: return vpd::kHalfPi;                                  // DRIFT
            case 6: return vpd::kHalfPi / step_glide;                    // STEPS
            default: return 2.0f;                                         // TRIANGLE
            }
        }
        static float Ease(float t) { return 0.5f - 0.5f * cosf(vpd::kPi * t); }
        float Value(int s, float p) const {
            switch (s) {
            case 1: return 0.5f - 0.5f * cosf(vpd::kTwoPi * p);
            case 2: return p < 1.0f - ramp_return ? p / (1.0f - ramp_return) : 1.0f - Ease((p - (1.0f - ramp_return)) / ramp_return);
            case 3: return 1.0f - Value(2, p);
            case 4: return 0.5f + 0.5f * tanhf(sinf(vpd::kTwoPi * p) / square_edge) / tanhf(1.0f / square_edge);
            case 5: return vpd::Lerp(from, to, Ease(p));
            case 6: return vpd::Lerp(from, to, Ease(fminf(1.0f, p / step_glide)));
            default: return p < 0.5f ? 2.0f * p : 2.0f - 2.0f * p;
            }
        }
        float Next(float inc, float round_c) { // inc = sweeps per sample (0 = frozen)
            phase += inc;
            wrapped = false;
            if (phase >= 1.0f) {
                phase -= 1.0f;
                from = to;
                to = Random();
                wrapped = true;
            }
            float v = Value(shape, phase);
            if (fade < 1.0f) {
                v = vpd::Lerp(Value(old_shape, phase), v, fade);
                fade += fade_step;
            }
            round1 += round_c * (v - round1);
            round2 += round_c * (round1 - round2);
            return round2;
        }
    };

    // 1 Envelope: picking level mapped onto the sweep (quiet = bottom, loud = top)
    struct EnvelopeSweep {
        float env = 0.0f, att = 0.01f, rel = 0.0001f;
        float floor_db = -50.0f, top_db = -12.0f;
        void Init(float attack_ms, float sr) { att = 1.0f - expf(-1.0f / (attack_ms * 0.001f * sr)); }
        void SetRelease(float ms, float sr) { rel = 1.0f - expf(-1.0f / (ms * 0.001f * sr)); }
        void Process(float x) {
            const float a = fabsf(x);
            env += (a > env ? att : rel) * (a - env);
        }
        float Position() const { return vpd::Clamp((20.0f * log10f(env + 1e-9f) - floor_db) / (top_db - floor_db), 0.0f, 1.0f); }
    };

    // 2 Flange line: the copy is read at the swept delay; Color darkens what goes in, so each regen
    // pass gets darker still. The loop rounds off, never clips.
    struct FlangeLoop {
        daisysp::DelayLine<float, kLineSize> *line = nullptr;
        float color = 0.0f, color_c = 0.5f;
        vpd::Pass2 low_cut;
        void Init(daisysp::DelayLine<float, kLineSize> *l, float loop_lowcut_hz, float sr) {
            line = l;
            low_cut.Init(true, loop_lowcut_hz, sr);
        }
        float Process(float x, float delay, float regen, float ceiling) {
            const float wet = line->ReadHermite(delay);
            color += color_c * (x + regen * low_cut.Process(wet) - color);
            line->Write(vpd::SoftBound(color, ceiling));
            return wet;
        }
        void Reset() {
            line->Init();
            color = 0.0f;
            low_cut.Reset();
        }
    };

    // 4 Level keeper: evens out mix cancellation and regen peaks, holds still when you stop playing
    struct LevelKeeper {
        float in_env = 0.0f, out_env = 0.0f, gain_db = 0.0f, env_c = 0.001f, gate = 0.003f;
        float keeper_max_db = 6.0f, keeper_cut_db = 18.0f;
        vpd::Ramp gain;
        void Init(float sr) {
            env_c = 1.0f - expf(-1.0f / (0.1f * sr));
            gain.Jump(1.0f);
            gate = vpd::DbToGain(-75.0f);
        }
        void Update(float c, int n) {
            if (in_env > gate && out_env > 1e-6f) {
                const float want = vpd::Clamp(20.0f * log10f(in_env / out_env), -keeper_cut_db, keeper_max_db);
                gain_db += c * (want - gain_db);
            }
            gain.To(vpd::DbToGain(gain_db), n);
        }
        float Process(float in, float mixed) {
            in_env += env_c * (fabsf(in) - in_env);
            out_env += env_c * (fabsf(mixed) - out_env);
            return mixed * gain.Next();
        }
        void Reset() {
            in_env = out_env = 0.0f;
            gain_db = 0.0f;
            gain.Jump(1.0f);
        }
    };

    vpd::Conditioner m_inCond, m_outCond;
    vpd::SoftGate m_gate;
    SweepLfo m_lfo;
    EnvelopeSweep m_envelope;
    FlangeLoop m_flange;
    LevelKeeper m_keeper;
    vpd::OutputLimiter m_limiter;
    vpd::Pass2 m_wetLowcut;
    daisysp::DelayLine<float, kLineSize> m_flangeLine, m_dryLine;

    float m_samplesPerMs = 48.0f, m_bassC = 0.01f, m_bassClean = 0.0f;
    // coefficients
    float m_paramCoef = 0.1f, m_keeperC = 0.003f, m_polarityCoef = 0.1f, m_tzCoef = 0.1f, m_envModeCoef = 0.1f;
    // block-rate smoothed knobs
    float m_manualK = 0.5f, m_widthK = 0.5f, m_rateK = 0.5f, m_regenK = 0.0f, m_colorK = 0.5f, m_mixK = 0.5f;
    float m_polarityT = 1.0f, m_tzT = 0.0f, m_envModeT = 0.0f;
    int m_shape = 0;
    // tap tempo
    float m_tapHz = 1.0f, m_rateAtTap = 0.0f;
    bool m_tapActive = false;
    float m_lfoInc = 0.0f, m_roundC = 0.0f;
    // ramps
    vpd::Ramp m_manualR, m_widthR, m_regenR, m_mixR, m_tzR, m_envModeR, m_envPosR;
    uint32_t m_ctrl = 0;
    vpd::TempoBlink m_ledBlink; // the left LED
};
} // namespace bkshepherd
#endif
#endif
