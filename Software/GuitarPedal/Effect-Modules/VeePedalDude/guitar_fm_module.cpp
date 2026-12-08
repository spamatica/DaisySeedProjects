// Guitar FM: port of GuitarFM by VeePedalDude (https://github.com/VeePedalDude/CompletedFX, MIT) to
// the bkshepherd effect-module framework. A polyphonic YM2612-style FM guitar synth: a 2048-point FFT
// pitch tracker (decimated to 12 kHz) finds up to six notes, each getting a four-operator FM voice in
// one of the chip's eight algorithms and one of six patches; picking strength drives the modulation
// index. In the sketch the tracker analysis runs in loop(); here it runs in the audio path spread one
// stage per 16-sample control step (window, eleven FFT butterfly stages, peak pick, voice hand-out),
// keyed on a sample counter, so no call runs long and the block and per-sample paths stay identical.
// The pedal's framework takes care of bypass; the left footswitch taps the tempo (Rate) and the left
// LED follows the LFO lane.
#include "guitar_fm_module.h"
#include "vpd_common.h"
#include "daisysp.h"
#include "../../Util/fretboard.h"
#include <array>
#include <cstdio>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kFmIndexMax = 0.8f, kFmFbMax = 2.0f, kFmAmpAttMs = 3.0f, kFmAmpRelMs = 140.0f;
constexpr float kFmStealMs = 3.0f, kFmSilent = 0.003f, kFmMix = 0.8f;
constexpr float kFmOutLpHz = 9000.0f, kFmOutHpHz = 30.0f;
constexpr float kContourMinMs = 60.0f, kContourMaxMs = 3000.0f, kContourHold = 0.96f;
constexpr float kTouchLo = 0.04f, kTouchHi = 0.50f, kTouchFloor = 0.06f, kTouchCaptureMs = 20.0f;
constexpr float kTouchHoldMs = 150.0f, kPickRatio = 1.7f, kPickFloor = 0.01f, kPickHoldoffMs = 80.0f;
constexpr float kLfoDepthFloor = 0.15f;
constexpr float kGtrRmsMs = 18.0f, kGtrThresh = 0.035f, kGtrGainAttMs = 20.0f, kGtrGainRelMs = 220.0f;
constexpr float kGtrMakeup = 10.0f, kGtrExpThresh = 0.002f, kGtrExpRange = 3.0f;
constexpr float kGtrPeakThresh = 0.70f, kGtrPeakAttMs = 0.1f, kGtrPeakRelMs = 80.0f;
constexpr float kGtrPresence = 0.25f, kGtrPresenceHz = 2200.0f;
constexpr float kGtrDrive = 0.62f, kGtrBite = 0.45f, kGtrStageLowcut = 180.0f, kGtrStageLp = 3800.0f;
constexpr float kGtrMidHz = 2000.0f, kGtrMidGain = 1.6f, kGtrCabHz = 4600.0f, kGtrLowcutHz = 110.0f;
constexpr float kGtrOsLpHz = 9000.0f, kGtrCleanGain = 1.5f, kGtrModeFadeMs = 15.0f;
constexpr float kDuckAmount = 2.2f, kDuckAttMs = 5.0f, kDuckRelMs = 150.0f;
constexpr float kRateVibMin = 2.5f, kRateVibMax = 9.0f, kRateLfoMin = 0.25f, kRateLfoMax = 5.0f;
constexpr float kRateArpMin = 6.0f, kRateArpMax = 60.0f, kVibDepth = 0.012f, kSynthTrim = 0.75f;
constexpr int kHarmonySemitones = 7, kArpSteps = 3;
const int kArpPattern[kArpSteps] = {0, 7, 12};
constexpr float kGateAttMs = 1.0f, kGateRelMs = 120.0f, kGateOpenThr = 0.020f, kGateCloseThr = 0.010f;
constexpr float kGateMinOnMs = 40.0f, kGateGainAttMs = 5.0f, kGateGainRelMs = 60.0f;
constexpr float kEnvAttMs = 1.5f, kEnvRelMs = 320.0f, kEnvRefRelMs = 1500.0f, kEnvRefMin = 0.02f, kEnvFloor = 0.002f;
constexpr float kDelayFadeMs = 10.0f;
// Not in the sketch: the detection's thresholds above are absolute levels, set for a hotter input than this pedal's
// (normal playing peaks at about -37 dBFS here, where the gate hardly opened and picking strength read as 0). The
// Sensitivity parameter is a gain in front of the detection only; kSensMaxDb is its range.
constexpr float kSensMaxDb = 36.0f;
constexpr float SENS_DEFAULT = 12.0f / kSensMaxDb; // +12 dB: best tracking at the normal level (tests/host/run_poly_tracking.sh); more lets hum in
constexpr int kNoteSpan = 4; // Note Filter: the frets one hand covers

constexpr int kFmOps = 4, kFmTableBits = 11, kFmTable = 1 << kFmTableBits;
constexpr int kVoices = 6, kPolyDec = 4;
constexpr float kPolySr = 12000.0f;
constexpr int kPolyLog2N = 11, kPolyN = 1 << kPolyLog2N, kPolyHop = 100, kPolyMinWin = 480;
constexpr float kPolyFmin = 60.5f, kPolyFmax = 1350.0f, kPolyTopHz = 3500.0f, kPolyLpHz = 3000.0f, kPolyHpHz = 70.0f;
constexpr int kPolyPeaks = 48, kPolyHarms = 8;
constexpr float kPolyPeakRel = 0.03f, kPolyPeakAbs = 0.0015f, kPolyNoteRel = 0.20f, kPolyKeepRel = 0.10f;
constexpr float kPolyHarmTol = 0.025f, kPolyMatch = 1.045f;
constexpr int kPolyConfirm = 2, kPolyRelease = 4;
constexpr float kPolyWeightMin = 0.5f;
constexpr int kPolySettle = 1024;
#ifndef GFM_FOLLOW_PERIODS
#define GFM_FOLLOW_PERIODS 6.0f
#endif
// Pitch following (vibrato): the notes are found in a window of up to 170 ms, which averages a vibrato away and lags
// it by half a cycle. So while notes sound, from kPolySettle samples after the pick, each analysis is followed by a
// short one, kPolyFollowPeriods periods of the lowest sounding note, that only updates the pitch of the sounding
// notes (it never starts or stops one).
constexpr float kPolyFollowPeriods = GFM_FOLLOW_PERIODS;
constexpr int kDelayBufSize = 24000;
constexpr uint32_t kClearPerSample = 8192;

float DSY_SDRAM_BSS s_delayBuf[kDelayBufSize];

// tracker tables (internal RAM; single-instance module)
float s_polyRing[kPolyN];
float s_polyRe[kPolyN], s_polyIm[kPolyN];
float s_polyCos[kPolyN / 2], s_polySin[kPolyN / 2];
uint16_t s_polyRev[kPolyN];
uint32_t s_polyWpos = 0, s_polyCount = 0, s_polyOnset = 0;
bool s_polyGate = false;
bool s_polyOn[kVoices];
float s_polyFreq[kVoices], s_polyWeight[kVoices];

float s_fmSin[kFmTable + 1];
float s_fmNorm[6];
float s_semiRatio[25];

inline float fastTanh(float x) {
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

struct SimpleDcBlock {
    float x1 = 0, y1 = 0, r = 0.98f;
    void Init(float sr, float fc = 15.0f) { x1 = y1 = 0.0f; r = expf(-vpd::kTwoPi * fc / sr); }
    float Process(float x) {
        const float y = x - x1 + r * y1;
        x1 = x;
        y1 = y;
        return y;
    }
    void Reset() { x1 = y1 = 0.0f; }
};

struct GateDetector {
    float env = 0, gain = 0;
    bool gate = false;
    int on_counter = 0, min_on_samples = 0;
    float a_att, a_rel, g_att, g_rel;
    void Init(float sr) {
        min_on_samples = (int)(kGateMinOnMs * 0.001f * sr);
        a_att = 1.0f - expf(-1.0f / (kGateAttMs * 0.001f * sr));
        a_rel = 1.0f - expf(-1.0f / (kGateRelMs * 0.001f * sr));
        g_att = 1.0f - expf(-1.0f / (kGateGainAttMs * 0.001f * sr));
        g_rel = 1.0f - expf(-1.0f / (kGateGainRelMs * 0.001f * sr));
    }
    bool Process(float x) {
        const float a = fabsf(x);
        env += (a > env ? a_att : a_rel) * (a - env);
        if (gate) {
            if (on_counter < min_on_samples) on_counter++;
            else if (env < kGateCloseThr) gate = false;
        } else if (env > kGateOpenThr) {
            gate = true;
            on_counter = 0;
        }
        gain += (gate ? g_att : g_rel) * ((gate ? 1.0f : 0.0f) - gain);
        return gate;
    }
    void Reset() {
        env = gain = 0.0f;
        gate = false;
        on_counter = 0;
    }
};

struct OnePole {
    float a = 0, b = 1, y = 0;
    void set(float fc, float fs) {
        a = expf(-vpd::kTwoPi * fc / fs);
        b = 1.0f - a;
        y = 0.0f;
    }
    float processLP(float x) {
        y = b * x + a * y;
        return y;
    }
    float processHP(float x) {
        y = b * x + a * y;
        return x - y;
    }
};

// the console's 3-tap slap delay, with a ramped mix so flipping it can't click
struct ConsoleDelay {
    int tap_positions[3];
    float tap_gains[3];
    float feedback = 0.0f;
    int delay_time = 0;
    bool active = false;
    float mix = 0.0f, mix_step = 0.01f;
    int wpos = 0;
    void Init(float sr) {
        delay_time = (int)(sr * 0.125f);
        tap_positions[0] = delay_time;
        tap_positions[1] = delay_time * 2;
        tap_positions[2] = delay_time * 3;
        tap_gains[0] = 12.0f / 15.0f;
        tap_gains[1] = 6.0f / 15.0f;
        tap_gains[2] = 3.0f / 15.0f;
        mix_step = 1.0f / (kDelayFadeMs * 0.001f * sr);
    }
    float Process(float in) {
        if (active) {
            mix += mix_step;
            if (mix > 1.0f) mix = 1.0f;
        } else {
            mix -= mix_step;
            if (mix < 0.0f) mix = 0.0f;
        }
        if (mix <= 0.0f) {
            s_delayBuf[wpos] = fastTanh(in) * 0.95f;
            wpos = (wpos + 1) % kDelayBufSize;
            return in;
        }
        float wet = 0.0f;
        for (int t = 0; t < 3; t++) {
            int r = wpos - tap_positions[t];
            if (r < 0) r += kDelayBufSize;
            wet += s_delayBuf[r] * tap_gains[t];
        }
        int fb_read = wpos - delay_time;
        if (fb_read < 0) fb_read += kDelayBufSize;
        const float fb_sample = s_delayBuf[fb_read] * feedback;
        s_delayBuf[wpos] = fastTanh(in + fb_sample) * 0.95f;
        wpos = (wpos + 1) % kDelayBufSize;
        return in + mix * (fastTanh(in + wet) - in);
    }
    void Reset() {
        mix = 0.0f;
        wpos = 0;
    }
};

inline float RateMap(float t, float lo, float hi) { return lo * powf(hi / lo, t); }

// the hi-fi guitar lane: leveller, expander, oversampled clipping stages, mid peak, cab, limiter
struct HiFiGuitar {
    float rms2 = 0, gain_lvl = 1, peak = 0, gain_pk = 1, shelf = 0;
    float a_rms, a_gatt, a_grel, a_att, a_rel, a_shelf;
    daisysp::Svf mid, cab;
    float hp1_x = 0, hp1_y = 0, hp2_x = 0, hp2_y = 0, lp_z = 0;
    float a_hp1, a_hp2, a_slp, drive_g;
    float os_prev = 0, os_d1 = 0, os_d2 = 0, os_d3 = 0, a_oslp;
    float lead_mix = 1, a_mode;
    bool lead = true;

    void Init(float sr) {
        a_mode = 1.0f - expf(-1.0f / (kGtrModeFadeMs * 0.001f * sr));
        a_rms = 1.0f - expf(-1.0f / (kGtrRmsMs * 0.001f * sr));
        a_gatt = 1.0f - expf(-1.0f / (kGtrGainAttMs * 0.001f * sr));
        a_grel = 1.0f - expf(-1.0f / (kGtrGainRelMs * 0.001f * sr));
        a_att = 1.0f - expf(-1.0f / (kGtrPeakAttMs * 0.001f * sr));
        a_rel = 1.0f - expf(-1.0f / (kGtrPeakRelMs * 0.001f * sr));
        a_shelf = expf(-vpd::kTwoPi * kGtrPresenceHz / sr);
        a_hp2 = expf(-vpd::kTwoPi * kGtrLowcutHz / sr);
        const float osr = sr * 2.0f; // GTR_OVERSAMPLE = 2
        a_hp1 = expf(-vpd::kTwoPi * kGtrStageLowcut / osr);
        a_slp = expf(-vpd::kTwoPi * kGtrStageLp / osr);
        a_oslp = expf(-vpd::kTwoPi * kGtrOsLpHz / osr);
        drive_g = 1.0f + kGtrDrive * 29.0f;
        mid.Init(sr);
        mid.SetDrive(1.0f);
        mid.SetRes(0.45f);
        mid.SetFreq(kGtrMidHz);
        cab.Init(sr);
        cab.SetDrive(1.0f);
        cab.SetRes(0.10f);
        cab.SetFreq(kGtrCabHz);
    }
    static inline float Stage(float x, float bias) {
        float v = x + bias;
        if (v > 1.0f) v = 1.0f;
        else if (v < -1.0f) v = -1.0f;
        return v - (v * v * v) * 0.33333333f;
    }
    inline float Drive(float y) {
        y = Stage(y * drive_g * 0.35f, kGtrBite * drive_g * 0.02f);
        const float h1 = a_hp1 * (hp1_y + y - hp1_x);
        hp1_x = y;
        hp1_y = h1;
        lp_z += (1.0f - a_slp) * (h1 - lp_z);
        return Stage(lp_z * drive_g * 0.5f, kGtrBite * drive_g * 0.05f);
    }
    float Process(float x) {
        const float in = x;
        // leveller
        rms2 += a_rms * (in * in - rms2);
        const float rms = sqrtf(rms2) + 1.0e-7f;
        float g = 1.0f;
        if (rms > kGtrThresh) {
            const float r = kGtrThresh / rms;
            g = sqrtf(r) * sqrtf(sqrtf(r)) * sqrtf(sqrtf(sqrtf(r))); // 8:1 over three stages
        }
        float e = (rms - kGtrExpThresh) / (kGtrExpThresh * kGtrExpRange);
        if (e < 0.0f) e = 0.0f;
        if (e > 1.0f) e = 1.0f;
        e = e * e * (3.0f - 2.0f * e); // smoothstep
        gain_lvl += (g < gain_lvl ? a_gatt : a_grel) * (g - gain_lvl);
        float y = in * gain_lvl * kGtrMakeup * e;

        lead_mix += a_mode * ((lead ? 1.0f : 0.0f) - lead_mix);
        const float clean = y * kGtrCleanGain;
        if (lead_mix > 0.001f) {
            const float step = 0.5f; // oversampled clipping, linear interpolation
            for (int h = 1; h <= 2; h++) {
                const float f = (float)h * step;
                const float vi = os_prev + (y - os_prev) * f;
                const float v = Drive(vi);
                os_d1 += (1.0f - a_oslp) * (v - os_d1); // three poles of
                os_d2 += (1.0f - a_oslp) * (os_d1 - os_d2); // decimation filter
                os_d3 += (1.0f - a_oslp) * (os_d2 - os_d3);
            }
            os_prev = y;
            y = os_d3;
            mid.Process(y); // mid peak, then the cabinet
            y += mid.Band() * kGtrMidGain;
            cab.Process(y);
            y = clean + lead_mix * (cab.Low() - clean);
        } else {
            y = clean;
        }
        const float h2 = a_hp2 * (hp2_y + y - hp2_x);
        hp2_x = y;
        hp2_y = h2;
        y = h2 * 0.45f; // the sketch's lane level (it sits inside Shape(), a pass-through with GTR_HARM 0)
        // presence
        shelf += (1.0f - a_shelf) * (y - shelf); // low pass
        y += (y - shelf) * kGtrPresence; // + the highs again
        // peak limiter
        const float a = fabsf(y);
        peak += (a > peak ? a_att : a_rel) * (a - peak);
        const float gp = (peak > kGtrPeakThresh) ? kGtrPeakThresh / peak : 1.0f;
        gain_pk = (gp < gain_pk) ? gp : gain_pk + a_rel * (gp - gain_pk);
        y *= gain_pk;
        if (y > 1.0f) y = 1.0f;
        else if (y < -1.0f) y = -1.0f;
        return y;
    }
    void Reset() {
        rms2 = 0;
        gain_lvl = 1;
        peak = 0;
        gain_pk = 1;
        shelf = 0;
        hp1_x = hp1_y = hp2_x = hp2_y = lp_z = 0;
        os_prev = os_d1 = os_d2 = os_d3 = 0;
        lead_mix = lead ? 1.0f : 0.0f;
    }
};

// loudness follows the string
struct SynthDynamics {
    float env = 0, ref = 0, level = 0;
    float a_att, a_rel, a_ref;
    void Init(float sr) {
        a_att = 1.0f - expf(-1.0f / (kEnvAttMs * 0.001f * sr));
        a_rel = 1.0f - expf(-1.0f / (kEnvRelMs * 0.001f * sr));
        a_ref = 1.0f - expf(-1.0f / (kEnvRefRelMs * 0.001f * sr));
    }
    inline void Process(float x) {
        const float a = fabsf(x);
        env += (a > env ? a_att : a_rel) * (a - env);
        ref = (env > ref) ? env : ref + a_ref * (env - ref);
        const float r = (ref < kEnvRefMin) ? kEnvRefMin : ref;
        float n = env / r;
        if (n > 1.0f) n = 1.0f;
        level = (n < kEnvFloor) ? 0.0f : n;
    }
    void Reset() { env = ref = level = 0.0f; }
};

// how hard, and when, the strings are picked
struct Touch {
    float fast = 0, slow = 0, hold = 0;
    float a_fatt, a_frel, a_slow, a_hold, inv_span;
    int holdoff = 0, holdoff_len = 0;
    void Init(float sr) {
        a_fatt = 1.0f - expf(-1.0f / (0.5f * 0.001f * sr));
        a_frel = 1.0f - expf(-1.0f / (20.0f * 0.001f * sr));
        a_slow = 1.0f - expf(-1.0f / (40.0f * 0.001f * sr));
        a_hold = 1.0f - expf(-1.0f / (kTouchHoldMs * 0.001f * sr));
        holdoff_len = (int)(kPickHoldoffMs * 0.001f * sr);
        inv_span = 1.0f / logf(kTouchHi / kTouchLo);
    }
    inline bool Process(float x) { // true on the sample a new pick is seen
        const float a = fabsf(x);
        fast += (a > fast ? a_fatt : a_frel) * (a - fast);
        slow += a_slow * (fast - slow);
        hold = (fast > hold) ? fast : hold + a_hold * (fast - hold);
        if (holdoff > 0) {
            holdoff--;
            return false;
        }
        if (fast > kPickRatio * slow + kPickFloor) {
            holdoff = holdoff_len;
            return true;
        }
        return false;
    }
    float Velocity() const { // 0..1, logarithmic between kTouchLo and kTouchHi
        if (hold <= kTouchLo) return 0.0f;
        const float v = logf(hold / kTouchLo) * inv_span;
        return (v > 1.0f) ? 1.0f : v;
    }
    void Reset() {
        fast = slow = hold = 0.0f;
        holdoff = 0;
    }
};

// FM patches: operators numbered as on the chip (1 has the feedback loop)
struct FmOp {
    float mul, cents, lvl, bright, dec, sus;
};
struct FmPatch {
    uint8_t alg, fb, half;
    float trim;
    FmOp op[kFmOps];
};
constexpr int kNumPatches = 6;
const FmPatch kPatches[kNumPatches] = {
    {4, 2, 0, 1.23f, {{14.0f, 0.0f, 0.22f, 1.0f, 0.25f, 0.00f}, {1.0f, 0.0f, 1.00f, 0.0f, 0.00f, 1.00f}, {1.0f, 0.0f, 0.55f, 1.0f, 1.00f, 0.25f}, {1.0f, 4.0f, 1.00f, 0.0f, 0.00f, 1.00f}}},
    {0, 4, 0, 0.80f, {{1.0f, 0.0f, 0.55f, 1.0f, 0.60f, 0.30f}, {3.0f, 0.0f, 0.30f, 1.0f, 0.30f, 0.10f}, {1.0f, 0.0f, 0.70f, 1.0f, 0.80f, 0.35f}, {1.0f, 0.0f, 1.00f, 0.0f, 0.00f, 1.00f}}},
    {3, 4, 0, 0.80f, {{1.0f, 0.0f, 0.55f, 1.0f, 1.00f, 0.60f}, {1.0f, 0.0f, 0.55f, 1.0f, 1.00f, 0.60f}, {2.0f, 3.0f, 0.30f, 1.0f, 0.70f, 0.50f}, {1.0f, 0.0f, 1.00f, 0.0f, 0.00f, 1.00f}}},
    {4, 0, 0, 1.06f, {{7.0f, 0.0f, 0.60f, 1.0f, 1.00f, 0.00f}, {1.0f, 0.0f, 1.00f, 0.0f, 0.00f, 1.00f}, {11.0f, 0.0f, 0.35f, 1.0f, 0.40f, 0.00f}, {4.0f, 5.0f, 0.40f, 0.6f, 1.50f, 0.00f}}},
    {7, 3, 0, 1.62f, {{1.0f, 0.0f, 1.00f, 0.0f, 0.00f, 1.00f}, {2.0f, 2.0f, 0.60f, 0.7f, 0.00f, 1.00f}, {3.0f, -2.0f, 0.40f, 0.9f, 0.00f, 1.00f}, {4.0f, 0.0f, 0.30f, 1.0f, 0.50f, 0.30f}}},
    {4, 4, 1, 0.70f, {{2.0f, 0.0f, 0.75f, 1.0f, 1.00f, 0.30f}, {1.0f, 0.0f, 1.00f, 0.0f, 0.00f, 1.00f}, {1.0f, 0.0f, 0.00f, 1.0f, 0.00f, 1.00f}, {1.0f, 0.0f, 0.00f, 0.0f, 0.00f, 1.00f}}},
};
const uint8_t kFmCarriers[8] = {0x8, 0x8, 0x8, 0x8, 0xA, 0xE, 0xE, 0xF};

inline float fmSin(float ph) {
    const float x = (ph + 8.0f) * (float)kFmTable; // the bias keeps it positive
    int i = (int)x;
    const float f = x - (float)i;
    i &= kFmTable - 1;
    return s_fmSin[i] + f * (s_fmSin[i + 1] - s_fmSin[i]);
}

struct FmVoice {
    float ph[kFmOps], inc[kFmOps], L[kFmOps], Ls[kFmOps];
    float fb1, fb2, fbd, fbds;
    float amp, w, vel, age, glide, sg;
    bool on, steal;
    void Init() {
        for (int o = 0; o < kFmOps; o++) ph[o] = inc[o] = L[o] = Ls[o] = 0.0f;
        fb1 = fb2 = fbd = fbds = 0.0f;
        amp = 0.0f;
        w = 1.0f;
        vel = 0.0f;
        age = 0.0f;
        glide = 110.0f;
        on = false;
        sg = 1.0f;
        steal = false;
    }
    // one sample of the four operators
    inline float Tick(uint8_t alg, bool half) {
        for (int o = 0; o < kFmOps; o++) {
            ph[o] += inc[o];
            if (ph[o] >= 1.0f) ph[o] -= 1.0f;
            Ls[o] += 0.02f * (L[o] - Ls[o]);
        }
        fbds += 0.02f * (fbd - fbds);
        float o1 = fmSin(ph[0] + (fb1 + fb2) * 0.5f * fbds);
        if (half && o1 < 0.0f) o1 = 0.0f;
        fb2 = fb1;
        fb1 = o1;
        const float m1 = o1 * Ls[0];
        float o2, o3, o4;
        switch (alg) {
        case 0:
            o2 = fmSin(ph[1] + m1);
            o3 = fmSin(ph[2] + o2 * Ls[1]);
            o4 = fmSin(ph[3] + o3 * Ls[2]);
            return o4 * Ls[3];
        case 1:
            o2 = fmSin(ph[1]);
            o3 = fmSin(ph[2] + m1 + o2 * Ls[1]);
            o4 = fmSin(ph[3] + o3 * Ls[2]);
            return o4 * Ls[3];
        case 2:
            o2 = fmSin(ph[1]);
            o3 = fmSin(ph[2] + o2 * Ls[1]);
            o4 = fmSin(ph[3] + m1 + o3 * Ls[2]);
            return o4 * Ls[3];
        case 3:
            o2 = fmSin(ph[1] + m1);
            o3 = fmSin(ph[2]);
            o4 = fmSin(ph[3] + o2 * Ls[1] + o3 * Ls[2]);
            return o4 * Ls[3];
        case 4:
            o2 = fmSin(ph[1] + m1);
            o3 = fmSin(ph[2]);
            o4 = fmSin(ph[3] + o3 * Ls[2]);
            return o2 * Ls[1] + o4 * Ls[3];
        case 5:
            o2 = fmSin(ph[1] + m1);
            o3 = fmSin(ph[2] + m1);
            o4 = fmSin(ph[3] + m1);
            return o2 * Ls[1] + o3 * Ls[2] + o4 * Ls[3];
        case 6:
            o2 = fmSin(ph[1] + m1);
            o3 = fmSin(ph[2]);
            o4 = fmSin(ph[3]);
            return o2 * Ls[1] + o3 * Ls[2] + o4 * Ls[3];
        default:
            return m1 + fmSin(ph[1]) * Ls[1] + fmSin(ph[2]) * Ls[2] + fmSin(ph[3]) * Ls[3];
        }
    }
};

// nearest peak to f, or -1. Peaks are in ascending order: a binary search finds the first one in reach (the sketch
// scanned from the first peak, which made the note search cost the peak count cubed: the pedal's CPU peaks).
int PolyFind(const float *pf, int np, float f) {
    float tol = f * kPolyHarmTol;
    const float bin = kPolySr / (float)kPolyN;
    if (tol < bin) tol = bin;
    int lo = 0, hi = np;
    while (lo < hi) {
        const int mid = (lo + hi) >> 1;
        if (pf[mid] < f - tol) lo = mid + 1;
        else hi = mid;
    }
    int best = -1;
    float bd = tol;
    for (int i = lo; i < np; i++) {
        if (pf[i] > f + tol) break;
        const float d = fabsf(pf[i] - f);
        if (d <= bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

void PolyClear() {
    for (int v = 0; v < kVoices; v++) {
        s_polyOn[v] = false;
        s_polyFreq[v] = 110.0f;
        s_polyWeight[v] = 1.0f;
    }
}

// Note Filter: can one hand play the note f together with the notes sounding? If not, the weakest sounding note gives
// way when it is weaker than this one (w: salience relative to the strongest note) and that makes the set playable.
bool Playable(float f, float w) {
    float m[kVoices + 1];
    int idx[kVoices], n = 0;
    for (int v = 0; v < kVoices; v++)
        if (s_polyOn[v]) {
            m[n] = HzToMidi(s_polyFreq[v]);
            idx[n++] = v;
        }
    m[n] = HzToMidi(f);
    if (FretboardPlayable(m, n + 1, kNoteSpan)) return true;
    int wk = -1;
    float ww = 1e9f;
    for (int i = 0; i < n; i++)
        if (s_polyWeight[idx[i]] < ww) {
            ww = s_polyWeight[idx[i]];
            wk = i;
        }
    if (wk < 0 || ww >= w) return false;
    float m2[kVoices + 1];
    int k = 0;
    for (int i = 0; i < n; i++)
        if (i != wk) m2[k++] = m[i];
    m2[k++] = m[n];
    if (!FretboardPlayable(m2, k, kNoteSpan)) return false;
    s_polyOn[idx[wk]] = false;
    return true;
}

static const char *s_patchNames[kNumPatches] = {"E.Piano", "SlapBass", "Brass", "Bell", "Organ", "2-Op"};
} // namespace

struct GuitarFmModule::Impl {
    static constexpr int kCtrlStep = 16;
    // guitar input conditioning: 20 Hz high cut, 18 kHz low cut
    float hp_a, lp_a, lp_b, hp_x1 = 0, hp_y1 = 0, lp_y1 = 0;
    GateDetector gateDet;
    SimpleDcBlock dcGuitar, dcOut;
    float duck_env = 0, a_duck_att = 0, a_duck_rel = 0;
    ConsoleDelay delay;
    HiFiGuitar lane;
    SynthDynamics synthEnv;
    Touch touch;
    FmVoice voice[kVoices];
    // tracker feed (hum high pass, band limit, every 4th sample)
    float p_hx1 = 0, p_hy1 = 0, p_hx2 = 0, p_hy2 = 0, p_l1 = 0, p_l2 = 0, poly_a_hp = 0, poly_b_lp = 1;
    int p_dec = 0;
    OnePole filtOutHp, filtOutLp;
    // published voices (snapshot for the control step)
    bool vOn[kVoices];
    float vF[kVoices], vW[kVoices];
    // staged analysis state: 0 idle, 1..11 FFT stages, 12 peaks, 13 voice hand-out
    int an_stage = 0;
    uint32_t an_last = 0;
    int an_valid = 0, an_np = 0;
    bool an_short = false; // this analysis is the short one (pitch following)
    bool an_fol[kVoices] = {false}; // the note's pitch comes from the short analyses (the long ones leave it)
    float fol_raw[kVoices] = {0};   // the last short analysis's estimate
    float an_pf[kPolyPeaks], an_ps[kPolyPeaks];
    int poly_miss[kVoices] = {0};
    float poly_pend_f[kVoices] = {0};
    int poly_pend_n[kVoices] = {0};
    bool poly_pend_seen[kVoices] = {false};
    // LFOs / arp / flags
    float vibrato_phase = 0, lfo_phase = 0, arp_phase = 0;
    int arp_step = 0;
    bool arp_reset = false, repick = false, last_gate = false;
    // knob smooths (the sketch smooths per 48-sample block; here per 16-sample step, same rate)
    float cKnobSm = 0.007f;
    float synth_vol_sm = 0.5f, guitar_mix_sm = 0.5f, depth_sm = 0.5f, touch_sm = 0.5f, rate_sm = 0.5f, contour_sm = 0.5f;
    float mix_gain = kFmMix, mix_target = kFmMix;
    float os_z[7] = {0};
    // param snapshot
    bool vibratoOn = false, delayOn = false, clean = false, lfoOn = false, arpOn = false, harmonyOn = false;
    bool noteFilter = true;
    float sens = 1.0f; // detection gain (linear)
    int patch = 0;
    uint32_t ctrl = 0;
    // Show Debug timing (daisy::System::GetTick): the slowest block of the last two seconds, % of the block's duration.
    // trk: the tracker analysis's share of it, all: the whole block,
    // stg: the Classic analysis stage of the slowest single stage (0 window, 1-11 FFT, 12 peaks, 13 notes), v: voices
    // sounding in the slowest block
    uint32_t tTrk = 0, tStage = 0;
    int stage = 0;
    float trkMax = 0, allMax = 0, stgMax = 0;
    int stgAt = 0, vAt = 0, tWin = 0;
    float trkShown = 0, allShown = 0;
    int stgShown = 0, vShown = 0;

    void ResetAll() {
        hp_x1 = hp_y1 = lp_y1 = 0;
        gateDet.Reset();
        dcGuitar.Reset();
        dcOut.Reset();
        duck_env = 0;
        delay.Reset();
        lane.Reset();
        synthEnv.Reset();
        touch.Reset();
        for (int v = 0; v < kVoices; v++) voice[v].Init();
        p_hx1 = p_hy1 = p_hx2 = p_hy2 = p_l1 = p_l2 = 0;
        p_dec = 0;
        filtOutHp.set(kFmOutHpHz, 48000.0f);
        filtOutLp.set(kFmOutLpHz, 48000.0f);
        for (int v = 0; v < kVoices; v++) {
            vOn[v] = false;
            vF[v] = 110.0f;
            vW[v] = 1.0f;
            poly_miss[v] = 0;
            poly_pend_f[v] = 0.0f;
            poly_pend_n[v] = 0;
            poly_pend_seen[v] = false;
        }
        an_stage = 0;
        an_last = 0;
        an_short = false;
        for (bool &f : an_fol) f = false;
        an_np = 0;
        vibrato_phase = lfo_phase = arp_phase = 0;
        arp_step = 0;
        arp_reset = repick = last_gate = false;
        mix_gain = kFmMix;
        for (float &z : os_z) z = 0.0f;
        ctrl = 0;
        PolyClear();
        for (int i = 0; i < kPolyN; i++) s_polyRing[i] = 0.0f;
        s_polyWpos = s_polyCount = s_polyOnset = 0;
        s_polyGate = false;
    }
};

static const auto s_metaData = [] {
    std::array<ParameterMetaData, GuitarFmModule::PARAM_COUNT> params{};

    params[GuitarFmModule::DEPTH] = {
        name : "Depth",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 0,
        midiCCMapping : 30,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[GuitarFmModule::GTR_VOL] = {
        name : "Guitar",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 1,
        midiCCMapping : 31,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[GuitarFmModule::TOUCH] = {
        name : "Touch",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 2,
        midiCCMapping : 32,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[GuitarFmModule::RATE] = {
        name : "Rate",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 3,
        midiCCMapping : 33,
        unit : " Hz",
        decimals : 2,
        displayFn : [](float v) { return ParamDisplay::Exp(v, kRateLfoMin, kRateLfoMax); }}; // the LFO lane (tap tempo, LED)
    params[GuitarFmModule::CONTOUR] = {
        name : "Contour",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 4,
        midiCCMapping : 34,
        unit : " ms",
        decimals : 0,
        displayFn : [](float v) { // the decay time as played: it reaches the maximum at kContourHold, then holds
            return v >= kContourHold ? kContourMaxMs : kContourMinMs * powf(kContourMaxMs / kContourMinMs, v / kContourHold);
        }};
    params[GuitarFmModule::SYNTH_VOL] = {
        name : "Synth",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 5,
        midiCCMapping : 35,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[GuitarFmModule::VIBRATO] = {
        name : "Vibrato",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 36};
    params[GuitarFmModule::DELAY] = {
        name : "Delay",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 37};
    params[GuitarFmModule::CLEAN] = {
        name : "Clean",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 38};
    params[GuitarFmModule::PATCH] = {
        name : "Patch",
        valueType : ParameterValueType::Binned,
        valueBinCount : kNumPatches,
        valueBinNames : s_patchNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 39};
    params[GuitarFmModule::LFO_DEPTH] = {
        name : "LFO Depth",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 40};
    params[GuitarFmModule::ARP] = {
        name : "Arp",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 41};
    params[GuitarFmModule::HARMONY] = {
        name : "Harmony",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 42};
    params[GuitarFmModule::SENSITIVITY] = {
        name : "Sensitivity",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = SENS_DEFAULT},
        knobMapping : -1,
        midiCCMapping : 43,
        unit : " dB",
        decimals : 0,
        showSign : true,
        displayFn : [](float v) { return v * kSensMaxDb; }};
    params[GuitarFmModule::NOTE_FILTER] = {
        name : "Note Filter",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 1},
        knobMapping : -1,
        midiCCMapping : 44};

    return params;
}();

GuitarFmModule::GuitarFmModule() : BaseEffectModule(), m(std::make_unique<Impl>()) {
    m_name = "Guitar FM";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

GuitarFmModule::~GuitarFmModule() {
}

void GuitarFmModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    Impl &d = *m;
    d.hp_a = expf(-vpd::kTwoPi * 20.0f / sample_rate);
    d.lp_a = expf(-vpd::kTwoPi * 18000.0f / sample_rate);
    d.lp_b = 1.0f - d.lp_a;
    d.cKnobSm = 1.0f - powf(0.98f, (float)Impl::kCtrlStep / 48.0f);

    for (int i = 0; i < 25; i++) s_semiRatio[i] = powf(2.0f, i / 12.0f);
    for (int i = 0; i <= kFmTable; i++) s_fmSin[i] = sinf(vpd::kTwoPi * (float)i / (float)kFmTable);
    for (int p = 0; p < kNumPatches; p++) { // level each patch by the sum of what its carriers can put out
        float sum = 0.0f;
        for (int o = 0; o < kFmOps; o++)
            if (kFmCarriers[kPatches[p].alg] & (1 << o)) sum += kPatches[p].op[o].lvl;
        s_fmNorm[p] = kPatches[p].trim / (sum > 0.0f ? sum : 1.0f);
    }
    for (int i = 0; i < kPolyN; i++) {
        s_polyRing[i] = 0.0f;
        int r = 0;
        for (int b = 0; b < kPolyLog2N; b++)
            if (i & (1 << b)) r |= 1 << (kPolyLog2N - 1 - b);
        s_polyRev[i] = (uint16_t)r;
    }
    for (int i = 0; i < kPolyN / 2; i++) {
        s_polyCos[i] = cosf(vpd::kTwoPi * (float)i / (float)kPolyN);
        s_polySin[i] = sinf(vpd::kTwoPi * (float)i / (float)kPolyN);
    }
    d.poly_a_hp = expf(-vpd::kTwoPi * kPolyHpHz / sample_rate);
    d.poly_b_lp = 1.0f - expf(-vpd::kTwoPi * kPolyLpHz / sample_rate);
    PolyClear();

    d.gateDet.Init(sample_rate);
    for (int v = 0; v < kVoices; v++) d.voice[v].Init();
    d.dcGuitar.Init(sample_rate);
    d.dcOut.Init(sample_rate);
    d.a_duck_att = 1.0f - expf(-1.0f / (kDuckAttMs * 0.001f * sample_rate));
    d.a_duck_rel = 1.0f - expf(-1.0f / (kDuckRelMs * 0.001f * sample_rate));
    d.delay.Init(sample_rate);
    d.lane.Init(sample_rate);
    d.synthEnv.Init(sample_rate);
    d.touch.Init(sample_rate);
    d.filtOutHp.set(kFmOutHpHz, sample_rate);
    d.filtOutLp.set(kFmOutLpHz, sample_rate);

    d.ctrl = 0;
    ControlStep();
    // start the smooths at their targets, so nothing ramps at boot
    d.synth_vol_sm = GetParameterAsFloat(SYNTH_VOL);
    d.guitar_mix_sm = GetParameterAsFloat(GTR_VOL);
    d.depth_sm = GetParameterAsFloat(DEPTH);
    d.touch_sm = GetParameterAsFloat(TOUCH);
    d.rate_sm = GetParameterAsFloat(RATE);
    d.contour_sm = GetParameterAsFloat(CONTOUR);
}

// The last `valid` samples of the ring, Hann windowed (generated by rotation) and zero padded, into the FFT input
// (bit reversed); the analysis then runs its FFT stages from stage 1.
void GuitarFmModule::WindowIntoFft(int valid) {
    Impl &d = *m;
    // Hann over the valid stretch, generated by rotation
    const int start = (int)s_polyWpos;
    const int skip = kPolyN - valid;
    const float ang = vpd::kTwoPi / (float)valid;
    const float cd = cosf(ang), sd = sinf(ang);
    float cr = 1.0f, sr_ = 0.0f;
    for (int i = 0; i < kPolyN; i++) {
        float v = 0.0f;
        if (i >= skip) {
            v = s_polyRing[(start + i) & (kPolyN - 1)] * (0.5f - 0.5f * cr);
            const float t = cr * cd - sr_ * sd;
            sr_ = sr_ * cd + cr * sd;
            cr = t;
        }
        s_polyRe[s_polyRev[i]] = v;
        s_polyIm[i] = 0.0f;
    }
    d.an_valid = valid;
    d.an_stage = 1;
}

// The short analysis (see kPolyFollowPeriods): each sounding note's pitch from its first partials in it, when they
// are there and within kPolyMatch of where the note was.
void GuitarFmModule::FollowPitch() {
    Impl &d = *m;
    const float *pf = d.an_pf, *ps = d.an_ps;
    const int np = d.an_np;
    for (int v = 0; v < kVoices; v++) {
        if (!s_polyOn[v]) continue;
        const float f = s_polyFreq[v];
        if ((float)d.an_valid * f < kPolyFollowPeriods * kPolySr) continue;
        float fa = 0.0f, fw = 0.0f;
        for (int h = 1; h <= 4 && f * (float)h <= kPolyTopHz; h++) {
            const int ix = PolyFind(pf, np, f * (float)h);
            if (ix >= 0) {
                fa += ps[ix] * pf[ix] / (float)h;
                fw += ps[ix];
            }
        }
        if (fw <= 0.0f) continue;
        const float raw = fa / fw, r = raw > f ? raw / f : f / raw;
        if (r >= kPolyMatch) continue;
        // the mean of this estimate and the last: a short window does not resolve hum from the low notes, and the
        // analyses come about every half hum period, so the estimates swing on alternate analyses (it cancels that)
        const float last = d.an_fol[v] ? d.fol_raw[v] : raw;
        d.fol_raw[v] = raw;
        s_polyFreq[v] = 0.5f * (raw + last);
        d.an_fol[v] = true;
    }
}

// One stage of the tracker analysis per call: 0 = maybe start (window into the FFT input),
// 1..kPolyLog2N = one FFT butterfly stage each, then peaks, then the voice hand-out.
void GuitarFmModule::AnalysisStep() {
    Impl &d = *m;
    if (d.an_stage == 0) {
        int follow = 0; // window length of the short analysis, 0 = none due
        if (d.an_short) {
            d.an_short = false;
            const uint32_t since = s_polyCount - s_polyOnset;
            float fLow = 0.0f;
            for (int v = 0; v < kVoices; v++)
                if (s_polyOn[v] && (fLow == 0.0f || s_polyFreq[v] < fLow)) fLow = s_polyFreq[v];
            if (s_polyGate && fLow > 0.0f && since >= (uint32_t)kPolySettle) {
                follow = (int)(kPolyFollowPeriods * kPolySr / fLow) + 1; // rounded up: FollowPitch needs the full periods
                if (follow < kPolyMinWin) follow = kPolyMinWin;
                if (follow > (int)since) follow = (int)since; // not from before the pick
                if (follow >= kPolyN) follow = 0;              // as long as the long one: nothing to gain
            }
        }
        if (follow > 0) {
            d.an_short = true;
            WindowIntoFft(follow);
            return;
        }
        if ((uint32_t)(s_polyCount - d.an_last) < (uint32_t)kPolyHop) return;
        d.an_last = s_polyCount;
        if (!s_polyGate) {
            PolyClear();
            for (int v = 0; v < kVoices; v++) {
                d.poly_miss[v] = 0;
                d.poly_pend_n[v] = 0;
                d.poly_pend_f[v] = 0.0f;
            }
            return;
        }
        // only look at what has been played since the gate opened
        const uint32_t since = s_polyCount - s_polyOnset;
        if (since < (uint32_t)kPolyMinWin) return;
        const int valid = (since > (uint32_t)kPolyN) ? kPolyN : (int)since;
        WindowIntoFft(valid);
        return;
    }
    if (d.an_stage <= kPolyLog2N) { // one butterfly stage: len = 1 << stage
        const int len = 1 << d.an_stage, step = kPolyN >> d.an_stage, half = len >> 1;
        for (int i = 0; i < kPolyN; i += len) {
            for (int j = 0, k = 0; j < half; j++, k += step) {
                const float wr = s_polyCos[k], wi = -s_polySin[k];
                const int a = i + j, b = a + half;
                const float vr = s_polyRe[b] * wr - s_polyIm[b] * wi;
                const float vi = s_polyRe[b] * wi + s_polyIm[b] * wr;
                s_polyRe[b] = s_polyRe[a] - vr;
                s_polyIm[b] = s_polyIm[a] - vi;
                s_polyRe[a] += vr;
                s_polyIm[a] += vi;
            }
        }
        d.an_stage++;
        return;
    }
    if (d.an_stage == kPolyLog2N + 1) { // magnitudes, then peaks interpolated on the log magnitude
        const float bin = kPolySr / (float)kPolyN;
        const int k_lo = (int)(0.9f * kPolyFmin / bin);
        const int k_hi = (int)(kPolyTopHz / bin);
        const float norm = 4.0f / (float)d.an_valid;
        float mx = 0.0f;
        for (int k = 0; k <= k_hi + 1; k++) {
            const float mm = sqrtf(s_polyRe[k] * s_polyRe[k] + s_polyIm[k] * s_polyIm[k]) * norm;
            s_polyRe[k] = mm;
            if (k >= k_lo && mm > mx) mx = mm;
        }
        float thr = mx * kPolyPeakRel;
        if (thr < kPolyPeakAbs) thr = kPolyPeakAbs;
        int np = 0;
        for (int k = (k_lo < 1 ? 1 : k_lo); k <= k_hi && np < kPolyPeaks; k++) {
            const float mm = s_polyRe[k];
            if (mm < thr || mm <= s_polyRe[k - 1] || mm < s_polyRe[k + 1]) continue;
            const float al = logf(s_polyRe[k - 1] + 1e-12f), be = logf(mm), ga = logf(s_polyRe[k + 1] + 1e-12f);
            const float den = al - 2.0f * be + ga;
            float p = (den != 0.0f) ? 0.5f * (al - ga) / den : 0.0f;
            if (p > 0.5f) p = 0.5f;
            if (p < -0.5f) p = -0.5f;
            d.an_pf[np] = ((float)k + p) * bin;
            d.an_ps[np] = sqrtf(mm); // compressed, so weak strings still count
            np++;
        }
        d.an_np = np;
        d.an_stage++;
        return;
    }
    if (d.an_short) { // the short analysis: pitch following only
        FollowPitch();
        d.an_short = false;
        d.an_stage = 0;
        return;
    }
    // last stage: candidate notes (partials struck out as they are taken), then hand them to the voices
    const float *pf = d.an_pf;
    float *ps = d.an_ps;
    const int np = d.an_np;
    float nf[kVoices] = {0}, ns[kVoices] = {0};
    int nn = 0;
    // the peak of each candidate's partials, looked up once: between the rounds only the strengths change
    int8_t hix[kPolyPeaks][kPolyHarms];
    int8_t hn[kPolyPeaks];
    for (int cnd = 0; cnd < np; cnd++) {
        int h = 1;
        for (; h <= kPolyHarms; h++) {
            const float fh = pf[cnd] * (float)h;
            if (fh > kPolyTopHz) break;
            hix[cnd][h - 1] = (int8_t)PolyFind(pf, np, fh);
        }
        hn[cnd] = (int8_t)(h - 1);
    }
    while (nn < kVoices) {
        int best = -1;
        float bs = 0.0f;
        for (int cnd = 0; cnd < np; cnd++) {
            if (ps[cnd] <= 0.0f || pf[cnd] < kPolyFmin) continue;
            if (pf[cnd] > kPolyFmax) break;
            float sum = 0.0f;
            for (int h = 0; h < hn[cnd]; h++) {
                const int ix = hix[cnd][h];
                if (ix >= 0) sum += ps[ix];
            }
            if (sum > bs) {
                bs = sum;
                best = cnd;
            }
        }
        if (best < 0) break;
        if (nn > 0 && bs < kPolyKeepRel * ns[0]) break;
        if (nn > 0 && bs < kPolyNoteRel * ns[0]) {
            // too weak to start a voice, but enough to keep one that is already sounding
            bool held = false;
            for (int v = 0; v < kVoices && !held; v++) {
                if (!s_polyOn[v]) continue;
                const float fv = s_polyFreq[v];
                const float r = pf[best] > fv ? pf[best] / fv : fv / pf[best];
                if (r < kPolyMatch) held = true;
            }
            if (!held) {
                ps[best] = 0.0f;
                continue;
            }
        }
        // pitch from the first three partials; the fundamental alone is coarse down low
        const float f0 = pf[best];
        float fw = 0.0f, fa = 0.0f;
        for (int h = 1; h <= 3; h++) {
            const int ix = PolyFind(pf, np, f0 * (float)h);
            if (ix >= 0 && ps[ix] > 0.0f) {
                fa += ps[ix] * pf[ix] / (float)h;
                fw += ps[ix];
            }
        }
        nf[nn] = (fw > 0.0f) ? fa / fw : f0;
        ns[nn] = bs;
        nn++;
        for (int h = 1; f0 * (float)h <= kPolyTopHz; h++) {
            const int ix = PolyFind(pf, np, f0 * (float)h);
            if (ix >= 0) ps[ix] = 0.0f;
        }
    }
    // hand the notes to the voices
    bool used[kVoices];
    for (int n = 0; n < kVoices; n++) {
        used[n] = false;
        d.poly_pend_seen[n] = false;
    }
    for (int v = 0; v < kVoices; v++) {
        if (!s_polyOn[v]) continue;
        const float fv = s_polyFreq[v];
        int hit = -1;
        float bd = kPolyMatch;
        for (int n = 0; n < nn; n++) {
            if (used[n]) continue;
            const float r = nf[n] > fv ? nf[n] / fv : fv / nf[n];
            if (r < bd) {
                bd = r;
                hit = n;
            }
        }
        if (hit >= 0) {
            used[hit] = true;
            const float w = ns[hit] / ns[0];
            if (d.an_valid >= kPolySettle && !d.an_fol[v]) s_polyFreq[v] = nf[hit];
            s_polyWeight[v] = (w < kPolyWeightMin) ? kPolyWeightMin : (w > 1.0f ? 1.0f : w);
            d.poly_miss[v] = 0;
        } else {
            bool partial = false;
            for (int n = 0; n < nn && !partial; n++) {
                const float r = fv / nf[n];
                const int h = (int)(r + 0.5f);
                if (h >= 2 && h <= kPolyHarms && fabsf(r - (float)h) < kPolyHarmTol * (float)h) partial = true;
            }
            if (partial || ++d.poly_miss[v] > kPolyRelease) s_polyOn[v] = false;
        }
    }
    for (int n = 0; n < nn; n++) {
        if (used[n]) continue;
        bool partial = false;
        for (int mm = 0; mm < nn && !partial; mm++) {
            if (mm == n || nf[mm] >= nf[n]) continue;
            const float r = nf[n] / nf[mm];
            const int h = (int)(r + 0.5f);
            const float tol = kPolyHarmTol * (float)h + 0.5f * kPolySr / (float)d.an_valid / nf[mm];
            if (h >= 2 && h <= kPolyHarms && fabsf(r - (float)h) < tol) partial = true;
        }
        if (partial) continue;
        int slot = -1, empty = -1;
        for (int q = 0; q < kVoices; q++) {
            if (d.poly_pend_n[q] == 0) {
                if (empty < 0) empty = q;
                continue;
            }
            const float r = nf[n] > d.poly_pend_f[q] ? nf[n] / d.poly_pend_f[q] : d.poly_pend_f[q] / nf[n];
            if (r < kPolyMatch && !d.poly_pend_seen[q]) {
                slot = q;
                break;
            }
        }
        if (slot < 0) {
            if (empty < 0) continue;
            slot = empty;
            d.poly_pend_n[slot] = 0;
        }
        d.poly_pend_f[slot] = nf[n];
        d.poly_pend_seen[slot] = true;
        if (++d.poly_pend_n[slot] >= kPolyConfirm && d.noteFilter && !Playable(nf[n], ns[n] / ns[0])) {
            d.poly_pend_n[slot] = 0; // no hand plays this with the notes sounding: a partial of the attack, most likely
            continue;
        }
        if (d.poly_pend_n[slot] >= kPolyConfirm) {
            // the free voice that has faded furthest, so a new note rarely cuts off one still ringing
            int pick = -1;
            float quiet = 1e9f;
            for (int q = 0; q < kVoices; q++)
                if (!s_polyOn[q] && d.voice[q].amp < quiet) {
                    quiet = d.voice[q].amp;
                    pick = q;
                }
            if (pick >= 0) {
                const float w = ns[n] / ns[0];
                s_polyFreq[pick] = nf[n];
                s_polyWeight[pick] = (w < kPolyWeightMin) ? kPolyWeightMin : (w > 1.0f ? 1.0f : w);
                d.poly_miss[pick] = 0;
                s_polyOn[pick] = true;
                d.an_fol[pick] = false;
            }
            d.poly_pend_n[slot] = 0;
        }
    }
    for (int q = 0; q < kVoices; q++)
        if (!d.poly_pend_seen[q]) d.poly_pend_n[q] = 0;
    d.an_stage = 0;
    d.an_short = true; // a short analysis next, if notes sound (see stage 0)
}

// Once per kCtrlStep samples: smooth the knobs, snapshot the tracker's voices, run the LFOs / arp and
// the voice key-on + operator levels, and advance the tracker analysis by one stage. Keyed on a
// sample counter, not on the call, so the block and per-sample paths stay identical.
void GuitarFmModule::ControlStep() {
    Impl &d = *m;
    const float sr = GetSampleRate();
    const float blk_s = (float)Impl::kCtrlStep / sr;
    vpd::Fonepole(d.synth_vol_sm, GetParameterAsFloat(SYNTH_VOL), d.cKnobSm);
    vpd::Fonepole(d.guitar_mix_sm, GetParameterAsFloat(GTR_VOL), d.cKnobSm);
    vpd::Fonepole(d.depth_sm, GetParameterAsFloat(DEPTH), d.cKnobSm);
    vpd::Fonepole(d.touch_sm, GetParameterAsFloat(TOUCH), d.cKnobSm);
    vpd::Fonepole(d.rate_sm, GetParameterAsFloat(RATE), d.cKnobSm);
    vpd::Fonepole(d.contour_sm, GetParameterAsFloat(CONTOUR), d.cKnobSm);
    d.vibratoOn = GetParameterAsBool(VIBRATO);
    d.delayOn = GetParameterAsBool(DELAY);
    d.clean = GetParameterAsBool(CLEAN);
    d.lfoOn = GetParameterAsBool(LFO_DEPTH);
    d.harmonyOn = GetParameterAsBool(HARMONY);
    d.sens = powf(10.0f, GetParameterAsFloat(SENSITIVITY) * kSensMaxDb / 20.0f);
    d.noteFilter = GetParameterAsBool(NOTE_FILTER);
    d.arpOn = GetParameterAsBool(ARP) && !d.harmonyOn; // as in the sketch: the arp is off while harmony is on
    d.patch = GetParameterAsBinnedValue(PATCH) - 1;
    if (d.patch < 0) d.patch = 0;
    if (d.patch >= kNumPatches) d.patch = kNumPatches - 1;
    d.delay.active = d.delayOn;
    d.lane.lead = !d.clean;

    const int stage = d.an_stage;
    const uint32_t t0 = daisy::System::GetTick();
    AnalysisStep();
    const uint32_t dt = daisy::System::GetTick() - t0;
    d.tTrk += dt;
    if (dt > d.tStage) d.tStage = dt, d.stage = stage;

    // snapshot the tracker's voices for this step, lowest pitch first
    float tf[kVoices], tw[kVoices];
    bool ton[kVoices];
    int order[kVoices];
    int na = 0;
    for (int v = 0; v < kVoices; v++) {
        ton[v] = s_polyOn[v];
        tf[v] = s_polyFreq[v];
        tw[v] = s_polyWeight[v];
        d.vOn[v] = ton[v];
        d.vF[v] = tf[v];
        d.vW[v] = tw[v];
        order[v] = 0;
    }
    for (int v = 0; v < kVoices; v++) {
        if (!ton[v]) continue;
        int k = na++;
        while (k > 0 && tf[order[k - 1]] > tf[v]) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = v;
    }

    // LFOs and arp
    d.vibrato_phase += RateMap(d.rate_sm, kRateVibMin, kRateVibMax) * blk_s;
    if (d.vibrato_phase >= 1.0f) d.vibrato_phase -= 1.0f;
    float vib = 1.0f;
    if (d.vibratoOn) {
        const float tri = (d.vibrato_phase < 0.5f) ? 4.0f * d.vibrato_phase - 1.0f : 3.0f - 4.0f * d.vibrato_phase;
        vib = 1.0f + kVibDepth * tri;
    }
    d.lfo_phase += RateMap(d.rate_sm, kRateLfoMin, kRateLfoMax) * blk_s;
    if (d.lfo_phase >= 1.0f) d.lfo_phase -= 1.0f;
    float lfo_depth = 1.0f;
    if (d.lfoOn) {
        const float s = sinf(d.lfo_phase * vpd::kTwoPi);
        lfo_depth = kLfoDepthFloor + (1.0f - kLfoDepthFloor) * 0.5f * (1.0f + s);
    }
    const bool arp_chord = d.arpOn && na > 1; // cycle the held notes
    const int arp_len = arp_chord ? na : kArpSteps;
    if (d.arpOn) {
        if (d.arp_reset) {
            d.arp_step = 0;
            d.arp_phase = 0.0f;
        }
        d.arp_phase += RateMap(d.rate_sm, kRateArpMin, kRateArpMax) * blk_s;
        if (d.arp_phase >= 1.0f) {
            d.arp_phase -= 1.0f;
            d.arp_step++;
        }
        if (d.arp_step >= arp_len) d.arp_step = 0;
    }
    d.arp_reset = false;

    float pitch_mul = vib * (d.harmonyOn ? s_semiRatio[kHarmonySemitones] : 1.0f);
    if (d.arpOn && !arp_chord) pitch_mul *= s_semiRatio[kArpPattern[d.arp_step]];

    // operator levels
    const FmPatch &P = kPatches[d.patch];
    const float depth = d.depth_sm * sqrtf(d.depth_sm); // finer at the bottom
    const bool hold = d.contour_sm >= kContourHold;
    const float tau = 0.001f * kContourMinMs * powf(kContourMaxMs / kContourMinMs, d.contour_sm / kContourHold);
    const float vel_now = d.touch.Velocity();
    const float fb_max = (P.fb > 0) ? kFmFbMax * powf(2.0f, (float)P.fb - 7.0f) : 0.0f;
    const uint8_t carriers = kFmCarriers[P.alg];
    const float osr = sr * 2.0f; // FM_OVERSAMPLE = 2

    for (int v = 0; v < kVoices; v++) {
        FmVoice &V = d.voice[v];
        if (ton[v]) {
            if (!V.on) {
                // key on: phases restart, as on the chip. A voice still sounding its last note fades
                // out first (kFmStealMs), so the restart can't click.
                if (V.steal && V.sg <= 0.0f) {
                    V.amp = 0.0f;
                    V.sg = 1.0f;
                    V.steal = false;
                }
                if (V.amp > kFmSilent) V.steal = true;
                else {
                    V.on = true;
                    V.steal = false;
                    V.sg = 1.0f;
                    V.amp = 0.0f;
                    V.age = 0.0f;
                    V.vel = 0.0f;
                    V.fb1 = V.fb2 = 0.0f;
                    for (int o = 0; o < kFmOps; o++) V.ph[o] = 0.0f;
                }
            } else if (d.repick) { // same note struck again
                V.age = 0.0f;
                V.vel = 0.0f;
            }
        }
        if (ton[v] && V.on) {
            V.glide = tf[v];
            V.w = (arp_chord && v != order[d.arp_step]) ? 0.0f : tw[v];
            if (V.age < kTouchCaptureMs * 0.001f) {
                const float vl = vel_now * tw[v];
                if (vl > V.vel) V.vel = vl;
            }
            V.age += blk_s;
        } else {
            V.on = false;
            if (!ton[v]) V.steal = false;
            if (V.amp < 0.0001f) continue;
        }

        const float f = V.glide * pitch_mul;
        // depth for this note: A1, scaled by how hard it was picked (A3)
        const float t = kTouchFloor + (1.0f - kTouchFloor) * V.vel * sqrtf(V.vel);
        const float B = depth * ((1.0f - d.touch_sm) + d.touch_sm * t) * lfo_depth;
        for (int o = 0; o < kFmOps; o++) {
            const FmOp &op = P.op[o];
            V.inc[o] = f * op.mul * (1.0f + op.cents * 0.00057779f) / osr;
            float e = 1.0f;
            if (!hold && op.dec > 0.0f) e = op.sus + (1.0f - op.sus) * expf(-V.age / (tau * op.dec));
            const float Bo = B * e;
            if (carriers & (1 << o)) V.L[o] = op.lvl * (1.0f - op.bright + op.bright * Bo);
            else V.L[o] = op.lvl * Bo * kFmIndexMax;
            if (o == 0) V.fbd = fb_max * (0.25f + 0.75f * Bo);
        }
    }
    d.repick = false;
    d.mix_target = ((na > 1 && !arp_chord) ? kFmMix / sqrtf((float)na) : kFmMix) * s_fmNorm[d.patch];
}

void GuitarFmModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    Impl &d = *m;
    const float sr = GetSampleRate();
    const float a_vatt = 1.0f - expf(-1.0f / (kFmAmpAttMs * 0.001f * sr));
    const float a_vrel = 1.0f - expf(-1.0f / (kFmAmpRelMs * 0.001f * sr));
    const float steal_step = 1.0f / (kFmStealMs * 0.001f * sr);
    const uint32_t tBlock = daisy::System::GetTick();
    d.tTrk = d.tStage = 0;
    for (size_t i = 0; i < n; i++) {
        if ((d.ctrl & (Impl::kCtrlStep - 1)) == 0) ControlStep();
        d.ctrl++;
        const FmPatch &P = kPatches[d.patch]; // after ControlStep: a patch change applies from this sample
        const bool p_half = (P.half != 0);

        const float x = 0.5f * (inL[i] + inR[i]) * 2.0f; // mono, the sketch's input gain
        const float y_hp = d.hp_a * (d.hp_y1 + x - d.hp_x1);
        d.hp_x1 = x;
        d.hp_y1 = y_hp;
        const float y_lp = d.lp_b * y_hp + d.lp_a * d.lp_y1;
        d.lp_y1 = y_lp;

        const float y_det = y_lp * d.sens; // what the detection sees (Sensitivity)
        const bool gate = d.gateDet.Process(y_det);
        const bool onset = gate && !d.last_gate;
        d.last_gate = gate;

        // feed the tracker: hum high pass, band limit, every 4th sample
        const float h1 = d.poly_a_hp * (d.p_hy1 + y_det - d.p_hx1);
        d.p_hx1 = y_det;
        d.p_hy1 = h1;
        const float h2 = d.poly_a_hp * (d.p_hy2 + h1 - d.p_hx2);
        d.p_hx2 = h1;
        d.p_hy2 = h2;
        d.p_l1 += d.poly_b_lp * (h2 - d.p_l1);
        d.p_l2 += d.poly_b_lp * (d.p_l1 - d.p_l2);
        if (onset) s_polyOnset = s_polyCount;
        if (++d.p_dec >= kPolyDec) {
            d.p_dec = 0;
            const int w = (int)s_polyWpos;
            s_polyRing[w] = d.p_l2;
            s_polyWpos = (w + 1) & (kPolyN - 1);
            s_polyCount = s_polyCount + 1;
        }
        s_polyGate = gate;

        d.synthEnv.Process(y_det);
        if (d.touch.Process(y_det) && gate) {
            d.repick = true;
            s_polyOnset = s_polyCount; // the tracker reads only what was played since this pick
        }
        if (onset) d.arp_reset = true;
        const float lvl = d.synthEnv.level;

        // FM voices
        float vamp[kVoices];
        for (int v = 0; v < kVoices; v++) {
            FmVoice &V = d.voice[v];
            const float tgt = V.on ? lvl * V.w : 0.0f;
            if (tgt <= 0.0f && V.amp < 0.0001f) V.amp = 0.0f;
            else V.amp += (tgt > V.amp ? a_vatt : a_vrel) * (tgt - V.amp);
            if (V.steal && V.sg > 0.0f) {
                V.sg -= steal_step;
                if (V.sg < 0.0f) V.sg = 0.0f;
            }
            vamp[v] = V.amp * V.sg;
        }
        // two operator ticks per output sample, then a half-band filter takes the top octave off
        float bus = 0.0f;
        for (int k = 0; k < 2; k++) {
            float s = 0.0f;
            for (int v = 0; v < kVoices; v++)
                if (vamp[v] > 0.0f) s += d.voice[v].Tick(P.alg, p_half) * vamp[v];
            for (int j = 6; j > 0; j--) d.os_z[j] = d.os_z[j - 1];
            d.os_z[0] = s;
        }
        bus = (9.0f * (d.os_z[2] + d.os_z[4]) - (d.os_z[0] + d.os_z[6])) * (1.0f / 32.0f) + 0.5f * d.os_z[3];
        d.mix_gain += 0.002f * (d.mix_target - d.mix_gain);
        bus = d.filtOutHp.processHP(bus * d.mix_gain);
        bus = d.filtOutLp.processLP(bus);
        const float synth_out = bus * d.synth_vol_sm * kSynthTrim;

        float guitar_lane = 0.0f;
        if (d.guitar_mix_sm > 0.001f) {
            guitar_lane = d.lane.Process(y_lp);
            guitar_lane = d.dcGuitar.Process(guitar_lane);
            // sidechain: the lane steps back while the synth speaks
            const float sc = fabsf(synth_out);
            d.duck_env += (sc > d.duck_env ? d.a_duck_att : d.a_duck_rel) * (sc - d.duck_env);
            guitar_lane *= 1.0f / (1.0f + kDuckAmount * d.duck_env);
        }

        float final_mix = synth_out + guitar_lane * d.guitar_mix_sm;
        final_mix = d.delay.Process(final_mix);
        final_mix = d.dcOut.Process(final_mix);
        final_mix = fastTanh(final_mix);
        if (m_clearing) { // one sample's share of clearing the delay line (the reads above see zeros)
            for (uint32_t k = 0; k < kClearPerSample && m_clearPos < kDelayBufSize; k++, m_clearPos++) s_delayBuf[m_clearPos] = 0.0f;
            if (m_clearPos >= kDelayBufSize) m_clearing = false;
        }
        outL[i] = final_mix;
        outR[i] = final_mix;
    }
    // timing for Show Debug
    const float pct = 100.0f * sr / ((float)daisy::System::GetTickFreq() * (float)(n > 0 ? n : 1));
    const float all = (float)(daisy::System::GetTick() - tBlock) * pct, trk = (float)d.tTrk * pct, stg = (float)d.tStage * pct;
    if (all > d.allMax) {
        d.allMax = all;
        int nv = 0;
        for (int v = 0; v < kVoices; v++) nv += d.voice[v].amp > 0.0f;
        d.vAt = nv;
    }
    if (trk > d.trkMax) d.trkMax = trk;
    if (stg > d.stgMax) d.stgMax = stg, d.stgAt = d.stage;
    d.tWin += (int)n;
    if (d.tWin >= 2 * (int)sr) {
        d.tWin = 0;
        d.trkShown = d.trkMax, d.allShown = d.allMax, d.stgShown = d.stgAt, d.vShown = d.vAt;
        d.trkMax = d.allMax = d.stgMax = 0.0f;
    }
}

void GuitarFmModule::GetDebugText(char *buffer, size_t size) const {
    const Impl &d = *m;
    snprintf(buffer, size, "trk%d all%d\nstg%d v%d", (int)(d.trkShown + 0.5f), (int)(d.allShown + 0.5f), d.stgShown, d.vShown);
}

void GuitarFmModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void GuitarFmModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void GuitarFmModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void GuitarFmModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

// Switching the synth on starts from silence: the delay line still holds what was played the last time
// it was on. Not while the tail is still ringing out (Trails).
void GuitarFmModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        m->ResetAll();
        m->filtOutHp.set(kFmOutHpHz, GetSampleRate());
        m->filtOutLp.set(kFmOutLpHz, GetSampleRate());
        m_clearing = true;
        m_clearPos = 0;
    }
}

// The left footswitch taps the tempo: one cycle of the LFO lane per beat (the vibrato and arp lanes
// follow the same Rate knob in their own ranges).
void GuitarFmModule::SetTempo(uint32_t bpm) {
    SetParameterAsMagnitude(RATE, vpd::RateParamFromHz((float)bpm / 60.0f, kRateLfoMin, kRateLfoMax));
}

float GuitarFmModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    // the left LED follows the LFO lane (one swell per cycle, once per beat after a tap)
    return led_id == 1 ? vpd::SweepLed(value, 0.5f + 0.5f * sinf(m->lfo_phase * vpd::kTwoPi)) : value;
}
