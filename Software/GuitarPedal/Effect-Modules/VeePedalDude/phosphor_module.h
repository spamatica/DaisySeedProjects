#pragma once
#ifndef PHOSPHOR_MODULE_H
#define PHOSPHOR_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <cstdint>
#ifdef __cplusplus

/** @file phosphor_module.h */

namespace bkshepherd {

// Phosphor: port of Phosphor by VeePedalDude (CompletedFX, MIT). Waveform-picture flanger: an
// oscilloscope snapshot's peaks and dips become the comb's taps, tuned to your note, then the time
// base sweeps them across your harmonics. Octave up/down drawn from the same picture, optional
// inverse swell and Roam (no anchoring), Freeze while the left footswitch is held. Mono. Single-instance only.
class PhosphorModule : public BaseEffectModule {
  public:
    enum Param {
        WINDOW = 0,
        REFRESH,
        TAPS,
        FEEDBACK,
        SWEEP,
        MIX,
        OCT_UP,
        OCT_DOWN,
        INVERSE,
        ROAM,
        FREEZE,
        PARAM_COUNT
    };

    PhosphorModule();
    ~PhosphorModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 4.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // the left footswitch is Freeze (while held)
    void AlternateFootswitchPressed() override;                          // Freeze on while the left button is held
    void AlternateFootswitchReleased() override;                         // Freeze back to its previous state
    float GetBrightnessForLED(int led_id) const override; // the left LED blinks at the Sweep

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    static constexpr int kCtrlStep = 16;
    bool m_freezeSaved = false;
    static constexpr int kLineSize = 4096;  // samples per history buffer (85 ms at 48 kHz)
    static constexpr int kMaxWindow = 2048; // samples in the biggest picture (42 ms)
    static constexpr int kMaxTaps = 12;
    static constexpr int kMaxCandidates = 64;

    // circular history with fractional read (age in samples: 1 = the newest sample)
    struct History {
        float data[kLineSize] = {0};
        int w = 0;
        void Write(float x) {
            data[w] = x;
            w = (w + 1) & (kLineSize - 1);
        }
        float Age(float age) const {
            float pos = (float)w - age;
            if (pos < 0.0f) pos += (float)kLineSize;
            const int i = (int)pos;
            const float f = pos - (float)i;
            const int i0 = i & (kLineSize - 1);
            return data[i0] + (data[(i0 + 1) & (kLineSize - 1)] - data[i0]) * f;
        }
        float AgeInt(int age) const { return data[(w - age) & (kLineSize - 1)]; }
        void Clear() {
            for (int i = 0; i < kLineSize; i++) data[i] = 0.0f;
            w = 0;
        }
    };

    struct Tap {
        float delay, gain;
    };

    // 1 Picture: a scope trace of the last Window ms. Peaks and dips become taps
    struct Picture {
        float img[kMaxWindow] = {0};
        int len = 0;
        Tap taps[kMaxTaps];
        int count = 0;
        float persistence = 0.0f, peak_threshold = 0.2f, anchor_peak_share = 0.6f, peak_spacing_ms = 0.3f, gate_db = -50.0f;
        float delay_min = 12.0f, lead_share = 0.5f;
        float samples_per_ms = 48.0f;
        // returns false (keep the old taps) when the picture is too quiet to read
        bool Take(const History &trace, int window, int want, bool anchor) {
            const float keep = window == len ? persistence : 0.0f;
            len = window;
            float loud = 0.0f;
            for (int i = 0; i < len; i++) { // i = 0 is the oldest point
                img[i] = keep * img[i] + (1.0f - keep) * trace.AgeInt(len - i);
                loud = fmaxf(loud, fabsf(img[i]));
            }
            if (loud < vpd::DbToGain(gate_db)) return false;
            const int spacing = (int)(peak_spacing_ms * samples_per_ms) + 1;
            const float min_age = delay_min, level_floor = peak_threshold * loud;
            Tap cand[kMaxCandidates];
            int n = 0;
            for (int i = 1; i < len - 1 && n < kMaxCandidates; i++) {
                const float v = img[i];
                const bool is_peak = v > level_floor && v > img[i - 1] && v >= img[i + 1];
                const bool is_dip = v < -level_floor && v < img[i - 1] && v <= img[i + 1];
                if (!is_peak && !is_dip) continue;
                bool biggest = true; // wiggles near a bigger peak don't count
                for (int j = i - spacing; j <= i + spacing && biggest; j++)
                    if (j >= 0 && j < len && j != i && (is_peak ? img[j] > v : img[j] < v)) biggest = false;
                const float age = (float)(len - i);
                if (biggest && age >= min_age) cand[n++] = {age, v};
            }
            if (n == 0) return false;
            count = 0; // strongest first
            for (int k = 0; k < want && k < n; k++) {
                int best = k;
                for (int j = k + 1; j < n; j++)
                    if (fabsf(cand[j].gain) > fabsf(cand[best].gain)) best = j;
                const Tap t = cand[best];
                cand[best] = cand[k];
                cand[k] = t;
                taps[count++] = t;
            }
            float sum = 0.0f;
            for (int k = 0; k < count; k++) sum += fabsf(taps[k].gain);
            for (int k = 0; k < count; k++) taps[k].gain *= (1.0f - lead_share) / sum;
            taps[0].gain += copysignf(lead_share, taps[0].gain); // the strongest leads
            if (anchor) Snap(cand, n, min_age);
            return true;
        }
        // Anchoring: the taps slide so the note's peaks sit on whole cycles of the read period
        void Snap(const Tap *cand, int n, float min_age) {
            bool lead_peak = false;
            for (int k = 0; k < n; k++)
                if (cand[k].gain > 0.0f) lead_peak = true;
            float strongest = 0.0f;
            for (int k = 0; k < n; k++)
                if ((cand[k].gain > 0.0f) == lead_peak) strongest = fmaxf(strongest, fabsf(cand[k].gain));
            const float strong = anchor_peak_share * strongest, min_gap = peak_spacing_ms * samples_per_ms;
            float period = 1e9f, lead_age = 1e9f, youngest = 1e9f;
            for (int a = 0; a < n; a++) {
                if ((cand[a].gain > 0.0f) != lead_peak || fabsf(cand[a].gain) < strong) continue;
                lead_age = fminf(lead_age, cand[a].delay);
                for (int b = 0; b < n; b++) {
                    const float gap = cand[b].delay - cand[a].delay;
                    if ((cand[b].gain > 0.0f) == lead_peak && fabsf(cand[b].gain) >= strong && gap > min_gap) period = fminf(period, gap);
                }
            }
            if (period > 1e8f) return;
            for (int k = 0; k < count; k++) youngest = fminf(youngest, taps[k].delay);
            float shift = period - lead_age;
            while (youngest + shift < min_age) shift += period;
            for (int k = 0; k < count; k++) taps[k].delay += shift;
        }
    };

    // 2 Octaves, from the scope trace
    struct Octaves {
        float pos1 = 0.0f, pos2 = 0.0f, neg1 = 0.0f, neg2 = 0.0f;
        float w_pos = 0.0f, w_neg = 0.0f, w_pos2 = 0.0f, w_neg2 = 0.0f, avg = 0.0f;
        float state = 1.0f, tone1 = 0.0f, tone2 = 0.0f;
        bool armed = false;
        float shape_c = 0.03f, level_c = 0.002f, avg_c = 0.003f, tone_c = 0.08f, down_hyst = 0.15f;
        vpd::Pass2 up_lp;
        void Init(float shape_ms, float level_hz, float down_tone_hz, float hicut_hz, float down_hyst_, float sr) {
            shape_c = 1.0f - expf(-1.0f / (shape_ms * 0.001f * sr));
            level_c = vpd::OnePoleCoef(level_hz, sr);
            avg_c = vpd::OnePoleCoef(20.0f, sr);
            tone_c = vpd::OnePoleCoef(down_tone_hz, sr);
            down_hyst = down_hyst_;
            up_lp.Init(false, hicut_hz, sr);
        }
        static float Swell(float u) {
            const float u2 = u * u;
            return u2 / (1.0f + u2);
        }
        void Process(float t, float inverse, float &up, float &down) {
            pos1 += level_c * (fmaxf(t, 0.0f) - pos1);
            pos2 += level_c * (pos1 - pos2);
            neg1 += level_c * (fmaxf(-t, 0.0f) - neg1);
            neg2 += level_c * (neg1 - neg2);
            const float pn = vpd::kPi * pos2 + 1e-4f, nn = vpd::kPi * neg2 + 1e-4f;
            w_pos2 += shape_c * (2.0f * Swell(fmaxf(0.0f, t) / pn) - w_pos2);
            w_pos += shape_c * (w_pos2 - w_pos);
            w_neg2 += shape_c * (2.0f * Swell(fmaxf(0.0f, -t) / nn) - w_neg2);
            w_neg += shape_c * (w_neg2 - w_neg);
            const float sq = t * t / (fmaxf(pn, nn) + 0.5f * fabsf(t));
            avg += avg_c * (sq - avg);
            up = up_lp.Process(2.0f * (sq - avg) * vpd::Lerp(w_pos, w_neg, inverse));
            const float h = down_hyst * nn, w_down = vpd::Lerp(w_neg, w_pos, inverse);
            if (t > h) armed = true;
            else if (armed && t < -h && w_down < 0.05f) {
                armed = false;
                state = -state;
            }
            tone1 += tone_c * (state * nn - tone1);
            tone2 += tone_c * (tone1 - tone2);
            down = tone2 * w_down;
        }
        void Reset() {
            pos1 = pos2 = neg1 = neg2 = 0.0f;
            w_pos = w_neg = w_pos2 = w_neg2 = avg = 0.0f;
            state = 1.0f;
            tone1 = tone2 = 0.0f;
            armed = false;
            up_lp.Reset();
        }
    };

    // 3 Tap glide + sweep: each new tap takes over the nearest old tap and glides there
    struct TapBank {
        float delay[kMaxTaps], delay1[kMaxTaps], gain[kMaxTaps], gain1[kMaxTaps], delay_to[kMaxTaps], gain_to[kMaxTaps];
        float makeup = 1.0f, makeup_to = 1.0f;
        vpd::Ramp delay_r[kMaxTaps], gain_r[kMaxTaps], makeup_r;
        float delay_min = 12.0f, match_ms = 2.0f, taps_makeup = 0.4f, samples_per_ms = 48.0f;
        void Init() {
            for (int k = 0; k < kMaxTaps; k++) {
                delay[k] = delay1[k] = delay_to[k] = delay_min;
                gain[k] = gain1[k] = gain_to[k] = 0.0f;
                delay_r[k].Jump(delay[k]);
                gain_r[k].Jump(0.0f);
            }
            makeup_r.Jump(1.0f);
        }
        void Assign(const Picture &p) {
            bool claimed[kMaxTaps] = {false};
            const float match = match_ms * samples_per_ms;
            for (int t = 0; t < p.count; t++) {
                const float d = p.taps[t].delay;
                int pick = -1;
                float best = match;
                for (int k = 0; k < kMaxTaps; k++)
                    if (!claimed[k] && gain_to[k] != 0.0f && fabsf(delay[k] - d) < best) {
                        best = fabsf(delay[k] - d);
                        pick = k;
                    }
                if (pick < 0) { // else the quietest free one
                    float quiet = 1e9f;
                    for (int k = 0; k < kMaxTaps; k++)
                        if (!claimed[k] && fabsf(gain[k]) + fabsf(gain1[k]) + fabsf(gain_to[k]) < quiet) {
                            quiet = fabsf(gain[k]) + fabsf(gain1[k]) + fabsf(gain_to[k]);
                            pick = k;
                        }
                    if (fabsf(gain[pick]) + fabsf(gain1[pick]) < 0.0001f) {
                        delay[pick] = delay1[pick] = d;
                        delay_r[pick].Jump(d);
                    }
                }
                claimed[pick] = true;
                delay_to[pick] = d;
                gain_to[pick] = p.taps[t].gain;
            }
            for (int k = 0; k < kMaxTaps; k++)
                if (!claimed[k]) gain_to[k] = 0.0f;
            makeup_to = powf((float)p.count, taps_makeup);
        }
        void Glide(float c, float fade_c, int n) { // once per control step
            for (int k = 0; k < kMaxTaps; k++) {
                delay1[k] += c * (delay_to[k] - delay1[k]);
                delay[k] += c * (delay1[k] - delay[k]);
                gain1[k] += fade_c * (gain_to[k] - gain1[k]);
                gain[k] += fade_c * (gain1[k] - gain[k]);
                delay_r[k].To(delay[k], n);
                gain_r[k].To(gain[k], n);
            }
            makeup += fade_c * (makeup_to - makeup);
            makeup_r.To(makeup, n);
        }
        float Span(float shortest) const {
            float span = 0.0f;
            for (int k = 0; k < kMaxTaps; k++)
                if (gain_to[k] != 0.0f) span = fmaxf(span, delay_to[k] - shortest);
            return span;
        }
        float Read(const History &line, float zoom, float shortest) {
            float y = 0.0f;
            for (int k = 0; k < kMaxTaps; k++) {
                const float d = shortest + zoom * (delay_r[k].Next() - shortest), g = gain_r[k].Next();
                if (g != 0.0f) y += g * line.Age(d);
            }
            return y;
        }
        void Reset() { Init(); }
    };

    // 4 level keeper: evens out comb cancellation / pile-up, holds still when you stop playing
    struct LevelKeeper {
        float in_env = 0.0f, out_env = 0.0f, gain_db = 0.0f, env_c = 0.001f, gate = 0.003f;
        float keeper_max_db = 9.0f, keeper_cut_db = 6.0f;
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
        float Process(float in, float comb) {
            in_env += env_c * (fabsf(in) - in_env);
            out_env += env_c * (fabsf(comb) - out_env);
            return comb * gain.Next();
        }
        void Reset() {
            in_env = out_env = 0.0f;
            gain_db = 0.0f;
            gain.Jump(1.0f);
        }
    };

    vpd::Conditioner m_inCond, m_outCond;
    vpd::SoftGate m_gate;
    vpd::Pass2 m_traceLp1, m_traceLp2, m_wetLp, m_combLowcut;
    Octaves m_octaves;
    History m_trace, m_line;
    Picture m_picture;
    TapBank m_bank;
    LevelKeeper m_keeper;
    vpd::OutputLimiter m_limiter;

    float m_samplesPerMs = 48.0f, m_presenceLp = 0.0f, m_presenceC = 0.3f, m_presenceK = 0.4f, m_bassClean = 0.0f, m_bassC = 0.02f;
    float m_wetGain = 1.0f, m_keeperC = 0.003f;
    // coefficients
    float m_paramCoef = 0.01f, m_fadeCoef = 0.01f, m_switchCoef = 0.01f;
    // block-rate smoothed knobs
    float m_windowK = 0.5f, m_refreshK = 0.5f, m_tapsK = 0.5f, m_fbK = 0.0f, m_sweepK = 0.5f, m_mixK = 0.5f;
    float m_upT = 0.0f, m_downT = 0.0f, m_inverseT = 0.0f;
    float m_sweepPhase = 0.5f, m_zoomT = 1.0f, m_shortestTap = 12.0f;
    float m_frameClock = 0.0f, m_onsetFast = 0.0f, m_onsetSlow = 0.0f, m_onsetFastC = 0.02f, m_onsetSlowC = 0.0002f;
    float m_onsetWaitMs = -1.0f, m_onsetHoldMs = 0.0f;
    vpd::Ramp m_zoomR, m_fbR, m_mixR, m_upR, m_downR, m_inverseR;
    uint32_t m_ctrl = 0;
    vpd::TempoBlink m_ledBlink; // the left LED
};
} // namespace bkshepherd
#endif
#endif
