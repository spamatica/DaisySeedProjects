// Tests of the CemeteryVerb module (port of CompletedFX CemeteryVerb): the block path equals the per-sample
// path bit for bit (block sizes 48 and 37, Size/Predelay/Decay/Freeze changed while playing, so the early
// taps go through both their gliding and their settled path), the output stays finite and bounded for
// random settings, the reverb tail is there, and switching the effect on again starts from silence (the
// SDRAM lines are cleared). Only one module is used at a time: the network lines are static.
#include "VeePedalDude/cemetery_verb_module.h"
#include "VeePedalDude/vpd_common.h"
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>
using namespace bkshepherd;
using C = CemeteryVerbModule;

static int fails = 0;
static void check(bool ok, const char *what) {
    fails += !ok;
    std::printf("  %-100s %s\n", what, ok ? "OK" : "FAILED");
}

static constexpr float kSr = 48000.0f;

static std::unique_ptr<C> make() {
    auto m = std::make_unique<C>();
    m->Init(kSr);
    m->SetEnabled(true);
    return m;
}

// a guitar-like pluck every second
static std::vector<float> plucks(size_t n, float f0 = 110.0f) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; i++) {
        const float t = fmodf((float)i / kSr, 1.0f);
        const float env = expf(-4.0f * t);
        v[i] = env * (0.5f * sinf(6.2831853f * f0 * t) + 0.25f * sinf(6.2831853f * 2.0f * f0 * t) +
                      0.1f * sinf(6.2831853f * 3.0f * f0 * t));
    }
    return v;
}

static double rms(const std::vector<float> &v, size_t a, size_t b) {
    double s = 0.0;
    for (size_t i = a; i < b && i < v.size(); i++) s += (double)v[i] * v[i];
    return b > a ? sqrt(s / (double)(b - a)) : 0.0;
}

// knob moves at fixed sample positions, the same for both paths
static void moves(C &m, size_t pos) {
    if (pos == 30000) m.SetParameterAsMagnitude(C::SIZE, 0.9f);
    if (pos == 70000) m.SetParameterAsMagnitude(C::PREDELAY, 0.4f);
    if (pos == 90000) m.SetParameterAsMagnitude(C::DECAY, 0.8f);
    if (pos == 110000) m.SetParameterAsBool(C::FREEZE, true);
    if (pos == 130000) m.SetParameterAsBool(C::FREEZE, false);
    if (pos == 150000) m.SetParameterAsMagnitude(C::SIZE, 0.2f);
}

static std::vector<float> runBlock(const std::vector<float> &in, size_t block) {
    auto m = make();
    std::vector<float> l(in.size()), r(in.size());
    for (size_t p = 0; p < in.size(); p += block) {
        const size_t n = std::min(block, in.size() - p);
        // split the block at a move, so the move lands before the same sample as in the per-sample path
        size_t q = p;
        moves(*m, q);
        for (size_t k = p + 1; k < p + n; k++)
            if (k == 30000 || k == 70000 || k == 90000 || k == 110000 || k == 130000 || k == 150000) {
                m->ProcessMonoBlock(&in[q], &l[q], &r[q], k - q);
                q = k;
                moves(*m, q);
            }
        m->ProcessMonoBlock(&in[q], &l[q], &r[q], p + n - q);
    }
    return l;
}

static std::vector<float> runSample(const std::vector<float> &in) {
    auto m = make();
    std::vector<float> l(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        moves(*m, i);
        m->ProcessMono(in[i]);
        l[i] = m->GetAudioLeft();
    }
    return l;
}

int main() {
    std::printf("vpd::GlideTo: Size/Predelay glides land on their targets\n");
    {
        // a plain one-pole with a 400 ms glide stalls short of the target (float rounding); GlideTo must
        // arrive exactly, or the reverb keeps "gliding" (Ouija frozen, early-tap fast path off)
        const float c = 1.0f / (0.4f * 48000.0f);
        bool fonepoleStalls = false, glideArrives = true;
        const float starts[] = {1.0f, 0.6f, 1.4f, 0.0f, 3000.0f}, targets[] = {1.4f, 1.1f, 0.65f, 7200.0f, 1234.5f};
        for (int k = 0; k < 5; k++) {
            float a = starts[k], b = starts[k];
            const float minStep = targets[k] > 10.0f ? 1e-3f : 1e-6f;
            for (int i = 0; i < 48000 * 20; i++) {
                bkshepherd::vpd::Fonepole(a, targets[k], c);
                bkshepherd::vpd::GlideTo(b, targets[k], c, minStep);
            }
            fonepoleStalls = fonepoleStalls || a != targets[k];
            glideArrives = glideArrives && b == targets[k];
        }
        check(fonepoleStalls, "(a plain one-pole stalls short of some targets: the problem being fixed)");
        check(glideArrives, "GlideTo lands exactly on every target within 20 s");
    }
    const std::vector<float> in = plucks(200000);
    std::printf("CemeteryVerb: block path vs per-sample path\n");
    {
        const std::vector<float> s = runSample(in);
        check(s == runBlock(in, 48), "block 48 equals per-sample bit for bit (Size/Predelay/Decay/Freeze moved)");
        check(s == runBlock(in, 37), "block 37 equals per-sample bit for bit");
        bool finite = true;
        float peak = 0.0f;
        for (float x : s) {
            finite = finite && std::isfinite(x);
            peak = fmaxf(peak, fabsf(x));
        }
        check(finite && peak <= 1.0f, "output finite and within full scale");
        // between plucks (the dry pluck has died away) the tail is there
        check(rms(s, 48000 + 40000, 48000 + 47000) > 1e-3, "the reverb tail rings between the plucks");
    }
    std::printf("CemeteryVerb: random settings\n");
    {
        std::mt19937 rng(77);
        std::uniform_real_distribution<float> f01(0.0f, 1.0f);
        auto m = make();
        std::vector<float> l(48), r(48);
        bool ok = true;
        for (size_t p = 0; p + 48 <= in.size(); p += 48) {
            if (p % 9600 == 0) {
                for (int k : {C::MIX, C::DECAY, C::SIZE, C::TONE, C::EARLY, C::PREDELAY}) m->SetParameterAsMagnitude(k, f01(rng));
                m->SetParameterAsBool(C::CLOUD, f01(rng) < 0.5f);
                m->SetParameterAsBool(C::SHIMMER, f01(rng) < 0.5f);
                m->SetParameterAsBool(C::OUIJA, f01(rng) < 0.5f);
                m->SetParameterAsBool(C::INFINITE, f01(rng) < 0.2f);
            }
            m->ProcessMonoBlock(&in[p], l.data(), r.data(), 48);
            for (float x : l) ok = ok && std::isfinite(x) && fabsf(x) <= 1.0f;
        }
        check(ok, "random settings: output finite and within full scale");
    }
    std::printf("CemeteryVerb: switching on again starts from silence\n");
    {
        auto m = make();
        std::vector<float> l(in.size()), r(in.size());
        m->ProcessMonoBlock(in.data(), l.data(), r.data(), 96000); // fill the network
        m->SetEnabled(false);
        m->SetEnabled(true);
        const std::vector<float> zeros(96000, 0.0f);
        std::vector<float> zl(96000), zr(96000);
        for (size_t p = 0; p < zeros.size(); p += 48) m->ProcessMonoBlock(&zeros[p], &zl[p], &zr[p], 48);
        check(rms(zl, 0, zl.size()) < 1e-6, "after switching on, silence in gives silence out (old tail cleared)");
    }
    if (fails) {
        std::printf("%d CEMETERY VERB TESTS FAILED\n", fails);
        return 1;
    }
    std::printf("ALL CEMETERY VERB TESTS PASSED\n");
    return 0;
}
