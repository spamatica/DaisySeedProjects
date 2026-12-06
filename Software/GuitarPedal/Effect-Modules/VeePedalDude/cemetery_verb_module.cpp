// Cemetery Verb: port of CemeteryVerb by VeePedalDude (https://github.com/VeePedalDude/CompletedFX,
// MIT) to the bkshepherd effect-module framework. The measured cemetery IR rebuilt as an algorithmic
// reverb: 128 early-reflection taps through the measured reflection kernel, into three 8-line FDNs
// (Bloom / Body / Long) with fitted EQs, plus a grain cloud and an Ouija board that nudges the network
// lines with the playing. The pedal's framework takes care of bypass; Freeze is on while the left
// footswitch is held, Infinite is a menu parameter.
// Control updates run every 16 samples (the sketch's MOD_STEP) keyed on a sample counter, so the
// block and per-sample paths stay identical.
#include "cemetery_verb_module.h"
#include <algorithm>
#include "vpd_common.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults; each has its safe range in the CompletedFX README)
constexpr float kPreBoostDb = 0.0f, kPostBoostDb = 0.0f;
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kOutputLowcutHz = 20.0f, kOutputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -60.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 1.0f, kGateCloseMs = 150.0f;
constexpr float kPredelayMaxMs = 150.0f;
constexpr float kEarlyMaxGain = 2.0f, kEarlyTapMinGain = 0.35f;
constexpr float kBloomDecayS = 1.47f, kBloomDecayHiS = 1.24f, kBloomPredelayMs = 30.6f;
constexpr float kBodyDecayS = 15.0f, kBodyDecayHiS = 11.5f, kBodyPredelayMs = 5.3f;
constexpr float kLongDecayS = 25.3f, kLongDecayHiS = 21.0f, kLongPredelayMs = 4.0f;
constexpr float kDecayMinX = 0.2f, kDecayMaxX = 2.5f, kSizeMinX = 0.6f, kSizeMaxX = 1.4f;
constexpr float kModDepthMs = 1.5f, kDriftDepthMs = 3.0f, kModRateHz = 0.14f, kModRateStepHz = 0.062f;
constexpr int kModStep = 16;
constexpr float kFreezeGain = 0.99999f, kFreezeFadeMs = 150.0f;
constexpr float kBloomLevelDb = 3.12f, kBodyLevelDb = -3.88f, kLongLevelDb = -17.99f;
constexpr float kBloomLowHz = 387.0f, kBodyLowHz = 274.0f, kLongLowHz = 301.0f;
constexpr float kBloomLowDb = -10.24f, kBodyLowDb = -9.89f, kLongLowDb = -5.06f;
constexpr float kBloomHighHz = 2286.0f, kBodyHighHz = 3743.0f, kLongHighHz = 2317.0f;
constexpr float kBloomHighDb = -4.27f, kBodyHighDb = -3.50f, kLongHighDb = -7.18f;
constexpr float kToneShelfHz = 2500.0f, kToneRangeDb = 9.0f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kShimmerFbMax = 1.0f, kInfiniteFb = 1.5f;
constexpr float kFbLowcutHz = 180.0f, kFbHicutHz = 7000.0f, kFbCeilingDb = -22.0f, kFbReleaseMs = 400.0f;
constexpr float kInfiniteFadeMs = 300.0f;
constexpr float kGrainMs = 140.0f, kGrainOverlap = 4.0f, kGrainSpreadMs = 300.0f, kGrainDetuneCents = 8.0f;
constexpr float kCloudDirect = 0.5f, kCloudSend = 1.0f, kCloudCurve = 2.0f, kCloudLowpassHz = 5000.0f;
constexpr float kOuijaNudgeMs = 0.25f, kOuijaFadeMs = 2500.0f, kOuijaGlideMs = 300.0f, kOuijaPullHz = 0.4f;
constexpr float kOuijaFriction = 0.6f, kOuijaHitSize = 0.045f, kOuijaBrightSplitHz = 1200.0f;
constexpr float kOuijaBrightMin = 0.28f, kOuijaBrightMax = 0.58f;
constexpr float kOuijaLevelMinDb = -48.0f, kOuijaLevelMaxDb = -18.0f;
constexpr float kOuijaGrainLean = 0.5f, kOuijaLeanFadeMs = 4000.0f;
constexpr float kKnobGlideMs = 20.0f, kSizeGlideMs = 400.0f;

// measured data (from the IR)
struct Tap {
    float pos;
    float gain;
};
constexpr int kNumTaps = 128;
const Tap kTaps[kNumTaps] = {
    {1287, -1.01010f},   {1300, +0.11915f},   {1805, -0.58815f},   {1974, -0.58674f},   {2323, +0.44206f},
    {2492, -0.34609f},   {2627, -0.98478f},   {2640, +0.11766f},   {2661, +0.46661f},   {2841, -0.33132f},
    {3010, +0.25850f},   {3121, -0.98572f},   {3145, -0.51398f},   {3179, +0.27690f},   {3314, -0.57004f},
    {3348, -0.31451f},   {3359, +0.29447f},   {3528, -0.19183f},   {3639, -0.57210f},   {3663, +0.46782f},
    {3697, -0.20118f},   {3808, -0.57426f},   {3832, -0.29878f},   {3866, -0.18114f},   {3877, -0.15803f},
    {3967, +0.61991f},   {4001, +0.41986f},   {4035, +0.23882f},   {4157, +0.42893f},   {4181, -0.35155f},
    {4215, +0.14924f},   {4326, -0.33651f},   {4350, +0.27049f},   {4384, +0.13884f},   {4395, +0.11991f},
    {4461, -0.96237f},   {4485, +0.41546f},   {4495, +0.41445f},   {4519, +0.21949f},   {4553, +0.13715f},
    {4564, -0.12895f},   {4654, +0.35685f},   {4675, -0.35286f},   {4688, -0.29552f},   {4699, +0.29477f},
    {4722, -0.19450f},   {4955, +0.61984f},   {4979, -0.59627f},   {5148, -0.56090f},   {5307, -0.38017f},
    {5473, +0.36777f},   {5497, +0.39465f},   {5642, +0.41323f},   {5666, -0.37874f},   {5801, +0.62933f},
    {5835, +0.42093f},   {6295, +0.60547f},   {6789, -0.38399f},   {6982, +0.41371f},   {7141, -0.36936f},
    {8129, -0.36427f},   {9629, +1.04157f},   {10316, +0.53070f},  {10665, -0.51390f},  {10969, +0.96008f},
    {11003, -0.49059f},  {11463, +1.07586f},  {11487, +0.44547f},  {11656, +0.70561f},  {11690, +0.36888f},
    {11981, +0.50534f},  {12005, -0.55541f},  {12150, +0.54127f},  {12309, -0.62719f},  {12343, -0.41837f},
    {12499, -0.52693f},  {12523, +0.40368f},  {12803, +0.96844f},  {12996, -0.37091f},  {13017, +0.39617f},
    {13297, -0.59532f},  {13321, +0.54509f},  {13490, +0.48436f},  {13535, -0.47118f},  {13839, -0.47996f},
    {13984, -0.43580f},  {14143, -0.55892f},  {14177, -0.40866f},  {14390, -1.13923f},  {14637, -0.57868f},
    {14875, -0.45287f},  {14908, -0.50037f},  {15077, -0.61684f},  {15426, +0.42313f},  {15595, -0.45082f},
    {15730, -1.14818f},  {16224, -0.81627f},  {16248, -0.59645f},  {16417, -0.49253f},  {16742, -0.50878f},
    {16911, -0.59796f},  {17070, +0.71688f},  {17260, +0.46703f},  {17453, +0.38576f},  {17564, -0.90854f},
    {17588, +0.49402f},  {17598, +0.50747f},  {18058, +0.55388f},  {18082, -0.64859f},  {18140, -0.37495f},
    {18251, -0.59659f},  {18285, -0.39218f},  {18410, -0.42669f},  {18576, +0.45794f},  {18745, +0.42385f},
    {18769, -0.40961f},  {18904, +0.57858f},  {18938, +0.46919f},  {19287, +0.36639f},  {19398, +0.57133f},
    {19422, +0.44765f},  {19432, -0.46138f},  {19916, +0.50961f},  {20085, +0.43621f},  {23584, +0.37749f},
    {26704, +0.60147f},  {28044, +0.37690f},  {28538, +0.48190f}};
constexpr int kKernelLen = 9;
const float kKernel[kKernelLen] = {0.02819f, 0.03252f, 0.00352f, 0.00753f, 0.00467f, 0.00078f, 0.00147f, -0.00157f, -0.00101f};
constexpr int kPitchModes = 6;
const float kPitchRatio[kPitchModes][2] = {
    {1.0f, 1.0f}, {2.0f, 2.0f}, {1.4983f, 1.4983f}, {0.5f, 0.5f}, {2.0f, 0.5f}, {-1.0f, -1.0f}};
constexpr int kLines = 8;
const int kBloomLens[kLines] = {1201, 1433, 1669, 1997, 2341, 2789, 3217, 3761};
const int kBodyLens[kLines] = {2203, 2711, 3299, 3917, 4637, 5413, 6301, 7253};
const int kLongLens[kLines] = {2503, 3001, 3607, 4253, 5003, 5807, 6703, 7717};

constexpr int kHistLen = 65536;  // input history: 1.36 s (taps x size + predelay)
constexpr int kErLen = 4096;     // early-reflection history for the network predelays
constexpr int kLineLen = 16384;  // per network line
constexpr int kLinePad = 40;
constexpr int kGrainLen = 32768; // grain source: 0.68 s
constexpr int kGrainVoices = 8;
constexpr int kOuijaChars = 28;  // 0..25 = A..Z, 26 = YES, 27 = NO
constexpr uint32_t kClearPerSample = 128; // floats cleared per sample: the ~2 MB take ~80 ms, ~24 KB per 48-sample block

// SDRAM: the 24 network lines (1.5 MB), the input history and the grain source
float DSY_SDRAM_BSS s_lineMem[3][kLines][kLineLen + kLinePad];
float DSY_SDRAM_BSS s_histMem[kHistLen + 1];
float DSY_SDRAM_BSS s_grainMem[kGrainLen];

// 10^x for x <= 0, float only (powf goes through slow software doubles on this chip). Error ~1e-7
float FastPow10(float x) {
    const float t = x * 3.32192809f; // 10^x = 2^t
    int i = (int)t;
    if (t < (float)i) i--; // floor
    const float f = t - (float)i;
    float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
    int32_t b;
    memcpy(&b, &p, 4);
    b += i * (1 << 23);
    memcpy(&p, &b, 4);
    return p;
}

// Circular buffer on a fixed memory block. Delay 0 = newest sample.
struct Ring {
    float *buf = nullptr;
    int mask = 0, w = 0;
    void Init(float *mem, int len) {
        buf = mem;
        mask = len - 1;
        w = 0;
    }
    void Write(float x) {
        buf[w] = x;
        w = (w + 1) & mask;
    }
    float At(int d) const { return buf[(w - 1 - d) & mask]; }
    float Read(float d) const { // linear interpolation (network predelays, grain reads)
        const int i = (int)d;
        const float f = d - (float)i;
        const float a = At(i), b = At(i + 1);
        return a + f * (b - a);
    }
    void Reset() { w = 0; }
};

// 2/3 Early taps + reflection filter: the measured echo pattern, stretched by Size and pushed back by Predelay
struct ReflectionFilter {
    float z[2 * kKernelLen] = {0};
    int w = 0; // each sample stored twice, so the last 9 are always in a row
    float Process(float x) {
        w = (w == 0) ? kKernelLen - 1 : w - 1;
        z[w] = x;
        z[w + kKernelLen] = x;
        const float *p = z + w; // p[0] = newest ... p[8] = oldest
        float y = 0.0f;
        for (int i = 0; i < kKernelLen; i++) y += kKernel[i] * p[i];
        return y;
    }
    void Reset() {
        for (float &v : z) v = 0.0f;
        w = 0;
    }
};

// allpass coefficient (1 - fr) / (1 + fr) as a cubic for fr in 0.1..1.1 (no divide; any value is still an allpass)
constexpr float kApC0 = 0.982104f, kApC1 = -1.78806864f, kApC2 = 1.14840994f, kApC3 = -0.34188208f;

// 4 FDN: 8 lines, Hadamard mix, decay filter per line, slow modulation. Every kModStep samples the LFOs
// step and each line gets a new target read position; between steps the read position glides sample by
// sample, so Size moves stay smooth. Reads use allpass interpolation, which keeps the top end of the tail.
struct Fdn {
    float *buf[kLines];
    int w = 0;
    const int *base_len = nullptr;
    float len[kLines], fa[kLines], fb[kLines], lp[kLines], ap[kLines], dcur[kLines], dd[kLines];
    float lfo_c[kLines], lfo_s[kLines], rot_c[kLines], rot_s[kLines];
    float decay_lo = 1.0f, decay_hi = 1.0f;
    float set_size = -1.0f, set_x = -1.0f;

    void Init(int which, const int *lens, float lo_s, float hi_s, float sr) {
        base_len = lens;
        decay_lo = lo_s;
        decay_hi = hi_s;
        w = 0;
        for (int i = 0; i < kLines; i++) {
            buf[i] = s_lineMem[which][i];
            len[i] = (float)lens[i];
            lp[i] = ap[i] = 0.0f;
            dcur[i] = len[i] - 2.0f;
            dd[i] = 0.0f;
            const float ph = 0.785f * (float)i, wr = vpd::kTwoPi * (kModRateHz + kModRateStepHz * (float)i) * (float)kModStep / sr;
            lfo_c[i] = cosf(ph);
            lfo_s[i] = sinf(ph);
            rot_c[i] = cosf(wr);
            rot_s[i] = sinf(wr);
        }
    }
    void Reset() {
        w = 0;
        set_size = set_x = -1.0f;
        for (int i = 0; i < kLines; i++) {
            len[i] = (float)base_len[i];
            lp[i] = ap[i] = 0.0f;
            dcur[i] = len[i] - 2.0f;
            dd[i] = 0.0f;
        }
    }
    // every kModStep samples, only when Size or Decay moved: line lengths, and the decay filters when
    // coefs = true (the caller hands coefs to one network per step, to spread the cost)
    void Update(float size, float decay_x, bool coefs, float sr) {
        if (fabsf(size - set_size) < 1e-5f && fabsf(decay_x - set_x) < 1e-4f) return;
        for (int i = 0; i < kLines; i++) len[i] = (float)base_len[i] * size;
        if (!coefs) return;
        set_size = size;
        set_x = decay_x;
        for (int i = 0; i < kLines; i++) {
            const float g_lo = FastPow10(-3.0f * len[i] / (sr * decay_lo * decay_x));
            const float g_hi = FastPow10(-3.0f * len[i] / (sr * decay_hi * decay_x));
            fa[i] = (g_lo - g_hi) / (g_lo + g_hi); // one-pole: DC gain g_lo, top-end gain g_hi
            fb[i] = g_lo * (1.0f - fa[i]);
        }
    }
    // every kModStep samples: step the LFOs and set each line's glide to its new read position
    void Modulate(float depth_smp, const float *nudge) { // nudge: extra delay per line in samples (Ouija)
        for (int i = 0; i < kLines; i++) {
            const float c = lfo_c[i] * rot_c[i] - lfo_s[i] * rot_s[i];
            lfo_s[i] = lfo_s[i] * rot_c[i] + lfo_c[i] * rot_s[i];
            lfo_c[i] = c;
            const float k = 1.5f - 0.5f * (lfo_c[i] * lfo_c[i] + lfo_s[i] * lfo_s[i]); // stay on the unit circle
            lfo_c[i] *= k;
            lfo_s[i] *= k;
            const float d = len[i] - 2.0f - depth_smp * 0.5f * (1.0f + lfo_s[i]) + nudge[i];
            dd[i] = (d - dcur[i]) * (1.0f / (float)kModStep);
        }
    }
    // freeze: 0 = normal decay, 1 = frozen (no damping, loop gain kFreezeGain); glides in between
    float Process(float x, float freeze) {
        const bool frozen_none = freeze == 0.0f;
        const int mask = kLineLen - 1;
        float o[kLines];
        for (int i = 0; i < kLines; i++) {
            const float *b = buf[i];
            dcur[i] += dd[i];
            int n = (int)dcur[i];
            float fr = dcur[i] - (float)n;
            if (fr < 0.1f) {
                fr += 1.0f;
                n -= 1;
            } // keeps the allpass coefficient well behaved
            const float a = kApC0 + fr * (kApC1 + fr * (kApC2 + fr * kApC3)); // ~ (1 - fr) / (1 + fr), no divide
            const float *q = b + ((w - 2 - n) & mask); // q[0] = delay n + 1, q[1] = delay n (guard copy covers the wrap)
            const float v = a * q[1] + q[0] - a * ap[i]; // allpass interpolation: no top-end loss
            ap[i] = v;
            if (frozen_none) lp[i] = fb[i] * v + fa[i] * lp[i]; // decay filter (no freeze: skip the blend)
            else {
                const float a_eff = fa[i] * (1.0f - freeze), b_eff = fb[i] + (kFreezeGain - fb[i]) * freeze;
                lp[i] = b_eff * v + a_eff * lp[i];
            }
            o[i] = lp[i];
        }
        float y = 0.0f;
        for (int i = 0; i < kLines; i++) y += (((i >> 1) & 1) ? -o[i] : o[i]);
        // fast Hadamard mix, written out (same butterflies, same order as the 3-stage loop)
#define BFLY(a, b)                                                                                                             \
    {                                                                                                                          \
        const float p = o[a], q = o[b];                                                                                        \
        o[a] = p + q;                                                                                                          \
        o[b] = p - q;                                                                                                          \
    }
        BFLY(0, 1) BFLY(2, 3) BFLY(4, 5) BFLY(6, 7)
        BFLY(0, 2) BFLY(1, 3) BFLY(4, 6) BFLY(5, 7)
        BFLY(0, 4) BFLY(1, 5) BFLY(2, 6) BFLY(3, 7)
#undef BFLY
        const float s = 0.35355339f; // 1/sqrt(8): lossless mix
        for (int i = 0; i < kLines; i++) {
            const float v = o[i] * s + ((i & 1) ? -x : x);
            buf[i][w] = v;
            if (w < 3) buf[i][w + kLineLen] = v; // guard copy past the end, so reads never wrap mid-run
        }
        w = (w + 1) & mask;
        return y * s;
    }
};

// 5 Network EQ: level + low shelf + high shelf (fitted to the IR)
struct FdnEq {
    vpd::ShelfEq low, high;
    float level = 1.0f;
    void Init(float level_db, float low_hz, float low_db, float high_hz, float high_db, float sr) {
        level = vpd::DbToGain(level_db);
        low.Shelf(false, low_hz, low_db, sr);
        high.Shelf(true, high_hz, high_db, sr);
    }
    float Process(float x) { return high.Process(low.Process(x * level)); }
    void Reset() {
        low.Reset();
        high.Reset();
    }
};

// 6 Tone: fixed split at kToneShelfHz, only the top band's gain moves (click-free while turning)
struct ToneTilt {
    float split = 0.3f, lp = 0.0f, gain = 1.0f, target = 1.0f, glide = 0.002f;
    void Init(float sr) {
        split = 1.0f - expf(-vpd::kTwoPi * kToneShelfHz / sr);
        glide = vpd::CoefFromMs(kKnobGlideMs, sr);
    }
    void SetDb(float db) { target = vpd::DbToGain(db); }
    float Process(float x) {
        vpd::Fonepole(gain, target, glide);
        lp += split * (x - lp);      // low band
        return lp + gain * (x - lp); // low + gain * high = first-order shelf
    }
    void Reset() {
        lp = 0.0f;
        gain = target = 1.0f;
    }
};

// 10 Feedback bus: two-pole low cut, high cut, gain-riding limiter
struct FeedbackBus {
    float a_hp = 0.98f, c_lp = 0.5f, x1 = 0.0f, y1 = 0.0f, x2 = 0.0f, y2 = 0.0f, lp = 0.0f;
    float ceiling = 0.2f, env = 0.0f, gain = 1.0f, rel = 0.0001f, att = 0.02f;
    void Init(float sr) {
        a_hp = 1.0f / (1.0f + vpd::kTwoPi * kFbLowcutHz / sr);
        c_lp = 1.0f - expf(-vpd::kTwoPi * kFbHicutHz / sr);
        ceiling = vpd::DbToGain(kFbCeilingDb);
        rel = 1.0f - expf(-1.0f / (kFbReleaseMs * 0.001f * sr));
        att = 1.0f - expf(-1.0f / (0.001f * sr)); // 1 ms down
    }
    float Process(float x) {
        y1 = a_hp * (y1 + x - x1);
        x1 = x; // low cut, pole 1
        y2 = a_hp * (y2 + y1 - x2);
        x2 = y1; // low cut, pole 2
        lp += c_lp * (y2 - lp); // high cut
        const float ax = fabsf(lp);
        env = ax > env ? ax : env + rel * (ax - env);
        const float target = env > ceiling ? ceiling / env : 1.0f;
        gain += (target < gain ? att : rel) * (target - gain);
        return lp * gain;
    }
    void Reset() {
        x1 = y1 = x2 = y2 = lp = env = 0.0f;
        gain = 1.0f;
    }
};

// 11 Grain cloud: up to 8 overlapping grains read from a 0.68 s buffer, each with a smooth window
struct Grain {
    bool on = false;
    float d = 0.0f, rate = 1.0f, pos = 0.0f, len = 1.0f;
};
struct GrainCloud {
    Ring ring;
    Grain g[kGrainVoices];
    vpd::Pass2 lowpass;
    float timer = 0.0f, norm = 1.0f, lean = 0.0f;
    uint32_t rng = 22222u;
    int flip = 0; // lean: Ouija YES (+) / NO (-)
    void Init(float sr) {
        ring.Init(s_grainMem, kGrainLen);
        norm = 1.0f / sqrtf(kGrainOverlap * 0.533f);
        lowpass.Init(false, kCloudLowpassHz, sr);
    }
    void Reset() {
        ring.Reset();
        lowpass.Reset();
        for (Grain &gr : g) gr.on = false;
        timer = 0.0f;
        lean = 0.0f;
        flip = 0;
    }
    float Rand() { return vpd::XorRand(rng); }
    void Spawn(int mode, float len, float sr) {
        int v = -1;
        for (int k = 0; k < kGrainVoices; k++)
            if (!g[k].on) {
                v = k;
                break;
            }
        if (v < 0) return;
        float rate = kPitchRatio[mode][flip];
        flip ^= 1;
        if (mode == 0) rate *= powf(2.0f, (2.0f * Rand() - 1.0f) * kGrainDetuneCents / 1200.0f);
        if (lean != 0.0f && Rand() < fabsf(lean) * kOuijaGrainLean) { // Ouija: YES turns grains forward, NO backward
            if (lean > 0.0f) rate = fabsf(rate);
            else rate = -fminf(fabsf(rate), 1.0f); // reversed grains at most real speed (buffer room)
        }
        // start far enough back that a faster-than-real-time grain never overtakes the write head
        float d0 = 4.0f + fmaxf(0.0f, (rate - 1.0f) * len) + Rand() * kGrainSpreadMs * 0.001f * sr;
        const float d_end = d0 + fmaxf(0.0f, (1.0f - rate) * len);
        const float d_max = (float)(kGrainLen - 8);
        if (d_end > d_max) d0 -= d_end - d_max; // keep slow/reverse grains inside the buffer
        g[v].on = true;
        g[v].d = d0;
        g[v].rate = rate;
        g[v].pos = 0.0f;
        g[v].len = len;
    }
    // run = false: only keep recording (so the buffer is ready), no grains (saves CPU while Cloud is off)
    float Process(float x, int mode, float size, bool run, float sr) {
        ring.Write(x);
        if (!run) return 0.0f;
        const float len = kGrainMs * 0.001f * sr * size;
        timer -= 1.0f;
        if (timer <= 0.0f) {
            timer += len / kGrainOverlap;
            Spawn(mode, len, sr);
        }
        float y = 0.0f;
        for (int k = 0; k < kGrainVoices; k++) {
            Grain &gr = g[k];
            if (!gr.on) continue;
            const float p = gr.pos / gr.len;
            y += 4.0f * p * (1.0f - p) * ring.Read(gr.d); // parabolic window: 0 at both ends
            gr.d += 1.0f - gr.rate;
            gr.pos += 1.0f;
            if (gr.pos >= gr.len) gr.on = false;
        }
        return lowpass.Process(y * norm); // octave-up grains double the top end: cut the fizz
    }
};

// 12 Ouija board: the guitar pushes a planchette over the board; characters it touches nudge the reverb.
// Board is 0..1 both ways (y = 1 at the top). Each letter owns one line in each network. Worked out every
// kModStep samples.
struct Ouija {
    float cx[kOuijaChars], cy[kOuijaChars];
    float lp = 0.0f, env_lo = 0.0f, env_hi = 0.0f, split = 0.1f, env_c = 0.001f; // listening (every sample)
    float px = 0.5f, py = 0.3f, vx = 0.0f, vy = 0.0f, wx = 0.5f, wy = 0.4f; // planchette + idle target
    float letter[26] = {0}, nudge[3][kLines] = {{0}}, lean = 0.0f;
    float dt = 0.0003f, k_pull = 6.0f, k_fric = 3.0f, fade_c = 0.999f, glide_c = 0.01f, lean_c = 0.999f, nudge_smp = 12.0f;
    int on_char = -1, wander = 0;
    uint32_t rng = 777u;
    bool idle = true; // idle: off and fully faded

    void Init(float sr) {
        for (int k = 0; k < 13; k++) { // A..M top arc, N..Z lower arc
            const float x = 0.1f + 0.8f * (float)k / 12.0f, arc = 0.1f * sinf(vpd::kPi * x);
            cx[k] = x;
            cy[k] = 0.62f + arc;
            cx[k + 13] = x;
            cy[k + 13] = 0.40f + arc;
        }
        cx[26] = 0.1f;
        cy[26] = 0.93f;
        cx[27] = 0.9f;
        cy[27] = 0.93f;
        split = 1.0f - expf(-vpd::kTwoPi * kOuijaBrightSplitHz / sr);
        env_c = 1.0f - expf(-1.0f / (0.05f * sr)); // 50 ms level followers
        dt = (float)kModStep / sr;
        const float w = vpd::kTwoPi * kOuijaPullHz;
        k_pull = w * w;
        k_fric = 2.0f * kOuijaFriction * w;
        fade_c = expf(-dt / (kOuijaFadeMs * 0.001f));
        glide_c = 1.0f - expf(-dt / (kOuijaGlideMs * 0.001f));
        lean_c = expf(-dt / (kOuijaLeanFadeMs * 0.001f));
        nudge_smp = kOuijaNudgeMs * 0.001f * sr;
    }
    void Reset() {
        lp = env_lo = env_hi = 0.0f;
        px = 0.5f;
        py = 0.3f;
        vx = vy = 0.0f;
        for (float &v : letter) v = 0.0f;
        for (auto &row : nudge)
            for (float &v : row) v = 0.0f;
        lean = 0.0f;
        on_char = -1;
        wander = 0;
        idle = true;
    }
    float Rand() { return vpd::XorRand(rng); }
    // every sample (only while on): a dark and a bright level follower
    void Listen(float x) {
        lp += split * (x - lp);
        env_lo += env_c * (fabsf(lp) - env_lo);
        env_hi += env_c * (fabsf(x - lp) - env_hi);
    }
    // every kModStep samples. hold = true: freeze where it is (used while Size/Predelay glide, to save CPU)
    void Step(bool on, bool hold) {
        if (hold) return;
        if (!on && idle) return; // switched off and nothing left to fade: costs nothing
        if (on) {
            // where the playing pushes: brightness -> x, level -> y. Quiet: drift toward a slowly wandering spot
            const float level = env_lo + env_hi;
            const float level_db = 20.0f * log10f(level + 1e-9f);
            float tx, ty, pull = k_pull;
            if (level_db > kOuijaLevelMinDb) {
                tx = (env_hi / (level + 1e-9f) - kOuijaBrightMin) / (kOuijaBrightMax - kOuijaBrightMin);
                ty = (level_db - kOuijaLevelMinDb) / (kOuijaLevelMaxDb - kOuijaLevelMinDb);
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
            // which character is under the planchette
            int hit = -1;
            float best = kOuijaHitSize * kOuijaHitSize;
            for (int k = 0; k < kOuijaChars; k++) {
                const float dx = px - cx[k], dy = py - cy[k], d2 = dx * dx + dy * dy;
                if (d2 < best) {
                    best = d2;
                    hit = k;
                }
            }
            if (hit >= 0 && hit < 26) { // a letter
                if (hit != on_char) letter[hit] = fmaxf(letter[hit], 0.6f); // just arrived: a touch
                letter[hit] = fminf(1.0f, letter[hit] + dt * 0.5f); // staying: it grows
            }
            if (hit == 26) lean += (1.0f - lean) * 0.01f; // YES
            if (hit == 27) lean += (-1.0f - lean) * 0.01f; // NO
            on_char = hit;
        }
        // fade everything; lines glide toward their nudge (so switching off glides back too)
        lean *= lean_c;
        if (fabsf(lean) < 1e-4f) lean = 0.0f;
        float target[3][kLines] = {{0}};
        for (int k = 0; k < 26; k++) {
            letter[k] *= fade_c;
            if (letter[k] < 1e-4f) {
                letter[k] = 0.0f;
                continue;
            }
            const float a = letter[k] * nudge_smp;
            target[0][(k * 3) % kLines] += a;
            target[1][(k * 5 + 1) % kLines] -= a;
            target[2][(k * 7 + 2) % kLines] += a;
        }
        for (int n = 0; n < 3; n++)
            for (int i = 0; i < kLines; i++) {
                const float t = fminf(nudge_smp, fmaxf(-nudge_smp, target[n][i]));
                nudge[n][i] += glide_c * (t - nudge[n][i]);
            }
        if (!on) { // fully faded? then park at exactly zero
            bool quiet = lean == 0.0f;
            for (int k = 0; k < 26 && quiet; k++) quiet = letter[k] == 0.0f;
            for (int n = 0; n < 3 && quiet; n++)
                for (int i = 0; i < kLines; i++) quiet = quiet && fabsf(nudge[n][i]) < 1e-3f;
            if (quiet) {
                memset(nudge, 0, sizeof(nudge));
                on_char = -1;
                idle = true;
            }
        } else
            idle = false;
    }
};

// knob targets
float Around1(float k, float lo_x, float hi_x) { return k < 0.5f ? powf(lo_x, 1.0f - 2.0f * k) : powf(hi_x, 2.0f * k - 1.0f); }
float DryTarget(float k) { return k < 0.5f ? 1.0f : 2.0f * (1.0f - k); }
float WetTarget(float k) { return k < 0.5f ? 2.0f * k : 1.0f; }
float DecayTarget(float k) { return Around1(k, kDecayMinX, kDecayMaxX); }
float SizeTarget(float k) { return Around1(k, kSizeMinX, kSizeMaxX); }
float ToneTargetDb(float k) { return (2.0f * k - 1.0f) * kToneRangeDb; }
float CloudTarget(float k) { return powf(k, kCloudCurve); }
float EarlyTarget(float k) { return k < 0.5f ? 2.0f * k : 1.0f + (kEarlyMaxGain - 1.0f) * (2.0f * k - 1.0f); }

// the buffers cleared over the first samples after enabling (chunked, in the audio path)
const struct {
    float *p;
    uint32_t n;
} kClearBufs[] = {
    {s_histMem, kHistLen + 1},
    {s_grainMem, kGrainLen},
    {nullptr, kErLen}, // er_mem is a member; cleared directly
    {&s_lineMem[0][0][0], 3 * kLines * (kLineLen + kLinePad)},
};
constexpr uint32_t kClearTotal = (kHistLen + 1) + kGrainLen + kErLen + 3 * kLines * (kLineLen + kLinePad);

static const char *s_pitchNames[kPitchModes] = {"Smear", "Oct Up", "Fifth", "Oct Dn", "Octaves", "Reverse"};
} // namespace

struct CemeteryVerbModule::Impl {
    static constexpr int kCtrlStep = kModStep;
    vpd::Conditioner inCond, outCond;
    vpd::SoftGate gate;
    Ring history, erHist;
    float er_mem[kErLen] = {0};
    Tap taps_on[kNumTaps];
    int taps_on_n = 0;
    ReflectionFilter reflection;
    Fdn bloom, body, tail;
    FdnEq bloomEq, bodyEq, tailEq;
    ToneTilt toneTilt;
    vpd::OutputLimiter limiter;
    FeedbackBus fbBus;
    GrainCloud cloud;
    Ouija ouija;

    float cKnob = 0.01f, cSize = 0.001f, cBlock = 0.05f, cFreeze = 0.001f, cMod = 0.0001f, cInf = 0.0001f;
    // block-rate
    float decayX = 1.0f, sizeT = 1.0f, preT = 0.0f, dryT = 1.0f, wetT = 1.0f, earlyT = 1.0f, cloudT = 0.0f, shimmerT = 0.0f, infT = 0.0f;
    float modT = 0.0f;
    int mode = 0, fdnRr = 0;
    bool cloudOn = false, shimmer = false, ouijaOn = false, fz = false;
    // per-sample smooths
    float dryG = 1.0f, wetG = 1.0f, earlyG = 1.0f, sizeX = 1.0f, preSmp = 0.0f;
    float modSmp = 0.0f, fdnIn = 1.0f, cloudG = 0.0f, shimmerG = 0.0f, infG = 0.0f, latePrev = 0.0f;
    uint32_t ctrl = 0;
    // early taps without the per-sample position maths: each tap's whole-sample delay and its two
    // interpolation gains, worked out for tapSize/tapPre (-1 = not valid) and reused while Size and
    // Predelay stay put. tapMaxPos: the furthest tap's position, which moves most with Size.
    int tapIdx[kNumTaps];
    float tapGa[kNumTaps], tapGb[kNumTaps];
    float tapSize = -1.0f, tapPre = -1.0f, tapMaxPos = 0.0f;

    void FixTaps(float size, float pre) {
        for (int t = 0; t < taps_on_n; t++) {
            const float dl = pre + taps_on[t].pos * size;
            const int i = (int)dl;
            const float f = dl - (float)i;
            tapIdx[t] = i;
            tapGa[t] = taps_on[t].gain * (1.0f - f);
            tapGb[t] = taps_on[t].gain * f;
        }
        tapSize = size;
        tapPre = pre;
    }
    // The early taps' sums for a chunk of samples (at most one control step), tap by tap: each tap reads
    // one contiguous run of the history, which the data cache handles well (sample by sample, the 103
    // taps scattered over the 256 KB SDRAM history kept evicting each other: the CPU overload on the
    // pedal; the sketch does it per block for the same reason). The history holds the whole chunk
    // already; w0 = its write index before the chunk, so sample k reads with the write index w0 + k + 1.
    // Per sample the same decision as before: while Size or Predelay glide by more than kTapSettle
    // samples (at the furthest tap) every tap is interpolated afresh; closer to the target the
    // precomputed positions are used and refreshed whenever they are kTapTol samples off. The decision
    // is replayed sample by sample, and each sample's sum adds the taps in the same order, so the result
    // does not depend on how the audio is cut into blocks.
    void EarlyTapsChunk(const float *size, const float *pre, int w0, int len, float *out) {
        constexpr float kTapTol = 0.05f, kTapSettle = 4.0f;
        const float *b = history.buf;
        const int mask = history.mask;
        for (int k = 0; k < len; k++) out[k] = 0.0f;
        auto drift = [&](int k) { return fabsf(size[k] - tapSize) * tapMaxPos + fabsf(pre[k] - tapPre); };
        auto away = [&](int k) { return fabsf(size[k] - sizeT) * tapMaxPos + fabsf(pre[k] - preT); };
        int k = 0;
        while (k < len) {
            bool fixed = true;
            if (drift(k) > kTapTol) {
                if (away(k) > kTapSettle) fixed = false;
                else FixTaps(size[k], pre[k]);
            }
            int e = k + 1; // the run of samples that take the same path without a new FixTaps
            while (e < len && (fixed ? drift(e) <= kTapTol : (drift(e) > kTapTol && away(e) > kTapSettle))) e++;
            if (fixed) {
                for (int t = 0; t < taps_on_n; t++) {
                    const float ga = tapGa[t], gb = tapGb[t];
                    const int base = w0 - tapIdx[t]; // At(tapIdx) and At(tapIdx + 1) at sample k, as Ring::Read
                    for (int n = k; n < e; n++) {
                        const int i = base + n;
                        out[n] += ga * b[i & mask] + gb * b[(i - 1) & mask];
                    }
                }
            } else {
                for (int t = 0; t < taps_on_n; t++) {
                    const float g = taps_on[t].gain, tp = taps_on[t].pos;
                    for (int n = k; n < e; n++) {
                        const float dl = pre[n] + tp * size[n];
                        const int ii = (int)dl;
                        const float f = dl - (float)ii;
                        const int i = w0 + n - ii;
                        const float a = b[i & mask], c = b[(i - 1) & mask];
                        out[n] += g * (a + f * (c - a)); // as gain * Ring::Read
                    }
                }
            }
            k = e;
        }
    }

    void PickTaps() {
        taps_on_n = 0;
        for (int t = 0; t < kNumTaps; t++)
            if (fabsf(kTaps[t].gain) >= kEarlyTapMinGain) taps_on[taps_on_n++] = kTaps[t];
        tapMaxPos = 0.0f;
        for (int t = 0; t < taps_on_n; t++) tapMaxPos = fmaxf(tapMaxPos, taps_on[t].pos);
        tapSize = tapPre = -1.0f;
    }
    void ResetSmall() {
        inCond.Reset();
        outCond.Reset();
        gate.Reset();
        history.Reset();
        erHist.Reset();
        for (float &v : er_mem) v = 0.0f;
        reflection.Reset();
        bloom.Reset();
        body.Reset();
        tail.Reset();
        bloomEq.Reset();
        bodyEq.Reset();
        tailEq.Reset();
        toneTilt.Reset();
        limiter.Reset();
        fbBus.Reset();
        cloud.Reset();
        ouija.Reset();
        decayX = 1.0f;
        dryG = wetG = earlyG = sizeX = 1.0f;
        preSmp = modSmp = fdnIn = 1.0f;
        cloudG = shimmerG = infG = latePrev = 0.0f;
        tapSize = tapPre = -1.0f;
        fdnRr = 0;
        ctrl = 0;
    }
};

static const auto s_metaData = [] {
    std::array<ParameterMetaData, CemeteryVerbModule::PARAM_COUNT> params{};

    params[CemeteryVerbModule::MIX] = {
        name : "Mix",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 0,
        midiCCMapping : 119,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[CemeteryVerbModule::DECAY] = {
        name : "Decay",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 1,
        midiCCMapping : 120,
        unit : " x",
        decimals : 2,
        displayFn : [](float v) { return Around1(v, kDecayMinX, kDecayMaxX); }};
    params[CemeteryVerbModule::SIZE] = {
        name : "Size",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 2,
        midiCCMapping : 121,
        unit : " x",
        decimals : 2,
        displayFn : [](float v) { return Around1(v, kSizeMinX, kSizeMaxX); }};
    params[CemeteryVerbModule::TONE] = {
        name : "Tone",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 3,
        midiCCMapping : 122,
        unit : " dB",
        decimals : 1,
        displayFn : [](float v) { return (2.0f * v - 1.0f) * kToneRangeDb; }};
    params[CemeteryVerbModule::EARLY] = {
        name : "Early",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 4,
        midiCCMapping : 123,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(EarlyTarget(v) * 0.5f); }};
    params[CemeteryVerbModule::PREDELAY] = {
        name : "Predelay",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 5,
        midiCCMapping : 124,
        unit : " ms",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Lin(v, 0.0f, kPredelayMaxMs); }};
    params[CemeteryVerbModule::CLOUD] = {
        name : "Cloud",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 125};
    params[CemeteryVerbModule::SHIMMER] = {
        name : "Shimmer",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 126};
    params[CemeteryVerbModule::OUIJA] = {
        name : "Ouija",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 127};
    params[CemeteryVerbModule::PITCH] = {
        name : "Pitch",
        valueType : ParameterValueType::Binned,
        valueBinCount : kPitchModes,
        valueBinNames : s_pitchNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : -1};
    params[CemeteryVerbModule::FREEZE] = {
        name : "Freeze",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : -1};
    params[CemeteryVerbModule::INFINITE] = {
        name : "Infinite",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : -1};

    return params;
}();

CemeteryVerbModule::CemeteryVerbModule() : BaseEffectModule(), m(std::make_unique<Impl>()) {
    m_name = "CemeteryVrb";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

CemeteryVerbModule::~CemeteryVerbModule() {
}

void CemeteryVerbModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    Impl &d = *m;
    const float ctrlRate = sample_rate / (float)Impl::kCtrlStep;
    d.cKnob = vpd::CoefFromMs(kKnobGlideMs, sample_rate);
    d.cSize = vpd::CoefFromMs(kSizeGlideMs, sample_rate);
    d.cBlock = vpd::CoefFromMs(kKnobGlideMs, ctrlRate);
    d.cFreeze = vpd::CoefFromMs(kFreezeFadeMs, sample_rate);
    d.cMod = vpd::CoefFromMs(kSizeGlideMs, sample_rate);
    d.cInf = vpd::CoefFromMs(kInfiniteFadeMs, sample_rate);

    d.inCond.Init(kPreBoostDb, kInputLowcutHz, kInputHicutHz, sample_rate);
    d.outCond.Init(kPostBoostDb, kOutputLowcutHz, kOutputHicutHz, sample_rate);
    d.gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    d.limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);
    d.history.Init(s_histMem, kHistLen);
    d.erHist.Init(d.er_mem, kErLen);
    d.bloom.Init(0, kBloomLens, kBloomDecayS, kBloomDecayHiS, sample_rate);
    d.body.Init(1, kBodyLens, kBodyDecayS, kBodyDecayHiS, sample_rate);
    d.tail.Init(2, kLongLens, kLongDecayS, kLongDecayHiS, sample_rate);
    d.bloomEq.Init(kBloomLevelDb, kBloomLowHz, kBloomLowDb, kBloomHighHz, kBloomHighDb, sample_rate);
    d.bodyEq.Init(kBodyLevelDb, kBodyLowHz, kBodyLowDb, kBodyHighHz, kBodyHighDb, sample_rate);
    d.tailEq.Init(kLongLevelDb, kLongLowHz, kLongLowDb, kLongHighHz, kLongHighDb, sample_rate);
    d.toneTilt.Init(sample_rate);
    d.fbBus.Init(sample_rate);
    d.cloud.Init(sample_rate);
    d.ouija.Init(sample_rate);
    d.PickTaps();

    d.sizeT = SizeTarget(GetParameterAsFloat(SIZE));
    d.preT = GetParameterAsFloat(PREDELAY) * kPredelayMaxMs * 0.001f * sample_rate;
    d.sizeX = d.sizeT;
    d.preSmp = d.preT;
    d.modT = kModDepthMs * 0.001f * sample_rate;
    d.modSmp = d.modT;
    d.ctrl = 0;
}

// Once per kCtrlStep samples: read the parameters into targets and run the block-rate parts (decay
// glide, the FDN line lengths / decay filters / LFOs, the Ouija board). Keyed on a sample counter, not
// on the call, so the block and per-sample paths stay identical.
void CemeteryVerbModule::ControlStep() {
    Impl &d = *m;
    const float sr = GetSampleRate();
    const float mix = GetParameterAsFloat(MIX);
    d.dryT = DryTarget(mix);
    d.wetT = WetTarget(mix);
    vpd::Fonepole(d.decayX, DecayTarget(GetParameterAsFloat(DECAY)), d.cBlock);
    d.toneTilt.SetDb(ToneTargetDb(GetParameterAsFloat(TONE)));
    d.cloudOn = GetParameterAsBool(CLOUD);
    d.shimmer = d.cloudOn && GetParameterAsBool(SHIMMER);
    d.mode = GetParameterAsBinnedValue(PITCH) - 1;
    if (d.mode < 0) d.mode = 0;
    if (d.mode >= kPitchModes) d.mode = kPitchModes - 1;
    d.earlyT = d.cloudOn ? 1.0f : EarlyTarget(GetParameterAsFloat(EARLY));
    d.cloudT = d.cloudOn ? CloudTarget(GetParameterAsFloat(EARLY)) : 0.0f;
    d.shimmerT = d.shimmer ? CloudTarget(GetParameterAsFloat(EARLY)) * kShimmerFbMax : 0.0f;
    d.infT = GetParameterAsBool(INFINITE) ? kInfiniteFb : 0.0f;
    d.sizeT = SizeTarget(GetParameterAsFloat(SIZE));
    d.preT = GetParameterAsFloat(PREDELAY) * kPredelayMaxMs * 0.001f * sr;
    d.ouijaOn = GetParameterAsBool(OUIJA);
    d.modT = (d.ouijaOn ? kDriftDepthMs : kModDepthMs) * 0.001f * sr;
    d.fz = GetParameterAsBool(FREEZE) && !GetParameterAsBool(INFINITE);
    d.gate.Update();

    const bool gliding = fabsf(d.sizeX - d.sizeT) > 1e-4f || fabsf(d.preSmp - d.preT) > 1e-3f;
    const int rr = d.fdnRr;
    d.fdnRr = (d.fdnRr + 1) % 3; // decay filters: one network per step
    d.bloom.Update(d.sizeX, d.decayX, rr == 0, sr);
    d.body.Update(d.sizeX, d.decayX, rr == 1, sr);
    d.tail.Update(d.sizeX, d.decayX, rr == 2, sr);
    d.ouija.Step(d.ouijaOn, gliding); // holds still while Size/Predelay glide
    d.cloud.lean = d.ouija.lean;
    d.bloom.Modulate(d.modSmp, d.ouija.nudge[0]);
    d.body.Modulate(d.modSmp, d.ouija.nudge[1]);
    d.tail.Modulate(d.modSmp, d.ouija.nudge[2]);
}

// The audio in chunks that end at the next control step (16 samples at most), in three passes: the
// input side (Size/Predelay glides, the conditioned input into the history, the chunked clear), then
// the early taps tap by tap (EarlyTapsChunk), then the rest sample by sample. A chunk never spans a
// control step, so the result is the same however the audio is cut into blocks.
void CemeteryVerbModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    Impl &d = *m;
    const float sr = GetSampleRate();
    const float smpPerMs = sr * 0.001f;
    float dryC[Impl::kCtrlStep], sizeC[Impl::kCtrlStep], preC[Impl::kCtrlStep], tapsC[Impl::kCtrlStep];
    bool clearC[Impl::kCtrlStep];
    size_t i = 0;
    while (i < n) {
        if ((d.ctrl & (Impl::kCtrlStep - 1)) == 0) ControlStep();
        const int len = (int)std::min(n - i, (size_t)(Impl::kCtrlStep - (d.ctrl & (Impl::kCtrlStep - 1))));
        d.ctrl += (uint32_t)len;
        const int w0 = d.history.w;

        // pass 1: the input side, sample by sample
        for (int k = 0; k < len; k++) {
            // Size/Predelay glides land on their targets (a plain one-pole stalls short of them, which kept
            // the Ouija board and the early-tap fast path waiting for the glide to end); the last stretch
            // moves at most 0.03 samples per sample at the furthest tap, inaudible
            vpd::GlideTo(d.sizeX, d.sizeT, d.cSize, 1e-6f);
            vpd::GlideTo(d.preSmp, d.preT, d.cSize, 1e-3f);
            sizeC[k] = d.sizeX;
            preC[k] = d.preSmp;
            const float raw = 0.5f * (inL[i + k] + inR[i + k]); // mono: average the two input channels
            dryC[k] = d.gate.Process(d.inCond.Process(raw));
            clearC[k] = m_clearing;
            if (m_clearing) { // one sample's share of clearing the big buffers, ahead of the history write
                uint32_t pos = m_clearPos, remaining = kClearPerSample, off = 0;
                for (const auto &b : kClearBufs) {
                    if (remaining == 0) break;
                    if (pos >= off + b.n) {
                        off += b.n;
                        continue;
                    }
                    const uint32_t local = pos > off ? pos - off : 0;
                    const uint32_t count = (uint32_t)fminf((float)(b.n - local), (float)remaining);
                    if (b.p != nullptr) memset(b.p + local, 0, count * sizeof(float));
                    else memset(d.er_mem + local, 0, count * sizeof(float));
                    remaining -= count;
                    off += b.n;
                }
                m_clearPos += kClearPerSample;
                if (m_clearPos >= kClearTotal) m_clearing = false;
            }
            d.history.Write(dryC[k]);
        }

        // pass 2: 2 early taps, the measured echo pattern, stretched by Size and pushed back by Predelay
        d.EarlyTapsChunk(sizeC, preC, w0, len, tapsC);

        // pass 3: the rest, sample by sample
        for (int k = 0; k < len; k++, i++) {
            vpd::Fonepole(d.dryG, d.dryT, d.cKnob);
            vpd::Fonepole(d.wetG, d.wetT, d.cKnob);
            vpd::Fonepole(d.earlyG, d.earlyT, d.cKnob);
            vpd::Fonepole(d.modSmp, d.modT, d.cMod);
            vpd::Fonepole(d.fdnIn, d.fz ? 0.0f : 1.0f, d.cFreeze);
            const float freezeAmt = 1.0f - d.fdnIn;
            vpd::Fonepole(d.cloudG, d.cloudT, d.cKnob);
            vpd::Fonepole(d.shimmerG, d.shimmerT, d.cKnob);
            vpd::Fonepole(d.infG, d.infT, d.cInf);
            const float dry = dryC[k], sizeX = sizeC[k];

            if (clearC[k]) { // clearing: the wet path is muted, the dry part passes as after the clear
                const float out = d.limiter.Process(d.outCond.Process(d.dryG * dry));
                outL[i] = out;
                outR[i] = out;
                continue;
            }

            const bool gliding = fabsf(sizeX - d.sizeT) > 1e-4f || fabsf(preC[k] - d.preT) > 1e-3f;
            if (d.ouijaOn && !gliding) d.ouija.Listen(dry);

            const float er = d.reflection.Process(tapsC[k]); // 3

            const float fb = d.fbBus.Process(d.latePrev); // 10 (last sample's tail)
            const bool cloudRun = d.cloudOn || d.cloudG > 1e-6f || d.shimmerG > 1e-6f; // skip once fully faded out
            const float grains = d.cloud.Process(d.shimmer ? fb : dry, d.mode, sizeX, cloudRun, sr); // 11
            const float grainSend = grains * (d.shimmer ? d.shimmerG : d.cloudG * kCloudSend);
            d.erHist.Write((er + grainSend) * d.fdnIn + d.infG * fb);
            const float late = d.bloomEq.Process(d.bloom.Process(d.erHist.Read(kBloomPredelayMs * smpPerMs * sizeX), freezeAmt)) // 4, 5
                               + d.bodyEq.Process(d.body.Process(d.erHist.Read(kBodyPredelayMs * smpPerMs * sizeX), freezeAmt))
                               + d.tailEq.Process(d.tail.Process(d.erHist.Read(kLongPredelayMs * smpPerMs * sizeX), freezeAmt));
            d.latePrev = late;
            const float wet = d.toneTilt.Process(d.earlyG * er + late + d.cloudG * kCloudDirect * grains); // 6
            const float mixed = d.dryG * dry + d.wetG * wet; // 7
            const float out = d.limiter.Process(d.outCond.Process(mixed)); // 7b, 7c, 8
            outL[i] = out;
            outR[i] = out;
        }
    }
}

void CemeteryVerbModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void CemeteryVerbModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void CemeteryVerbModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void CemeteryVerbModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

// Switching the reverb on starts from silence: the lines still hold what was played the last time it
// was on, which would otherwise come back as a burst of echoes. Not while the tail is still ringing
// out (Trails).
void CemeteryVerbModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        m->ResetSmall();
        // start Size, Predelay and the modulation depth at the current settings (no glide from a
        // default after switching on, which bent the pitch of the first notes)
        Impl &d = *m;
        const float smpPerMs = GetSampleRate() * 0.001f;
        d.sizeT = d.sizeX = SizeTarget(GetParameterAsFloat(SIZE));
        d.preT = d.preSmp = GetParameterAsFloat(PREDELAY) * kPredelayMaxMs * smpPerMs;
        d.modT = d.modSmp = (GetParameterAsBool(OUIJA) ? kDriftDepthMs : kModDepthMs) * smpPerMs;
        m_clearing = true;
        m_clearPos = 0;
    }
}

void CemeteryVerbModule::AlternateFootswitchPressed() { vpd::FreezePressed(*this, FREEZE, m_freezeSaved); }

void CemeteryVerbModule::AlternateFootswitchReleased() { vpd::FreezeReleased(*this, FREEZE, m_freezeSaved); }
