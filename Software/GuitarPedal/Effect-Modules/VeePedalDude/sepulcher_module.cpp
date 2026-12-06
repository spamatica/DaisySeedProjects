// Sepulcher: port of Sepulcher by VeePedalDude (https://github.com/VeePedalDude/CompletedFX, MIT).
// Three-body gravity orbit (Velocity-Verlet) steering a per-band comb, a gravity phaser, a sub and
// a reversible octave-up shimmer halo. Slingshot while the second footswitch is held.
#include "sepulcher_module.h"
#include "vpd_common.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -65.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kOrbitTickHz = 15.625f, kTimeScale = 0.5f, kSimRateMin = 0.1f, kSimRateMax = 2.1f;
constexpr float kGBase = 0.00001f, kGravityRange = 100.0f, kSoftening = 0.01f, kDamping = 0.9995f;
constexpr float kChaosLockDamp = 0.997f, kCenterPull = 0.00001f, kChaosLockPull = 0.000045f;
constexpr float kEccentricMax = 0.00006f, kMassSwing = 1.8f, kCollisionDist = 0.10f;
constexpr float kSlingshotKick = 0.004f, kSlingshotSettleMs = 2000.0f, kSettlePull = 0.004f;
constexpr float kWellMassMin = 2.0f, kWellMassSpan = 8.0f;
constexpr float kPhaserLowHz = 200.0f, kPhaserHighHz = 2500.0f, kPhaserFeedback = 0.6f, kPhaserDepthCurve = 2.0f, kPhaserLowcutHz = 200.0f;
constexpr float kDelayShortMs = 0.5f, kDelayLongMs = 25.0f, kDelayGlideMs = 20.0f;
constexpr float kFeedbackMax = 0.98f, kLoopCeiling = 0.7f, kCollisionGrit = 0.2f, kVelocityLift = 2.0f, kVelocityLiftMax = 1.5f;
constexpr float kSubLevel = 0.7f, kSubTrackHz = 300.0f, kSubToneHz = 600.0f, kSubHyst = 0.15f;
constexpr float kRingLevel = 0.12f;
constexpr float kHaloPitch = 2.0f, kHaloLevel = 0.8f, kHaloGrainMs = 80.0f, kHaloDistanceMs = 21.0f, kHaloHicutHz = 7000.0f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f;

constexpr int kBodies = 3;
constexpr int kCombSize = 2048;  // samples per comb buffer (42 ms at 48 kHz)
constexpr int kHaloSize = 32768; // samples in the halo buffer (0.68 s at 48 kHz)

// the halo buffer is large: SDRAM, single-instance only
float DSY_SDRAM_BSS s_haloBuf[kHaloSize];

float PhaserDepthTarget(float k) { return 1.0f - powf(1.0f - k, kPhaserDepthCurve); }
float PhaserFeedbackTarget(float k) { return kPhaserFeedback * k; }
float FeedbackTarget(float k) { return kFeedbackMax * k; }
float HaloTarget(float k) { return kHaloLevel * k; }

struct OrbitPreset {
    float x[3], y[3], vx[3], vy[3];
};
const OrbitPreset kPresets[3] = {
    {{0.97000436f, -0.97000436f, 0.0f}, {-0.24308753f, -0.24308753f, 0.48617506f}, {0.4662036850f, 0.4662036850f, -0.93240737f}, {0.4323657300f, 0.4323657300f, -0.86473146f}},
    {{-0.6f, 0.6f, 0.0f}, {-0.35f, -0.35f, 0.70f}, {0.18f, 0.18f, -0.36f}, {-0.30f, 0.30f, 0.0f}},
    {{-0.25f, 0.80f, -0.55f}, {0.60f, -0.10f, -0.35f}, {0.20f, -0.15f, 0.10f}, {-0.05f, 0.18f, -0.22f}},
};
const char *s_presetNames[3] = {"Figure-8", "Triangle", "Chaos"};

struct Body {
    float x, y, vx, vy, mass, base_mass, mass_drive, envelope, collision, attraction_to[kBodies];
};
struct OrbitInputs {
    float gravity, rate, feedback, eccentric, settle;
    bool chaos_lock, well, collision, sling;
};

struct Orbits {
    Body b[kBodies];
    int preset = 0;
    float energy = 0.0f, clock = 0.0f, well_x = 0.5f, well_y = 0.5f, well_mass = 0.0f;
    float centroid_x = 0.5f, centroid_y = 0.5f, ang_mom = 0.0f, avg_dist = 0.3f, dist_var = 0.0f, spread = 0.5f;
    float window_skew = 0.5f, window_shape = 1.0f, ring_drive = 0.0f, ring_symmetry = 0.5f, ring_tone = 0.3f;
    float phase_breath = 0.0f, delay_breath = 0.0f, sub_depth = 0.0f, filter_breath[kBodies] = {0, 0, 0};
    float sr = 48000.0f, tick = 0.0625f; // orbit ticks per control step

    float PerTick(float per_tick_coef) const { return 1.0f - powf(1.0f - per_tick_coef, tick); }
    float OnePole(float hz) const { return 1.0f - expf(-vpd::kTwoPi * fminf(hz, 20000.0f) / sr); }

    void Init(int p, float sr_) {
        sr = sr_;
        preset = p;
        const OrbitPreset &o = kPresets[p];
        const float span = 0.35f, v_scale = 0.01f * span;
        for (int i = 0; i < kBodies; i++) {
            Body &q = b[i];
            q.x = 0.5f + o.x[i] * span;
            q.y = 0.5f + o.y[i] * span;
            q.vx = o.vx[i] * v_scale;
            q.vy = o.vy[i] * v_scale;
            q.base_mass = 0.3f + 0.1f * (float)i;
            q.mass = q.base_mass;
            q.mass_drive = 0.0f;
            q.envelope = 0.0f;
            q.collision = 0.0f;
            for (int j = 0; j < kBodies; j++) q.attraction_to[j] = 0.0f;
        }
    }

    void Forces(const OrbitInputs &in, float fx[kBodies], float fy[kBodies], bool record) {
        const float G = kGBase * (1.0f + in.gravity * kGravityRange);
        const float lo = 0.06f, hi = 0.94f, edge_k = 0.0008f;
        const float theta = preset == 0 ? 0.10f : preset == 1 ? 1.00f : clock * vpd::kTwoPi * 0.15f;
        const float cth = cosf(theta), sth = sinf(theta), ecc = in.eccentric * kEccentricMax;
        const float pull = kCenterPull + (in.chaos_lock ? kChaosLockPull : 0.0f) + kSettlePull * in.settle;
        for (int i = 0; i < kBodies; i++) {
            const float x = b[i].x, y = b[i].y;
            fx[i] = (0.5f - x) * pull;
            fy[i] = (0.5f - y) * pull;
            if (x < lo) fx[i] += (lo - x) * edge_k;
            if (x > hi) fx[i] -= (x - hi) * edge_k;
            if (y < lo) fy[i] += (lo - y) * edge_k;
            if (y > hi) fy[i] -= (y - hi) * edge_k;
            const float dx = x - 0.5f, dy = y - 0.5f;
            const float u = cth * dx + sth * dy, v = -sth * dx + cth * dy;
            const float fu = -ecc * u, fv = ecc * v;
            fx[i] += cth * fu - sth * fv;
            fy[i] += sth * fu + cth * fv;
        }
        for (int i = 0; i < kBodies; i++) {
            for (int j = i + 1; j < kBodies; j++) {
                const float dx = b[j].x - b[i].x, dy = b[j].y - b[i].y;
                const float d2 = dx * dx + dy * dy + kSoftening, d = sqrtf(d2), inv = 1.0f / d;
                if (record) {
                    b[i].attraction_to[j] = inv;
                    b[j].attraction_to[i] = inv;
                }
                float pair = G * b[i].mass * b[j].mass * inv / d2;
                if (in.collision && d < kCollisionDist) {
                    if (record) {
                        const float c = (kCollisionDist - d) * 10.0f;
                        b[i].collision = fmaxf(b[i].collision, c);
                        b[j].collision = fmaxf(b[j].collision, c);
                    }
                    if (d < 0.5f * kCollisionDist) pair *= -2.0f;
                }
                fx[i] += pair * dx;
                fy[i] += pair * dy;
                fx[j] -= pair * dx;
                fy[j] -= pair * dy;
            }
        }
        if (in.well && well_mass > 0.0f) {
            for (int i = 0; i < kBodies; i++) {
                const float dx = well_x - b[i].x, dy = well_y - b[i].y, d2 = dx * dx + dy * dy + kSoftening;
                const float pair = G * b[i].mass * well_mass * 5.0f / (sqrtf(d2) * d2);
                fx[i] += pair * dx;
                fy[i] += pair * dy;
            }
        }
    }

    void Tick(const OrbitInputs &in, float ctrlMs) {
        well_mass = in.well ? kWellMassMin + in.feedback * kWellMassSpan : 0.0f;
        well_x = 0.5f + 0.2f * sinf(clock * 0.5f);
        well_y = 0.5f + 0.2f * cosf(clock * 0.3f);

        float dt = kTimeScale * (kSimRateMin + in.rate * (kSimRateMax - kSimRateMin)) * tick;
        const float coll_decay = powf(0.95f, tick), atk = PerTick(0.22f), rel = PerTick(0.05f);
        for (int i = 0; i < kBodies; i++) {
            Body &q = b[i];
            q.collision *= coll_decay;
            const float target = vpd::Clamp(q.envelope, 0.0f, 1.0f);
            q.mass_drive += (target > q.mass_drive ? atk : rel) * (target - q.mass_drive);
            q.mass = fmaxf(0.05f, q.base_mass + q.mass_drive * kMassSwing);
        }
        float fx0[kBodies], fy0[kBodies], fx1[kBodies], fy1[kBodies];
        Forces(in, fx0, fy0, true);
        float max_acc = 0.0f;
        for (int i = 0; i < kBodies; i++) max_acc = fmaxf(max_acc, sqrtf(fx0[i] * fx0[i] + fy0[i] * fy0[i]) / b[i].mass);
        if (max_acc > 0.18f) dt = fmaxf(dt * 0.18f / max_acc, dt * 0.2f);
        for (int i = 0; i < kBodies; i++) {
            Body &q = b[i];
            q.vx += 0.5f * fx0[i] / q.mass * dt;
            q.vy += 0.5f * fy0[i] / q.mass * dt;
            q.x = vpd::Clamp(q.x + q.vx * dt, 0.02f, 0.98f);
            q.y = vpd::Clamp(q.y + q.vy * dt, 0.02f, 0.98f);
        }
        Forces(in, fx1, fy1, false);
        const float damp = in.sling ? 1.0f : powf(kDamping * (in.chaos_lock ? kChaosLockDamp : 1.0f) * (1.0f - 0.03f * in.settle), tick);
        const float cx = (b[0].x + b[1].x + b[2].x) / 3.0f, cy = (b[0].y + b[1].y + b[2].y) / 3.0f;
        energy = 0.0f;
        for (int i = 0; i < kBodies; i++) {
            Body &q = b[i];
            q.vx = (q.vx + 0.5f * fx1[i] / q.mass * dt) * damp;
            q.vy = (q.vy + 0.5f * fy1[i] / q.mass * dt) * damp;
            if (in.sling) {
                const float dx = q.x - cx, dy = q.y - cy, d = sqrtf(dx * dx + dy * dy) + 1e-4f;
                q.vx += kSlingshotKick * tick * dx / d;
                q.vy += kSlingshotKick * tick * dy / d;
            }
            energy += 0.5f * q.mass * (q.vx * q.vx + q.vy * q.vy);
        }
        clock += 0.003f * (1.0f + energy * 10.0f) * tick;
        if (clock > 1.0f) clock -= 1.0f;
        Geometry();
    }

    void Geometry() {
        const float c05 = PerTick(0.05f), c06 = PerTick(0.06f);
        centroid_x = (b[0].x + b[1].x + b[2].x) / 3.0f;
        centroid_y = (b[0].y + b[1].y + b[2].y) / 3.0f;
        ang_mom = 0.0f;
        for (int i = 0; i < kBodies; i++) ang_mom += (b[i].x - centroid_x) * b[i].vy - (b[i].y - centroid_y) * b[i].vx;
        float d[3];
        for (int i = 0; i < 3; i++) {
            const Body &p = b[i], &q = b[(i + 1) % 3];
            d[i] = sqrtf((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y));
        }
        avg_dist = (d[0] + d[1] + d[2]) / 3.0f;
        spread = avg_dist;
        dist_var = (fabsf(d[0] - avg_dist) + fabsf(d[1] - avg_dist) + fabsf(d[2] - avg_dist)) / 3.0f;
        float to_center = 0.0f;
        for (int i = 0; i < kBodies; i++) {
            const float dx = b[i].x - centroid_x, dy = b[i].y - centroid_y;
            filter_breath[i] += c05 * (sqrtf(dx * dx + dy * dy) * 0.015f - filter_breath[i]);
            to_center += sqrtf((b[i].x - 0.5f) * (b[i].x - 0.5f) + (b[i].y - 0.5f) * (b[i].y - 0.5f)) / (float)kBodies;
        }
        const float coll = b[0].collision + b[1].collision + b[2].collision;
        window_skew += c05 * (vpd::Clamp(0.5f + ang_mom * 4.0f, 0.42f, 0.58f) - window_skew);
        window_shape += c05 * (1.0f + (0.3f - fminf(avg_dist, 0.3f)) * 0.5f - window_shape);
        window_shape = fminf(window_shape + coll * 0.15f * tick, 1.3f);
        ring_drive += c05 * (fminf(energy * 0.08f, 0.08f) - ring_drive);
        ring_drive = fminf(ring_drive + coll * 0.06f * tick, 0.15f);
        ring_symmetry += c05 * (centroid_x - ring_symmetry);
        ring_tone += c05 * (0.25f + dist_var * 0.3f - ring_tone);
        phase_breath += c05 * ((centroid_y - 0.5f) * 0.025f - phase_breath);
        delay_breath += c05 * (vpd::Clamp(ang_mom * 0.003f, -0.0008f, 0.0008f) - delay_breath);
        sub_depth += c06 * (vpd::Clamp(1.0f - to_center / 0.35f, 0.0f, 1.0f) - sub_depth);
    }

    float EnergyN() const { return vpd::Clamp(energy * 18.0f, 0.0f, 1.0f); }
    float ChaosN() const { return vpd::Clamp(dist_var * 3.0f, 0.0f, 1.0f); }
    float CollisionN() const { return vpd::Clamp((b[0].collision + b[1].collision + b[2].collision) * 0.08f, 0.0f, 1.0f); }
};

// 1 Gravity phaser: 4 allpass stages, notch centre from how tightly the bodies are packed
struct GravityPhaser {
    float x1[4] = {0}, y1[4] = {0}, last = 0.0f, low = 0.0f, x_low = 0.0f, lowcut = 0.03f;
    vpd::Ramp coef;
    void Init(float sr) { lowcut = vpd::OnePoleCoef(kPhaserLowcutHz, sr); }
    void Place(float spread, float breath, float sr, int n) {
        const float t = vpd::Clamp(spread / 0.6f + breath * 20.0f, 0.0f, 1.0f);
        const float hz = kPhaserHighHz * powf(kPhaserLowHz / kPhaserHighHz, t);
        const float k = tanf(vpd::kPi * hz / sr);
        coef.To((k - 1.0f) / (k + 1.0f), n);
    }
    float Process(float x, float amount, float fb) {
        x_low += lowcut * (x - x_low);
        low += lowcut * (last - low);
        const float in = x_low + sqrtf(1.0f - fb) * (x - x_low) + fb * (last - low);
        const float c = coef.Next();
        float s = in;
        for (int i = 0; i < 4; i++) {
            const float y = c * s + x1[i] - c * y1[i];
            x1[i] = s;
            y1[i] = y;
            s = y;
        }
        last = s;
        return x + amount * (0.5f * (in + s) - x);
    }
    void Reset() {
        for (int i = 0; i < 4; i++) x1[i] = y1[i] = 0.0f;
        last = low = x_low = 0.0f;
        coef.Jump(0.0f);
    }
};

// 2 Band split: three bodies, three bands, crossovers ride the orbit
struct BandSplit {
    float lp1 = 0.0f, lp2 = 0.0f, c1 = 0.02f, c2 = 0.2f;
    void Place(const Orbits &o) {
        c1 = o.OnePole(150.0f + o.centroid_y * 100.0f);
        c2 = o.OnePole(1500.0f + fabsf(o.b[0].y - o.b[2].y) * 1000.0f);
    }
    void Process(float x, float band[kBodies]) {
        lp1 += c1 * (x - lp1);
        const float hp1 = x - lp1;
        lp2 += c2 * (hp1 - lp2);
        band[0] = lp1;
        band[1] = lp2;
        band[2] = hp1 - lp2;
    }
    void Reset() { lp1 = lp2 = 0.0f; }
};

struct BandTone {
    float fb_hp, fb_lp, out_hp, out_lp, tilt, sat_amt, sat_drive, sat_bias;
};

struct ToneMap {
    static void Targets(const Orbits &o, BandTone t[kBodies]) {
        const float energy = o.EnergyN(), chaos = o.ChaosN(), coll = o.CollisionN();
        const float tight = vpd::Clamp((0.30f - o.avg_dist) / 0.30f, 0.0f, 1.0f);
        const float cent_x = (o.centroid_x - 0.5f) * 2.0f, cent_y = (o.centroid_y - 0.5f) * 2.0f;
        const float FB_HP_BASE[3] = {22.0f, 70.0f, 160.0f}, FB_HP_SPAN[3] = {130.0f, 240.0f, 520.0f};
        const float FB_LP_BASE[3] = {12000.0f, 9000.0f, 7000.0f}, FB_LP_DROP[3] = {7000.0f, 6500.0f, 5200.0f};
        const float OUT_HP_BASE[3] = {18.0f, 60.0f, 140.0f}, OUT_HP_SPAN[3] = {90.0f, 220.0f, 520.0f};
        const float OUT_LP_MIN[3] = {250.0f, 500.0f, 1200.0f}, OUT_LP_MAX[3] = {2400.0f, 5200.0f, 11000.0f};
        const float TILT_BASE[3] = {0.06f, 0.10f, 0.14f}, TILT_MAX[3] = {0.28f, 0.42f, 0.55f};
        const float BIAS_SCALE[3] = {0.65f, 1.0f, 1.10f};
        for (int i = 0; i < kBodies; i++) {
            t[i].fb_hp = o.OnePole(FB_HP_BASE[i] + FB_HP_SPAN[i] * (0.55f * tight + 0.35f * energy + 0.25f * chaos));
            t[i].fb_lp = o.OnePole(fmaxf(900.0f, FB_LP_BASE[i] - FB_LP_DROP[i] * (0.65f * chaos + 0.35f * energy)));
            const float bright = vpd::Clamp(o.b[i].y + o.filter_breath[i] * 2.0f, 0.0f, 1.0f);
            t[i].out_lp = o.OnePole(vpd::Clamp(vpd::Lerp(OUT_LP_MIN[i], OUT_LP_MAX[i], bright) * (0.85f + 0.25f * energy), OUT_LP_MIN[i], OUT_LP_MAX[i]));
            t[i].out_hp = o.OnePole(OUT_HP_BASE[i] + OUT_HP_SPAN[i] * (0.50f * tight + 0.25f * energy + 0.25f * chaos));
            t[i].tilt = vpd::Clamp(TILT_BASE[i] + 0.22f * energy + 0.18f * chaos + 0.10f * vpd::Clamp(cent_y * 0.5f + 0.5f, 0.0f, 1.0f), 0.0f, TILT_MAX[i]);
            t[i].sat_amt = vpd::Clamp(0.04f + 0.26f * energy + 0.40f * coll, 0.0f, 0.75f);
            t[i].sat_drive = 1.15f + 3.2f * t[i].sat_amt;
            t[i].sat_bias = vpd::Clamp(0.06f * cent_x * BIAS_SCALE[i] + coll * 0.02f * (i == 2 ? 1.0f : -0.5f), -0.10f, 0.10f);
        }
    }
};

// 3 Comb voice: a body's band, delayed by its orbit position, fed back through HP > LP
struct CombVoice {
    float buf[kCombSize] = {0};
    int w = 0;
    float delay = 480.0f, attraction = 0.0f, vel_lift = 1.0f, grit = 0.0f;
    float fb_hp = 0.0f, fb_lp = 0.0f, out_hp = 0.0f, out_lp = 0.0f;
    BandTone tone = {0.01f, 0.5f, 0.01f, 0.3f, 0.12f, 0.0f, 1.2f, 0.0f};
    vpd::Ramp target;
    float samples_per_ms = 48.0f;
    uint32_t rng = 0x6C8E9CFBu;
    float Noise() { return vpd::XorRand(rng) * 2.0f - 1.0f; }
    void Place(const Body &q, float breath, float tone_c, const BandTone &t, float velocity, int ctrlSamples) {
        const float ms = kDelayShortMs + (q.x - 0.02f) / 0.96f * (kDelayLongMs - kDelayShortMs) + breath * 500.0f;
        float attract = 0.0f;
        for (int j = 0; j < kBodies; j++) attract += q.attraction_to[j] * 0.1f;
        const float c = 1.0f - powf(0.99f, (float)ctrlSamples);
        attraction += c * (fminf(attract, 0.5f) - attraction);
        target.To(fmaxf(2.0f, ms * samples_per_ms * (1.0f + attraction * 0.2f)), ctrlSamples);
        tone.fb_hp += tone_c * (t.fb_hp - tone.fb_hp);
        tone.fb_lp += tone_c * (t.fb_lp - tone.fb_lp);
        tone.out_hp += tone_c * (t.out_hp - tone.out_hp);
        tone.out_lp += tone_c * (t.out_lp - tone.out_lp);
        tone.tilt += tone_c * (t.tilt - tone.tilt);
        tone.sat_amt += tone_c * (t.sat_amt - tone.sat_amt);
        tone.sat_drive += tone_c * (t.sat_drive - tone.sat_drive);
        tone.sat_bias += tone_c * (t.sat_bias - tone.sat_bias);
        vel_lift += c * (fminf(1.0f + velocity * kVelocityLift, kVelocityLiftMax) - vel_lift);
    }
    float Process(float in, float wet, float fb, float glide, float collision, Body &q) {
        const float a = fabsf(in);
        q.envelope = a > q.envelope ? a : q.envelope * 0.9997f;
        delay += glide * (target.Next() - delay);
        float pos = (float)w - delay;
        if (pos < 0.0f) pos += (float)kCombSize;
        const int i = (int)pos;
        const float f = pos - (float)i;
        const int i0 = i & (kCombSize - 1);
        const float d = buf[i0] + (buf[(i0 + 1) & (kCombSize - 1)] - buf[i0]) * f;
        fb_hp += tone.fb_hp * (d - fb_hp);
        fb_lp += tone.fb_lp * ((d - fb_hp) - fb_lp);
        float noise = 0.0f;
        if (collision > 0.01f) {
            grit += 0.1f * (collision - grit);
            noise = Noise() * grit * kCollisionGrit;
        }
        buf[w] = vpd::SoftBound(in + fb * fb_lp + noise, kLoopCeiling);
        w = (w + 1) & (kCombSize - 1);
        out_hp += tone.out_hp * (d - out_hp);
        out_lp += tone.out_lp * (d - out_lp);
        float y = out_lp + (d - out_hp) * tone.tilt;
        if (tone.sat_amt > 0.001f) {
            const float s = tanhf((y + tone.sat_bias) * tone.sat_drive) - tanhf(tone.sat_bias * tone.sat_drive);
            y += tone.sat_amt * (s - y);
        }
        return vpd::Lerp(in, y * vel_lift, wet);
    }
    void Clear() {
        for (int i = 0; i < kCombSize; i++) buf[i] = 0.0f;
        w = 0;
        fb_hp = fb_lp = out_hp = out_lp = 0.0f;
        grit = 0.0f;
        delay = 480.0f;
        target.Jump(480.0f);
    }
};

// 4 Sub: flip-flop divide-by-two, tracked with hysteresis
struct SubOctave {
    float lp1 = 0.0f, lp2 = 0.0f, env = 0.0f, state = 1.0f, tone = 0.0f, tone2 = 0.0f;
    float track_c = 0.03f, tone_c = 0.05f, rel_c = 0.001f;
    bool armed = false;
    void Init(float sr) {
        track_c = vpd::OnePoleCoef(kSubTrackHz, sr);
        tone_c = vpd::OnePoleCoef(kSubToneHz, sr);
        rel_c = 1.0f - expf(-1.0f / (0.05f * sr));
    }
    float Process(float x) {
        lp1 += track_c * (x - lp1);
        lp2 += track_c * (lp1 - lp2);
        const float a = fabsf(lp2);
        env = a > env ? a : env + rel_c * (a - env);
        const float h = kSubHyst * env;
        if (lp2 < -h) armed = true;
        else if (armed && lp2 > h) {
            armed = false;
            state = -state;
        }
        tone += tone_c * (state * env - tone);
        tone2 += tone_c * (tone - tone2);
        return tone2;
    }
    void Reset() {
        lp1 = lp2 = env = tone = tone2 = 0.0f;
        state = 1.0f;
        armed = false;
    }
};

// 5 Ringer: rectified ring grit, louder as the orbit gets energetic
struct Ringer {
    float pre = 0.0f, rect = 0.0f, post = 0.0f;
    float Process(float x, const Orbits &o) {
        if (o.ring_drive < 0.003f) return 0.0f;
        pre += (x - pre) * o.ring_tone;
        rect += (fabsf(pre + (o.ring_symmetry - 0.5f) * 0.15f) - rect) * (0.25f + o.ring_drive * 0.5f);
        post += (pre * rect - post) * (0.15f + o.ring_tone * 0.2f);
        return post * o.ring_drive;
    }
    void Reset() { pre = rect = post = 0.0f; }
};

// 6 Shimmer halo: two overlapping grains at HALO_PITCH, steered by the orbits; Reverse plays them backwards
struct Halo {
    int w = 0;
    float phase = 0.0f, inc = 0.0003f, lp = 0.0f, lp_c = 0.5f;
    float len[2] = {3840.0f, 3840.0f}, dist[2] = {1000.0f, 1000.0f}, ratio[2] = {2.0f, 2.0f};
    bool rev[2] = {false, false};
    float grain_ms = kHaloGrainMs, wander = 0.0f, jitter = 0.0f, jit_noise = 0.0f, detune = 0.0f, skew = 0.5f, shape = 1.0f;
    float samples_per_ms = 48.0f;
    uint32_t rng = 0xA5C3F19Du;
    void Init(float sr) {
        for (int i = 0; i < kHaloSize; i++) s_haloBuf[i] = 0.0f;
        lp_c = vpd::OnePoleCoef(kHaloHicutHz, sr);
    }
    void Steer(const Orbits &o, bool reverse, float ctrlMs) {
        const float s = 1.0f - powf(1.0f - 0.10f, o.tick); // v1's per-block 0.10 smoothing, at tick rate
        const float orient = reverse ? -1.0f : 1.0f;
        const float energy = o.EnergyN(), chaos = o.ChaosN(), coll = o.CollisionN();
        const float cx = orient * (o.centroid_x - 0.5f) * 2.0f, cy = orient * (o.centroid_y - 0.5f) * 2.0f;
        const float rot = orient * vpd::Clamp(o.ang_mom * 10.0f, -1.0f, 1.0f);
        const float squeeze = vpd::Clamp(1.0f - 0.35f * energy - 0.2f * chaos - 0.15f * cy - 0.1f * rot, 0.5f, 1.5f);
        grain_ms += s * (kHaloGrainMs * squeeze - grain_ms);
        wander += s * (vpd::Clamp(70.0f * cx + 45.0f * rot + o.delay_breath * orient * 60000.0f, -180.0f, 180.0f) - wander);
        jitter += s * (vpd::Clamp(2.0f + 10.0f * chaos + 18.0f * coll, 0.0f, 28.0f) - jitter);
        detune += s * (vpd::Clamp(0.0022f * rot, -0.003f, 0.003f) - detune);
        skew += s * (vpd::Clamp(0.5f + orient * (o.window_skew - 0.5f), 0.35f, 0.65f) - skew);
        shape += s * (vpd::Clamp(o.window_shape, 0.75f, 1.35f) - shape);
    }
    static float Window(float ph, float sk, float sh) {
        const float u = ph < sk ? 0.5f * ph / sk : 0.5f + 0.5f * (ph - sk) / (1.0f - sk);
        return powf(0.5f - 0.5f * cosf(vpd::kTwoPi * u), sh);
    }
    float Read(int g, float ph) const {
        const float L = len[g], r = ratio[g];
        float d;
        if (rev[g]) d = dist[g] + (1.0f + r) * L * ph;
        else d = dist[g] + (r >= 1.0f ? (r - 1.0f) * L * (1.0f - ph) : (1.0f - r) * L * ph);
        float pos = (float)w - d;
        while (pos < 0.0f) pos += (float)kHaloSize;
        const int i = (int)pos;
        const float f = pos - (float)i;
        const int i0 = i & (kHaloSize - 1);
        return s_haloBuf[i0] + (s_haloBuf[(i0 + 1) & (kHaloSize - 1)] - s_haloBuf[i0]) * f;
    }
    void Start(int g, bool reverse) {
        len[g] = grain_ms * samples_per_ms;
        ratio[g] = kHaloPitch * (1.0f + detune);
        rev[g] = reverse;
        jit_noise = 0.7f * jit_noise + 0.3f * (vpd::XorRand(rng) * 2.0f - 1.0f);
        dist[g] = fmaxf(2.0f, kHaloDistanceMs * samples_per_ms + wander + jit_noise * jitter);
        inc = 1.0f / len[g];
    }
    float Process(float x, bool reverse) {
        s_haloBuf[w] = x;
        const float p0 = phase;
        phase += inc;
        if (phase >= 1.0f) {
            phase -= 1.0f;
            Start(0, reverse);
        }
        if (p0 < 0.5f && phase >= 0.5f) Start(1, reverse);
        const float ph1 = phase >= 0.5f ? phase - 0.5f : phase + 0.5f;
        const float w0 = Window(phase, skew, shape), w1 = Window(ph1, skew, shape);
        const float y = (Read(0, phase) * w0 + Read(1, ph1) * w1) / fmaxf(w0 + w1, 0.25f);
        w = (w + 1) & (kHaloSize - 1);
        lp += lp_c * (y - lp);
        return lp;
    }
};
} // namespace

struct SepulcherModule::Impl {
    static constexpr int kCtrlStep = 16;
    static constexpr int kHaloClearPerSample = 256; // kHaloSize is a multiple of it
    vpd::Conditioner inCond, outCond;
    vpd::SoftGate gate;
    Orbits orbits;
    GravityPhaser phaser;
    BandSplit split;
    BandTone toneTarget[kBodies];
    CombVoice comb[kBodies];
    SubOctave sub;
    Ringer ringer;
    Halo halo;
    vpd::OutputLimiter limiter;

    float samplesPerMs = 48.0f, glideC = 0.01f, toneC = 0.01f;
    float paramCoef = 0.01f;
    // smoothed inputs
    OrbitInputs ctl{0.0f, 0.5f, 0.0f, 0.0f, 0.0f, false, false, false, false};
    float wetK = 0.5f, shimmerK = 0.0f;
    bool slingHeld = false, slingWasHeld = false;
    int haloClearPos = -1; // the halo buffer's chunked clear after switching on; -1 = done
    vpd::Ramp phAmount, phFb, wetR, fbR, haloR, subR;
    uint32_t ctrl = 0;
};

static const auto s_metaData = [] {
    std::array<ParameterMetaData, SepulcherModule::PARAM_COUNT> params{};

    params[SepulcherModule::GRAVITY] = {
        name : "Gravity", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 97,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SepulcherModule::RATE] = {
        name : "Sim Rate", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 98,
        unit : " x", decimals : 2, displayFn : [](float v) { return ParamDisplay::Lin(v, kSimRateMin, kSimRateMax); }};
    params[SepulcherModule::WET] = {
        name : "Wet", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 2, midiCCMapping : 99,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SepulcherModule::SHIMMER] = {
        name : "Shimmer", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 3, midiCCMapping : 100,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SepulcherModule::FEEDBACK] = {
        name : "Feedback", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 4, midiCCMapping : 101,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v * kFeedbackMax); }};
    params[SepulcherModule::ECCENTRIC] = {
        name : "Eccentric", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 5, midiCCMapping : 102,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SepulcherModule::COLLISION] = {
        name : "Collision", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 103};
    params[SepulcherModule::WELL] = {
        name : "Well", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 104};
    params[SepulcherModule::REVERSE] = {
        name : "Reverse", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 105};
    params[SepulcherModule::CHAOS_LOCK] = {
        name : "Chaos Lock", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 106};
    params[SepulcherModule::PRESET] = {
        name : "Preset", valueType : ParameterValueType::Binned, valueBinCount : 3,
        valueBinNames : s_presetNames, defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 107};

    return params;
}();

SepulcherModule::SepulcherModule() : BaseEffectModule(), m(std::make_unique<Impl>()) {
    m_name = "Sepulcher";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

SepulcherModule::~SepulcherModule() {
}

void SepulcherModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    Impl &d = *m;
    const float ctrlRate = sample_rate / (float)Impl::kCtrlStep;
    d.paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    d.glideC = 1.0f - expf(-1.0f / (kDelayGlideMs * 0.001f * sample_rate));
    d.toneC = 1.0f - powf(1.0f - 0.10f, kOrbitTickHz / ctrlRate);
    d.samplesPerMs = sample_rate * 0.001f;

    d.inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    d.outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    d.gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    d.limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);
    d.phaser.Init(sample_rate);
    d.sub.Init(sample_rate);
    d.halo.Init(sample_rate);
    d.orbits.Init(0, sample_rate);
    d.orbits.tick = kOrbitTickHz / ctrlRate;
    for (int i = 0; i < kBodies; i++) {
        d.comb[i].samples_per_ms = d.samplesPerMs;
        d.comb[i].rng = 0x6C8E9CFBu ^ ((uint32_t)i * 0x9E3779B9u); // each band its own grit noise
    }

    d.ctl.gravity = GetParameterAsFloat(GRAVITY);
    d.ctl.rate = GetParameterAsFloat(RATE);
    d.ctl.feedback = GetParameterAsFloat(FEEDBACK);
    d.ctl.eccentric = GetParameterAsFloat(ECCENTRIC);
    d.wetK = GetParameterAsFloat(WET);
    d.shimmerK = GetParameterAsFloat(SHIMMER);
    d.wetR.Jump(d.wetK);
    d.fbR.Jump(FeedbackTarget(d.ctl.feedback));
    d.haloR.Jump(HaloTarget(d.shimmerK));
    d.phAmount.Jump(PhaserDepthTarget(d.ctl.gravity));
    d.phFb.Jump(PhaserFeedbackTarget(d.ctl.gravity));
    d.ctrl = 0;
}

void SepulcherModule::ControlStep() {
    Impl &d = *m;
    const float sr = GetSampleRate();
    const float ctrlMs = 1000.0f * (float)Impl::kCtrlStep / sr;
    vpd::Fonepole(d.ctl.gravity, GetParameterAsFloat(GRAVITY), d.paramCoef);
    vpd::Fonepole(d.ctl.rate, GetParameterAsFloat(RATE), d.paramCoef);
    vpd::Fonepole(d.wetK, GetParameterAsFloat(WET), d.paramCoef);
    vpd::Fonepole(d.shimmerK, GetParameterAsFloat(SHIMMER), d.paramCoef);
    vpd::Fonepole(d.ctl.feedback, GetParameterAsFloat(FEEDBACK), d.paramCoef);
    vpd::Fonepole(d.ctl.eccentric, GetParameterAsFloat(ECCENTRIC), d.paramCoef);
    d.ctl.collision = GetParameterAsBool(COLLISION);
    d.ctl.well = GetParameterAsBool(WELL);
    d.ctl.chaos_lock = GetParameterAsBool(CHAOS_LOCK);
    // as in the sketch: the pull back in (settle) starts when the slingshot is let go, not while it is
    // held, where it would fight the kick
    if (d.slingWasHeld && !d.slingHeld) d.ctl.settle = 1.0f;
    else d.ctl.settle = fmaxf(0.0f, d.ctl.settle - ctrlMs / kSlingshotSettleMs);
    d.slingWasHeld = d.slingHeld;
    d.ctl.sling = d.slingHeld;
    const bool reverse = GetParameterAsBool(REVERSE);
    const int preset = vpd::Clamp(GetParameterAsBinnedValue(PRESET) - 1, 0, 2);
    if (preset != d.orbits.preset) d.orbits.Init(preset, sr);

    d.orbits.Tick(d.ctl, ctrlMs);
    d.phaser.Place(d.orbits.spread, d.orbits.phase_breath, sr, Impl::kCtrlStep);
    d.split.Place(d.orbits);
    ToneMap::Targets(d.orbits, d.toneTarget);
    for (int i = 0; i < kBodies; i++) {
        const Body &q = d.orbits.b[i];
        d.comb[i].Place(q, d.orbits.delay_breath, d.toneC, d.toneTarget[i], sqrtf(q.vx * q.vx + q.vy * q.vy), Impl::kCtrlStep);
    }
    d.halo.Steer(d.orbits, reverse, ctrlMs);
    d.phAmount.To(PhaserDepthTarget(d.ctl.gravity), Impl::kCtrlStep);
    d.phFb.To(PhaserFeedbackTarget(d.ctl.gravity), Impl::kCtrlStep);
    d.wetR.To(d.wetK, Impl::kCtrlStep);
    d.fbR.To(FeedbackTarget(d.ctl.feedback), Impl::kCtrlStep);
    d.haloR.To(HaloTarget(d.shimmerK), Impl::kCtrlStep);
    d.subR.To(kSubLevel * d.orbits.sub_depth, Impl::kCtrlStep);
    d.gate.Update();
}

void SepulcherModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    Impl &d = *m;
    const bool reverse = GetParameterAsBool(REVERSE);
    for (size_t i = 0; i < n; i++) {
        if ((d.ctrl & (Impl::kCtrlStep - 1)) == 0) ControlStep();
        d.ctrl++;

        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x = d.gate.Process(d.inCond.Process(dry));
        const float s = d.phaser.Process(x, d.phAmount.Next(), d.phFb.Next());
        float band[kBodies];
        d.split.Process(s, band);
        const float wet = d.wetR.Next(), fb = d.fbR.Next();
        float y = 0.0f;
        for (int k = 0; k < kBodies; k++) y += d.comb[k].Process(band[k], wet, fb, d.glideC, d.orbits.b[k].collision, d.orbits.b[k]);
        y += wet * d.subR.Next() * d.sub.Process(band[0]);
        y += wet * kRingLevel * d.ringer.Process(s, d.orbits);
        float haloGain = d.haloR.Next();
        if (d.haloClearPos >= 0) { // clearing: 256 floats ahead of the write head per sample, halo muted (~2.7 ms)
            memset(s_haloBuf + d.haloClearPos, 0, Impl::kHaloClearPerSample * sizeof(float));
            d.haloClearPos += Impl::kHaloClearPerSample;
            if (d.haloClearPos >= kHaloSize) d.haloClearPos = -1;
            haloGain = 0.0f;
        }
        y += haloGain * d.halo.Process(s, reverse);
        y = d.limiter.Process(d.outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void SepulcherModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void SepulcherModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void SepulcherModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void SepulcherModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void SepulcherModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        Impl &d = *m;
        d.inCond.Reset();
        d.outCond.Reset();
        d.gate.Reset();
        d.phaser.Reset();
        d.split.Reset();
        d.sub.Reset();
        d.ringer.Reset();
        d.limiter.Reset();
        for (int i = 0; i < kBodies; i++) d.comb[i].Clear();
        d.halo.w = 0; // the buffer is cleared in chunks ahead of the write head (ProcessBlock)
        d.halo.phase = d.halo.lp = 0.0f;
        d.haloClearPos = 0;
        d.orbits.Init(vpd::Clamp(GetParameterAsBinnedValue(PRESET) - 1, 0, 2), GetSampleRate());
        d.ctrl = 0;
    }
}

void SepulcherModule::AlternateFootswitchPressed() { m->slingHeld = true; }
void SepulcherModule::AlternateFootswitchReleased() { m->slingHeld = false; }
