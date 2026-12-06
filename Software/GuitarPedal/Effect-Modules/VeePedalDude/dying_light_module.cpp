// Dying Light: port of DyingLight by VeePedalDude (https://github.com/VeePedalDude/CompletedFX,
// MIT). Spectral flanger: 16 FFT zones, each swept by its own firefly comb (Kuramoto or Flash
// swarm sync), pitch lock, clean bass lane, flock drive. The frame work is spread over 48-sample
// steps so no call runs long; keyed on a sample counter so block and per-sample paths match.
#include "dying_light_module.h"
#include "vpd_common.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -65.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kZoneLowHz = 100.0f, kZoneHighHz = 12000.0f;
constexpr float kRateMinHz = 0.03f, kRateMaxHz = 5.0f, kSpreadMax = 0.6f, kCouplingMax = 2.0f;
constexpr float kSyncMinPullHz = 0.25f, kFlashPullMax = 0.025f, kFlashShape = 3.0f, kFlashDecay = 0.35f, kFlashRiseMs = 40.0f;
constexpr float kSyncLedLevel = 0.7f;
constexpr float kManualMinMs = 0.3f, kManualMaxMs = 6.0f, kCombMinMs = 0.1f, kCombMaxMs = 10.0f, kCombTailMax = 0.94f;
constexpr float kPhaseNotchesMin = 1.0f, kPhaseNotchesMax = 6.0f, kPhaseCentreHz = 700.0f, kPhaseCornerMaxHz = 9000.0f, kPhaseOrderMax = 3.0f;
constexpr float kWidthNarrowOct = 2.0f, kWidthWideOct = 4.0f, kResonanceMax = 8.0f;
constexpr float kLevelMatchMs = 250.0f, kLevelMatchMaxDb = 12.0f, kBassKeepHz = 120.0f;
constexpr float kTransientJumpDb = 8.0f, kTransientKeep = 0.15f, kSweepSlewOctS = 6.0f;
constexpr int kDelayEasePasses = 4;
constexpr float kModeFadeMs = 60.0f;
constexpr float kPitchMinHz = 70.0f, kPitchMaxHz = 1000.0f, kPitchConfidence = 0.6f, kPitchGlideMs = 60.0f;
constexpr float kDriveDb = 9.0f, kFlockDriveDb = 6.0f, kDriveLowSplitHz = 400.0f, kDriveHighSplitHz = 2500.0f;
constexpr float kDriveLowTrimDb = -6.0f, kDriveWarmth = 0.15f, kDriveFizzHz = 7000.0f, kDriveMix = 1.0f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f;

constexpr int kFrame = 512, kFftSize = 1024, kHalf = kFftSize / 2, kHop = 256, kBins = kHalf + 1, kZones = 16;
constexpr int kFrameStages = 4, kOutRing = 2048;
constexpr int kPitchDown = 4, kPitchBuf = 1024, kPitchWin = 512, kPitchLagsPerBlock = 6;

float RateHz(float k) { return kRateMinHz * powf(kRateMaxHz / kRateMinHz, k); }
float SpreadAmount(float k) { return kSpreadMax * k; }
float ManualMs(float k) { return kManualMinMs * powf(kManualMaxMs / kManualMinMs, k); }
float Stages(float k) { return 2.0f * (kPhaseNotchesMin + (kPhaseNotchesMax - kPhaseNotchesMin) * k); }
float Order(float k) { return 1.0f + (kResonanceMax - 1.0f) * k * k * k; }
float DepthAmount(float k) { return 1.0f - (1.0f - k) * (1.0f - k); }
float CentreMs(float ms, float width_oct) {
    const float half = exp2f(0.5f * width_oct);
    return vpd::Clamp(ms, kCombMinMs * half, kCombMaxMs / half);
}
float LockedMs(float manual_ms, float period_ms) { return period_ms / exp2f(roundf(log2f(period_ms / manual_ms))); }

// fast approximation for the per-bin mask
float FastCos(float x) {
    x = x * (1.0f / vpd::kTwoPi);
    x -= floorf(x + 0.5f);
    const float a = fabsf(x);
    const float t = a < 0.25f ? a : 0.5f - a;
    const float t2 = t * t;
    const float c = 1.0f + t2 * (-19.7392088f + t2 * (64.9393940f + t2 * (-85.4568172f + t2 * 60.2446432f)));
    return a < 0.25f ? c : -c;
}

// 1 FFT: a real-input FFT built on a half-size complex radix-2
struct RealFft {
    float c_m[kHalf / 2], s_m[kHalf / 2], c_n[kHalf + 1], s_n[kHalf + 1], zr[kHalf], zi[kHalf];
    uint16_t rev[kHalf];
    void Init() {
        for (int k = 0; k < kHalf / 2; k++) {
            c_m[k] = cosf(vpd::kTwoPi * k / kHalf);
            s_m[k] = sinf(vpd::kTwoPi * k / kHalf);
        }
        for (int k = 0; k <= kHalf; k++) {
            c_n[k] = cosf(vpd::kTwoPi * k / kFftSize);
            s_n[k] = sinf(vpd::kTwoPi * k / kFftSize);
        }
        for (int i = 0; i < kHalf; i++) {
            int r = 0;
            for (int b = 1, v = i; b < kHalf; b <<= 1, v >>= 1) r = (r << 1) | (v & 1);
            rev[i] = (uint16_t)r;
        }
    }
    void Complex() {
        for (int i = 0; i < kHalf; i++) {
            const int j = rev[i];
            if (j > i) {
                float t = zr[i];
                zr[i] = zr[j];
                zr[j] = t;
                t = zi[i];
                zi[i] = zi[j];
                zi[j] = t;
            }
        }
        for (int i = 0; i < kHalf; i += 2) {
            const float ar = zr[i], ai = zi[i], br = zr[i + 1], bi = zi[i + 1];
            zr[i] = ar + br;
            zi[i] = ai + bi;
            zr[i + 1] = ar - br;
            zi[i + 1] = ai - bi;
        }
        for (int len = 4; len <= kHalf; len <<= 1) {
            const int half = len >> 1, step = kHalf / len;
            for (int k = 0; k < half; k++) {
                const float wr = c_m[k * step], wi = -s_m[k * step];
                for (int a = k; a < kHalf; a += len) {
                    const int b = a + half;
                    const float ar = zr[a], ai = zi[a], br = zr[b], bi = zi[b];
                    const float tr = br * wr - bi * wi, ti = br * wi + bi * wr;
                    zr[a] = ar + tr;
                    zi[a] = ai + ti;
                    zr[b] = ar - tr;
                    zi[b] = ai - ti;
                }
            }
        }
    }
    void Forward(const float *x, float *re, float *im) {
        for (int n = 0; n < kHalf; n++) {
            zr[n] = x[2 * n];
            zi[n] = x[2 * n + 1];
        }
        Complex();
        for (int k = 0; k <= kHalf; k++) {
            const int a = k & (kHalf - 1), b = (kHalf - k) & (kHalf - 1);
            const float er = 0.5f * (zr[a] + zr[b]), ei = 0.5f * (zi[a] - zi[b]);
            const float dr = 0.5f * (zr[a] - zr[b]), di = 0.5f * (zi[a] + zi[b]);
            const float wr = c_n[k], wi = -s_n[k];
            re[k] = er + wr * di + wi * dr;
            im[k] = ei - wr * dr + wi * di;
        }
    }
    void Inverse(const float *re, const float *im, float *x) {
        for (int k = 0; k < kHalf; k++) {
            const int b = kHalf - k;
            const float er = 0.5f * (re[k] + re[b]), ei = 0.5f * (im[k] - im[b]);
            const float dr = 0.5f * (re[k] - re[b]), di = 0.5f * (im[k] + im[b]);
            const float wr = c_n[k], wi = s_n[k];
            const float orr = dr * wr - di * wi, oi = dr * wi + di * wr;
            zr[k] = er - oi;
            zi[k] = -(ei + orr);
        }
        Complex();
        for (int n = 0; n < kHalf; n++) {
            x[2 * n] = zr[n];
            x[2 * n + 1] = -zi[n];
        }
    }
};

// 1 / 4 Spectral frame: 512-sample Hann frames every 256 samples, zero-padded to 1024
struct SpectralFrame {
    float in_ring[kFrame] = {0}, out_ring[kOutRing] = {0}, window[kFrame], frame[kFftSize];
    float re[kBins], im[kBins];
    int in_pos = 0, hop_count = 0, latency = kFrame + kFrameStages * 48, stage = 0;
    uint32_t now = 0, frame_start = 0;
    bool due = false;
    RealFft fft;
    int pick_frames = 0;
    float jump = 6.3f, quiet = 1e-7f;
    float sr = 48000.0f;
    void Init(float sr_) {
        sr = sr_;
        latency = kFrame + kFrameStages * 48;
        fft.Init();
        for (int i = 0; i < kFrame; i++) window[i] = 0.5f - 0.5f * cosf(vpd::kTwoPi * i / kFrame);
        jump = vpd::DbToGain(kTransientJumpDb) * vpd::DbToGain(kTransientJumpDb);
        quiet = vpd::DbToGain(-60.0f) * vpd::DbToGain(-60.0f);
    }
    float Push(float x) {
        in_ring[in_pos] = x;
        in_pos = (in_pos + 1) & (kFrame - 1);
        const int r = (int)((now - (uint32_t)latency) & (kOutRing - 1));
        const float y = out_ring[r];
        out_ring[r] = 0.0f;
        now++;
        if (++hop_count == kHop) {
            hop_count = 0;
            due = true;
            frame_start = now - kFrame;
        }
        return y;
    }
    bool Pick() {
        float e_new = 0.0f, e_old = 0.0f;
        for (int i = 0; i < kFrame; i++) {
            const float v = in_ring[(in_pos + i) & (kFrame - 1)];
            if (i >= kFrame - kHop) e_new += v * v;
            else e_old += v * v;
        }
        e_old /= (float)(kFrame - kHop);
        e_new /= (float)kHop;
        if (e_new > quiet && e_new > jump * e_old) pick_frames = kFrame / kHop;
        else if (pick_frames > 0) pick_frames--;
        return pick_frames > 0;
    }
    void Capture() {
        for (int i = 0; i < kFrame; i++) frame[i] = in_ring[(in_pos + i) & (kFrame - 1)] * window[i];
        for (int i = kFrame; i < kFftSize; i++) frame[i] = 0.0f;
        due = false;
        stage = 1;
    }
    void Analyze() { fft.Forward(frame, re, im); }
    void ApplyMask(const float *mask_re, const float *mask_im) {
        for (int k = 0; k < kBins; k++) {
            const float a = re[k], b = im[k];
            re[k] = a * mask_re[k] - b * mask_im[k];
            im[k] = a * mask_im[k] + b * mask_re[k];
        }
    }
    void Synthesize() {
        fft.Inverse(re, im, frame);
        const float scale = 1.0f / (float)kHalf;
        for (int i = 0; i < kFftSize; i++) out_ring[(frame_start + (uint32_t)i) & (kOutRing - 1)] += frame[i] * scale;
    }
    void Clear() {
        for (int i = 0; i < kFrame; i++) in_ring[i] = 0.0f;
        for (int i = 0; i < kOutRing; i++) out_ring[i] = 0.0f;
        for (int i = 0; i < kFftSize; i++) frame[i] = 0.0f;
        for (int i = 0; i < kBins; i++) re[i] = im[i] = 0.0f;
        in_pos = hop_count = stage = 0;
        now = 0;
        due = false;
        pick_frames = 0;
    }
};

// 2 Swarm: 16 fireflies, Kuramoto (smooth) or Flash (pulse-coupled)
struct Swarm {
    float theta[kZones], own_speed[kZones], charge_phase[kZones], since_flash[kZones], flash_pos[kZones];
    float pos[kZones];
    float order = 0.0f, mean_phase = 0.0f;
    int flashed = 0;
    bool swarm_flash = false;
    uint32_t rng = 22222u;
    float Random01() { return vpd::LcgRand(rng); }
    void Init() {
        for (int i = 0; i < kZones; i++) {
            int r = 0;
            for (int b = 1, v = i; b < kZones; b <<= 1, v >>= 1) r = (r << 1) | (v & 1);
            own_speed[i] = 2.0f * (float)r / (float)(kZones - 1) - 1.0f;
            since_flash[i] = 10.0f;
            flash_pos[i] = 0.0f;
            pos[i] = 0.5f;
        }
        Scatter();
    }
    void Scatter() {
        for (int i = 0; i < kZones; i++) {
            theta[i] = vpd::kTwoPi * Random01();
            charge_phase[i] = Random01();
        }
    }
    static float Charge(float p) { return logf(1.0f + (expf(kFlashShape) - 1.0f) * p) / kFlashShape; }
    static float PhaseOf(float c) { return (expf(kFlashShape * c) - 1.0f) / (expf(kFlashShape) - 1.0f); }
    void Step(float dt, float rate_hz, float spread, float coupling, float flash_mix, float rise_c) {
        if (dt <= 0.0f) return;
        float cx = 0.0f, sy = 0.0f;
        for (int i = 0; i < kZones; i++) {
            cx += cosf(theta[i]);
            sy += sinf(theta[i]);
        }
        const float r = sqrtf(cx * cx + sy * sy) / kZones, psi = atan2f(sy, cx);
        const float w0 = vpd::kTwoPi * rate_hz, half_width = fmaxf(spread * w0, 0.05f * w0);
        const float lock = fmaxf((4.0f / vpd::kPi) * half_width, vpd::kTwoPi * kSyncMinPullHz);
        const float pull = coupling * kCouplingMax * lock;
        const float old_mean = mean_phase;
        for (int i = 0; i < kZones; i++) {
            theta[i] += dt * (w0 * (1.0f + spread * own_speed[i]) + pull * r * sinf(psi - theta[i]));
            if (theta[i] >= vpd::kTwoPi) theta[i] -= vpd::kTwoPi;
            if (theta[i] < 0.0f) theta[i] += vpd::kTwoPi;
        }
        flashed = 0;
        bool fired[kZones];
        for (int i = 0; i < kZones; i++) {
            fired[i] = false;
            charge_phase[i] += dt * rate_hz * (1.0f + spread * own_speed[i]);
            since_flash[i] += dt * rate_hz;
        }
        const float bump = coupling * kFlashPullMax * (0.5f + 2.0f * spread);
        bool again = true;
        while (again) {
            again = false;
            for (int i = 0; i < kZones; i++) {
                if (fired[i] || charge_phase[i] < 1.0f) continue;
                fired[i] = true;
                flashed++;
                charge_phase[i] = 0.0f;
                since_flash[i] = 0.0f;
                for (int j = 0; j < kZones; j++) {
                    if (fired[j]) continue;
                    const float c = Charge(fminf(charge_phase[j], 1.0f)) + bump;
                    charge_phase[j] = c >= 1.0f ? 1.0f : PhaseOf(c);
                    if (c >= 1.0f) again = true;
                }
            }
        }
        float fx = 0.0f, fy = 0.0f;
        for (int i = 0; i < kZones; i++) {
            fx += cosf(vpd::kTwoPi * charge_phase[i]);
            fy += sinf(vpd::kTwoPi * charge_phase[i]);
        }
        const float flash_order = sqrtf(fx * fx + fy * fy) / kZones;
        for (int i = 0; i < kZones; i++) {
            const float swoop = expf(-since_flash[i] / kFlashDecay);
            flash_pos[i] += rise_c * (swoop - flash_pos[i]);
            pos[i] = vpd::Lerp(0.5f - 0.5f * cosf(theta[i]), flash_pos[i], flash_mix);
        }
        mean_phase = psi;
        const bool kura_flash = r > kSyncLedLevel && old_mean > 0.0f && mean_phase < 0.0f && old_mean - mean_phase > vpd::kPi;
        const bool pulse_flash = flashed * 2 >= kZones || (flashed > 0 && flash_order > kSyncLedLevel);
        swarm_flash = flash_mix > 0.5f ? pulse_flash : kura_flash;
        order = vpd::Lerp(r, flash_order, flash_mix);
    }
};

// 4 Pitch lock: autocorrelation on a 12 kHz copy
struct PitchTracker {
    float buf[kPitchBuf] = {0}, snap[kPitchBuf];
    int pos = 0, down_count = 0, lag = 0, lag_lo = 12, lag_hi = 171, best_lag = 0;
    float best = 0.0f, prev2 = 0.0f, prev1 = 0.0f, energy0 = 0.0f;
    float period_ms = 4.0f;
    bool confident = false;
    vpd::Pass2 aa;
    float sr = 48000.0f;
    void Init(float sr_) {
        sr = sr_;
        const float rate = sr / kPitchDown;
        aa.Init(false, 0.2f * rate, sr);
        lag_lo = (int)(rate / kPitchMaxHz);
        lag_hi = (int)(rate / kPitchMinHz);
        if (lag_hi > kPitchBuf - kPitchWin - 2) lag_hi = kPitchBuf - kPitchWin - 2;
        lag = lag_hi + 1;
    }
    void Push(float x) {
        const float y = aa.Process(x);
        if (++down_count < kPitchDown) return;
        down_count = 0;
        buf[pos] = y;
        pos = (pos + 1) & (kPitchBuf - 1);
    }
    float Corr(int l) const {
        float c = 0.0f, e = 0.0f;
        for (int n = 0; n < kPitchWin; n++) {
            c += snap[n] * snap[n + l];
            e += snap[n + l] * snap[n + l];
        }
        return c / sqrtf(energy0 * e + 1e-12f);
    }
    void Update() {
        if (lag > lag_hi) {
            for (int n = 0; n < kPitchBuf; n++) snap[n] = buf[(pos + n) & (kPitchBuf - 1)];
            energy0 = 0.0f;
            for (int n = 0; n < kPitchWin; n++) energy0 += snap[n] * snap[n];
            lag = lag_lo;
            best = 0.0f;
            best_lag = 0;
            prev1 = prev2 = 0.0f;
        }
        for (int k = 0; k < kPitchLagsPerBlock && lag <= lag_hi; k++, lag++) {
            const float c = Corr(lag);
            if (prev1 > prev2 && prev1 >= c && prev1 > best * 1.1f && best_lag == 0 && prev1 > kPitchConfidence) {
                best = prev1;
                best_lag = lag - 1;
            }
            prev2 = prev1;
            prev1 = c;
        }
        if (lag > lag_hi) {
            confident = best_lag > 0 && energy0 > 1e-6f;
            if (confident) period_ms = 1000.0f * (float)best_lag * kPitchDown / sr;
        }
    }
    void Reset() {
        for (int i = 0; i < kPitchBuf; i++) buf[i] = snap[i] = 0.0f;
        pos = down_count = 0;
        lag = lag_hi + 1;
        best = prev1 = prev2 = energy0 = 0.0f;
        best_lag = 0;
        period_ms = 4.0f;
        confident = false;
    }
};

// 3 Comb drawer
struct CombDrawer {
    uint8_t zone[kBins];
    float blend[kBins], keep[kBins], tilt[kBins], mask_re[kBins], mask_im[kBins], delay[kBins], corner[kBins];
    float level_gain = 1.0f, trim = 1.0f, level_c = 0.01f, level_max = 4.0f;
    float swing[kZones] = {0}, max_slew = 0.03f;
    float b_stages = 2.0f, b_mix = 0.0f, b_depth = 0.0f, harm_order = 1.0f, phaser_order = 1.0f;
    bool flange_on = true, phase_on = false;
    float half_phase = 0.0f, half_phaser = 0.0f, lag_prev = 0.0f;
    float e_in = 0.0f, e_out = 0.0f, t_in = 0.0f, t_out = 0.0f;
    float sr = 48000.0f;
    void Init(float sr_) {
        sr = sr_;
        const float span = log2f(kZoneHighHz / kZoneLowHz);
        for (int k = 0; k < kBins; k++) {
            const float f = fmaxf((float)k * sr / kFftSize, 20.0f);
            const float u = vpd::Clamp(log2f(f / kZoneLowHz) / span * (kZones - 1), 0.0f, (float)(kZones - 1) - 0.001f);
            zone[k] = (uint8_t)u;
            blend[k] = 0.5f - 0.5f * cosf(vpd::kPi * (u - (float)zone[k]));
            const float b = vpd::Clamp(0.5f * log2f(f / kBassKeepHz), 0.0f, 1.0f);
            keep[k] = 0.5f + 0.5f * cosf(vpd::kPi * b);
            tilt[k] = 1.0f / fmaxf((float)k, 1.0f);
            mask_re[k] = 1.0f;
            mask_im[k] = 0.0f;
        }
        level_c = vpd::CoefFromMs(kLevelMatchMs, sr / kHop);
        max_slew = kSweepSlewOctS * (float)kHop / sr;
        level_max = vpd::DbToGain(kLevelMatchMaxDb);
    }
    static void Harmonic(float c, float s, float order, float &out_r, float &out_i) {
        const int whole = (int)order;
        const float frac = order - (float)whole;
        float pr = 1.0f, pi = 0.0f;
        const float br = c * c, bi = -c * s;
        for (int n = 0; n < whole; n++) {
            const float t = pr * br - pi * bi;
            pi = pr * bi + pi * br;
            pr = t;
        }
        const float nr = pr * br - pi * bi, ni = pr * bi + pi * br;
        out_r = vpd::Lerp(pr, nr, frac);
        out_i = vpd::Lerp(pi, ni, frac);
    }
    void Prepare(const float *pos, float centre_ms, float centre_hz, float width_oct, float stages, float phase_mix,
                 float order, float depth) {
        const float tail = kCombTailMax * (float)kFrame;
        phaser_order = fminf(order, kPhaseOrderMax);
        const float corner_floor = phaser_order * stages * sr / (vpd::kPi * tail);
        float zone_value[kZones], longest = 1.0f;
        flange_on = phase_mix < 0.999f;
        phase_on = phase_mix > 0.001f;
        b_stages = stages;
        b_mix = phase_mix;
        b_depth = depth;
        for (int z = 0; z < kZones; z++) {
            const float want = width_oct * (pos[z] - 0.5f);
            swing[z] += vpd::Clamp(want - swing[z], -max_slew, max_slew);
        }
        for (int mode = 0; mode < 2; mode++) {
            if ((mode == 0 && !flange_on) || (mode == 1 && !phase_on)) continue;
            for (int z = 0; z < kZones; z++) {
                const float sw = exp2f(swing[z]);
                zone_value[z] = mode == 0 ? vpd::Clamp(centre_ms * sw, kCombMinMs, kCombMaxMs) * 0.001f * sr
                                          : vpd::Clamp(centre_hz * sw, corner_floor, kPhaseCornerMaxHz);
                if (mode == 0) longest = fmaxf(longest, zone_value[z]);
            }
            float *v = mode == 0 ? delay : corner;
            for (int k = 0; k < kBins; k++) v[k] = vpd::Lerp(zone_value[zone[k]], zone_value[zone[k] + 1], blend[k]);
            for (int pass = 0; pass < kDelayEasePasses; pass++) {
                float prev = v[0];
                for (int k = 1; k < kBins - 1; k++) {
                    const float cur = v[k];
                    v[k] = 0.25f * prev + 0.5f * cur + 0.25f * v[k + 1];
                    prev = cur;
                }
            }
        }
        harm_order = fminf(order, fmaxf(1.0f, tail / longest - 1.0f));
        half_phase = 0.0f;
        half_phaser = 0.0f;
        lag_prev = 0.0f;
        e_in = e_out = t_in = t_out = 0.0f;
    }
    void Bins(int k_from, int k_to, const float *re, const float *im) {
        const float bin_hz = sr / kFftSize;
        const float stages = b_stages, phase_mix = b_mix, depth = b_depth;
        for (int k = k_from; k < k_to; k++) {
            float hr = 0.0f, hi = 0.0f, pr = 0.0f, pi = 0.0f;
            if (flange_on) {
                if (k > 0) half_phase += 0.5f * vpd::kPi * (delay[k - 1] + delay[k]) / kFftSize;
                const float c = FastCos(half_phase), sn = FastCos(half_phase - 0.5f * vpd::kPi);
                Harmonic(c, sn, harm_order, hr, hi);
            }
            if (phase_on) {
                const float f = (float)k * bin_hz;
                const float lag = stages * corner[k] / (vpd::kPi * (corner[k] * corner[k] + f * f));
                if (k > 0) half_phaser += vpd::kPi * bin_hz * 0.5f * (lag_prev + lag);
                lag_prev = lag;
                Harmonic(FastCos(half_phaser), FastCos(half_phaser - 0.5f * vpd::kPi), phaser_order, pr, pi);
            }
            const float cr = vpd::Lerp(hr, pr, phase_mix), ci = vpd::Lerp(hi, pi, phase_mix);
            const float mr = 1.0f - depth + depth * cr;
            const float mi = depth * ci;
            mask_re[k] = mr;
            mask_im[k] = mi;
            const float p = re[k] * re[k] + im[k] * im[k], w = 1.0f - keep[k], m2 = mr * mr + mi * mi;
            e_in += p * w;
            e_out += p * w * m2;
            t_in += tilt[k] * w;
            t_out += tilt[k] * w * m2;
        }
    }
    void Finish(bool playing) {
        const float instant = sqrtf(t_in / fmaxf(t_out, 1e-9f));
        if (playing && e_out > 1e-12f) {
            const float want = vpd::Clamp(sqrtf(e_in / e_out) / instant, 0.5f, 2.0f);
            trim += level_c * (want - trim);
        }
        level_gain = vpd::Clamp(instant * trim, 1.0f / level_max, level_max);
        for (int k = 0; k < kBins; k++) {
            mask_re[k] *= level_gain;
            mask_im[k] *= level_gain;
        }
    }
};

// 4b Bass keep: below BASS_KEEP_HZ the output is the clean signal (delayed to line up)
struct BassKeep {
    float ring[2048] = {0};
    int pos = 0, delay = 560;
    vpd::Pass2 lp1, lp2, hp1, hp2;
    void Init(int samples, float sr) {
        delay = samples;
        lp1.Init(false, kBassKeepHz, sr);
        lp2.Init(false, kBassKeepHz, sr);
        hp1.Init(true, kBassKeepHz, sr);
        hp2.Init(true, kBassKeepHz, sr);
    }
    float Process(float clean, float effect) {
        ring[pos] = clean;
        const float late = ring[(pos - delay) & 2047];
        pos = (pos + 1) & 2047;
        return lp2.Process(lp1.Process(late)) + hp2.Process(hp1.Process(effect));
    }
    void Clear() {
        for (int i = 0; i < 2048; i++) ring[i] = 0.0f;
        pos = 0;
        lp1.Reset();
        lp2.Reset();
        hp1.Reset();
        hp2.Reset();
    }
};

// 5 Flock drive: three bands, each soft-saturated, its drive swung by the fireflies sweeping that band
struct FlockDrive {
    float low = 0.0f, mid_lp = 0.0f, low_c = 0.05f, mid_c = 0.3f;
    float fizz1 = 0.0f, fizz2 = 0.0f, fizz_c = 0.5f, dc = 0.0f, dc_c = 0.001f;
    float bias_out = 0.0f;
    float target_db[3] = {0, 0, 0};
    float gain[3] = {1, 1, 1}, gain_step[3] = {0, 0, 0}, gain_c = 0.1f;
    float sr = 48000.0f, block = 48.0f;
    void Init(float sr_, float block_) {
        sr = sr_;
        block = block_;
        low_c = vpd::OnePoleCoef(kDriveLowSplitHz, sr);
        mid_c = vpd::OnePoleCoef(kDriveHighSplitHz, sr);
        fizz_c = vpd::OnePoleCoef(kDriveFizzHz, sr);
        dc_c = vpd::OnePoleCoef(10.0f, sr);
        bias_out = Soft(kDriveWarmth);
        gain_c = vpd::CoefFromMs(10.0f, sr / block);
    }
    static float Soft(float x) {
        if (x > 3.0f) return 1.0f;
        if (x < -3.0f) return -1.0f;
        const float x2 = x * x;
        return x * (27.0f + x2) / (27.0f + 9.0f * x2);
    }
    void SetFlock(const float *pos) {
        float sum[3] = {0, 0, 0};
        int n[3] = {0, 0, 0};
        for (int z = 0; z < kZones; z++) {
            const float hz = kZoneLowHz * powf(kZoneHighHz / kZoneLowHz, (float)z / (float)(kZones - 1));
            const int b = hz < kDriveLowSplitHz ? 0 : (hz < kDriveHighSplitHz ? 1 : 2);
            sum[b] += pos[z];
            n[b]++;
        }
        for (int b = 0; b < 3; b++) {
            const float p = n[b] ? sum[b] / (float)n[b] : 0.5f;
            target_db[b] = kDriveDb + kFlockDriveDb * (2.0f * p - 1.0f) + (b == 0 ? kDriveLowTrimDb : 0.0f);
        }
    }
    void Update() {
        for (int b = 0; b < 3; b++) {
            const float g = vpd::DbToGain(target_db[b]);
            gain_step[b] = gain_c * (g - gain[b]) / block;
        }
    }
    float Band(float x, float g) const { return (Soft(g * x + kDriveWarmth) - bias_out) / g; }
    float Process(float x, float mix) {
        for (int b = 0; b < 3; b++) gain[b] += gain_step[b];
        if (mix <= 0.0f) return x;
        low += low_c * (x - low);
        mid_lp += mid_c * (x - mid_lp);
        const float lo = low, mi = mid_lp - low, hi = x - mid_lp;
        const float driven = Band(lo, gain[0]) + Band(mi, gain[1]) + Band(hi, gain[2]);
        float extra = driven - x;
        fizz1 += fizz_c * (extra - fizz1);
        fizz2 += fizz_c * (fizz1 - fizz2);
        dc += dc_c * (fizz2 - dc);
        extra = fizz2 - dc;
        return x + mix * extra;
    }
    void Reset() {
        low = mid_lp = fizz1 = fizz2 = dc = 0.0f;
        for (int b = 0; b < 3; b++) {
            gain[b] = 1.0f;
            gain_step[b] = 0.0f;
            target_db[b] = 0.0f;
        }
    }
};
} // namespace

struct DyingLightModule::Impl {
    static constexpr int kCtrlStep = 16;
    static constexpr int kStageEvery = 48; // the frame work is spread over 48-sample steps
    vpd::Conditioner inCond, outCond;
    vpd::SoftGate gate;
    SpectralFrame spectral;
    Swarm swarm;
    PitchTracker pitch;
    CombDrawer comb;
    BassKeep bassKeep;
    FlockDrive drive;
    vpd::OutputLimiter limiter;

    float paramCoef = 0.1f, modeCoef = 0.1f, pitchCoef = 0.1f, riseC = 0.2f, envC = 0.001f, playingLevel = 0.001f;
    float inputEnv = 0.0f;
    float rateK = 0.5f, couplingK = 0.5f, spreadK = 0.5f, manualK = 0.5f, resK = 0.0f, depthK = 0.5f;
    float widthOct = kWidthNarrowOct, phaseMix = 0.0f, flashMix = 0.0f, centreMs = 1.0f, centreHz = kPhaseCentreHz;
    bool framePlaying = false;
    uint32_t ctrl = 0, stageCount = 0;
    int pitchDiv = 0; // pitch.Update every third control step
};

static const auto s_metaData = [] {
    std::array<ParameterMetaData, DyingLightModule::PARAM_COUNT> params{};

    params[DyingLightModule::RATE] = {
        name : "Rate", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 108,
        unit : " Hz", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kRateMinHz, kRateMaxHz); }};
    params[DyingLightModule::COUPLING] = {
        name : "Coupling", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 109,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[DyingLightModule::SPREAD] = {
        name : "Spread", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 2, midiCCMapping : 110,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[DyingLightModule::MANUAL] = {
        name : "Manual", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 3, midiCCMapping : 111,
        unit : " ms", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kManualMinMs, kManualMaxMs); }};
    params[DyingLightModule::RESONANCE] = {
        name : "Resonance", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 4, midiCCMapping : 112,
        unit : " x", decimals : 2, displayFn : [](float v) { return Order(v); }}; // 2 decimals: the cubed curve starts very flat
    params[DyingLightModule::DEPTH] = {
        name : "Depth", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 5, midiCCMapping : 113,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[DyingLightModule::PHASE] = {
        name : "Phase", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 114};
    params[DyingLightModule::WIDE] = {
        name : "Wide", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 115};
    params[DyingLightModule::FLASH_SYNC] = {
        name : "Flash", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 116};
    params[DyingLightModule::PITCH_LOCK] = {
        name : "Pitch Lock", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 117};
    params[DyingLightModule::FREEZE] = {
        name : "Freeze", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 118};

    return params;
}();

DyingLightModule::DyingLightModule() : BaseEffectModule(), m(std::make_unique<Impl>()) {
    m_name = "Dying Light";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

DyingLightModule::~DyingLightModule() {
}

void DyingLightModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    Impl &d = *m;
    const float ctrlRate = sample_rate / (float)Impl::kCtrlStep;
    d.paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    d.modeCoef = vpd::CoefFromMs(kModeFadeMs, ctrlRate);
    d.pitchCoef = vpd::CoefFromMs(kPitchGlideMs, ctrlRate);
    d.riseC = vpd::CoefFromMs(kFlashRiseMs, sample_rate / kHop);
    d.envC = 1.0f - expf(-1.0f / (0.05f * sample_rate));
    d.playingLevel = vpd::DbToGain(-70.0f);

    d.inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    d.outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    d.gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    d.limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);
    d.drive.Init(sample_rate, 48.0f);
    d.spectral.Init(sample_rate);
    d.swarm.Init();
    d.pitch.Init(sample_rate);
    d.comb.Init(sample_rate);
    d.bassKeep.Init(d.spectral.latency, sample_rate);

    d.rateK = GetParameterAsFloat(RATE);
    d.couplingK = GetParameterAsFloat(COUPLING);
    d.spreadK = GetParameterAsFloat(SPREAD);
    d.manualK = GetParameterAsFloat(MANUAL);
    d.resK = GetParameterAsFloat(RESONANCE);
    d.depthK = GetParameterAsFloat(DEPTH);
    d.widthOct = GetParameterAsBool(WIDE) ? kWidthWideOct : kWidthNarrowOct;
    d.phaseMix = GetParameterAsBool(PHASE) ? 1.0f : 0.0f;
    d.flashMix = GetParameterAsBool(FLASH_SYNC) ? 1.0f : 0.0f;
    d.centreMs = CentreMs(ManualMs(d.manualK), d.widthOct);
    d.ctrl = 0;
    d.stageCount = 0;
}

void DyingLightModule::ControlStep() {
    Impl &d = *m;
    vpd::Fonepole(d.rateK, GetParameterAsFloat(RATE), d.paramCoef);
    vpd::Fonepole(d.couplingK, GetParameterAsFloat(COUPLING), d.paramCoef);
    vpd::Fonepole(d.spreadK, GetParameterAsFloat(SPREAD), d.paramCoef);
    vpd::Fonepole(d.manualK, GetParameterAsFloat(MANUAL), d.paramCoef);
    vpd::Fonepole(d.resK, GetParameterAsFloat(RESONANCE), d.paramCoef);
    vpd::Fonepole(d.depthK, GetParameterAsFloat(DEPTH), d.paramCoef);
    vpd::Fonepole(d.widthOct, GetParameterAsBool(WIDE) ? kWidthWideOct : kWidthNarrowOct, d.modeCoef);
    vpd::Fonepole(d.phaseMix, GetParameterAsBool(PHASE) ? 1.0f : 0.0f, d.modeCoef);
    vpd::Fonepole(d.flashMix, GetParameterAsBool(FLASH_SYNC) ? 1.0f : 0.0f, d.modeCoef);
    if (d.phaseMix < 1e-4f) d.phaseMix = 0.0f;
    if (d.phaseMix > 0.9999f) d.phaseMix = 1.0f;
    const bool locked = GetParameterAsBool(PITCH_LOCK);
    if (locked && ++d.pitchDiv >= 3) { // once per 48 samples, as the sketch's once per block
        d.pitchDiv = 0;
        d.pitch.Update();
    }
    const float manual_ms = ManualMs(d.manualK);
    const float want_ms = locked ? LockedMs(manual_ms, d.pitch.period_ms) : manual_ms;
    vpd::Fonepole(d.centreMs, CentreMs(want_ms, d.widthOct), locked ? d.pitchCoef : d.paramCoef);
    vpd::Fonepole(d.centreHz, locked ? 1000.0f / d.pitch.period_ms : kPhaseCentreHz, locked ? d.pitchCoef : d.paramCoef);
    d.drive.Update();
    d.gate.Update();
}

void DyingLightModule::CaptureFrame() {
    Impl &d = *m;
    const bool frozen = GetParameterAsBool(FREEZE);
    const bool pick = d.spectral.Pick();
    d.framePlaying = d.inputEnv > d.playingLevel;
    d.spectral.Capture();
    d.swarm.Step(frozen ? 0.0f : (float)kHop / GetSampleRate(), RateHz(d.rateK), SpreadAmount(d.spreadK), d.couplingK, d.flashMix, d.riseC);
    d.drive.SetFlock(d.swarm.pos);
    d.comb.Prepare(d.swarm.pos, d.centreMs, d.centreHz, d.widthOct, Stages(d.manualK), d.phaseMix, Order(d.resK),
                   DepthAmount(d.depthK) * (pick ? kTransientKeep : 1.0f));
}

void DyingLightModule::FrameStage() {
    Impl &d = *m;
    switch (d.spectral.stage) {
    case 1: d.spectral.Analyze(); break;
    case 2: d.comb.Bins(0, kBins / 2, d.spectral.re, d.spectral.im); break;
    case 3:
        d.comb.Bins(kBins / 2, kBins, d.spectral.re, d.spectral.im);
        d.comb.Finish(d.framePlaying);
        d.spectral.ApplyMask(d.comb.mask_re, d.comb.mask_im);
        break;
    case 4: d.spectral.Synthesize(); break;
    default: return;
    }
    d.spectral.stage = d.spectral.stage < kFrameStages ? d.spectral.stage + 1 : 0;
}

void DyingLightModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    Impl &d = *m;
    for (size_t i = 0; i < n; i++) {
        if ((d.ctrl & (Impl::kCtrlStep - 1)) == 0) ControlStep();
        if (d.stageCount == 0) FrameStage(); // this 48-sample step's share of the frame work (48 is no power of two: count, not mask)
        d.ctrl++;
        if (++d.stageCount == (uint32_t)Impl::kStageEvery) d.stageCount = 0;
        const float driveMix = kDriveMix * DepthAmount(d.depthK); // the smoothed Depth, as in the sketch

        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x = d.gate.Process(d.inCond.Process(dry));
        d.inputEnv += d.envC * (fabsf(x) - d.inputEnv);
        d.pitch.Push(x);
        float y = d.spectral.Push(x);
        if (d.spectral.due) CaptureFrame();
        y = d.bassKeep.Process(x, y);
        y = d.drive.Process(y, driveMix);
        y = d.limiter.Process(d.outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void DyingLightModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void DyingLightModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void DyingLightModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void DyingLightModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void DyingLightModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        Impl &d = *m;
        d.spectral.Clear();
        d.pitch.Reset();
        d.bassKeep.Clear();
        d.drive.Reset();
        d.swarm.Init();
        d.inCond.Reset();
        d.outCond.Reset();
        d.gate.Reset();
        d.limiter.Reset();
        d.inputEnv = 0.0f;
        d.ctrl = 0;
        d.stageCount = 0;
        d.pitchDiv = 0;
    }
}

void DyingLightModule::SetTempo(uint32_t bpm) { // the swarm's rate from the tempo (Freeze stays a menu parameter)
    SetParameterAsMagnitude(RATE, vpd::RateParamFromHz((float)bpm / 60.0f, kRateMinHz, kRateMaxHz));
}

float DyingLightModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    if (led_id != 1) return value;
    // the left LED follows the swarm's average position: it pulses while the fireflies are in sync and
    // settles half bright while they are scattered
    float sum = 0.0f;
    for (float p : m->swarm.pos) sum += p;
    return vpd::SweepLed(value, sum / (float)kZones);
}
