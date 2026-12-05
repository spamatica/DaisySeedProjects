// Tests of the Cemetery Delay module (port of CompletedFX CemeteryDelay): the block path equals the
// per-sample path bit for bit (mono and stereo, block sizes 48 and 37, settings changed while playing),
// the output is finite and bounded for random settings, silence in gives silence out, the repeats land at
// the delay time, Busy adds the cemetery's echo pattern, Freeze holds the loop, Freeze is on while the
// left footswitch is held, and switching the effect on again starts from silence (the lines are cleared).
// Only one module is used at a time: the delay buffers are static.
#include "VeePedalDude/cemetery_delay_module.h"
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>
using namespace bkshepherd;
using A = CemeteryDelayModule;

static int fails = 0;
static void check(bool ok, const char *what) {
    fails += !ok;
    std::printf("  %-110s %s\n", what, ok ? "OK" : "FAILED");
}

static constexpr float kSr = 48000.0f;

static std::unique_ptr<A> make() {
    auto m = std::make_unique<A>();
    m->Init(kSr);
    m->SetEnabled(true);
    return m;
}

// a guitar-like pluck: a few harmonics with a decaying envelope
static std::vector<float> pluck(size_t n, float f0 = 110.0f) {
    std::vector<float> v(n);
    for (size_t i = 0; i < n; i++) {
        const float t = (float)i / kSr;
        const float env = expf(-2.5f * t);
        v[i] = env * (0.6f * sinf(2.0f * 3.14159265f * f0 * t) + 0.3f * sinf(2.0f * 3.14159265f * 2.0f * f0 * t) +
                      0.15f * sinf(2.0f * 3.14159265f * 3.0f * f0 * t));
    }
    return v;
}

static double rms(const std::vector<float> &v, size_t a, size_t b) {
    double s = 0.0;
    for (size_t i = a; i < b && i < v.size(); i++) s += (double)v[i] * v[i];
    return b > a ? sqrt(s / (double)(b - a)) : 0.0;
}

struct Out {
    std::vector<float> l, r;
};
static Out runBlock(A &m, const std::vector<float> &in, size_t block) {
    Out o{std::vector<float>(in.size()), std::vector<float>(in.size())};
    for (size_t p = 0; p < in.size(); p += block)
        m.ProcessMonoBlock(&in[p], &o.l[p], &o.r[p], std::min(block, in.size() - p));
    return o;
}
static Out runSample(A &m, const std::vector<float> &in) {
    Out o{std::vector<float>(in.size()), std::vector<float>(in.size())};
    for (size_t i = 0; i < in.size(); i++) {
        m.ProcessMono(in[i]);
        o.l[i] = m.GetAudioLeft();
        o.r[i] = m.GetAudioRight();
    }
    return o;
}
static Out runStereoBlock(A &m, const std::vector<float> &in, size_t block) {
    Out o{std::vector<float>(in.size()), std::vector<float>(in.size())};
    std::vector<float> inR(in.size());
    for (size_t i = 0; i < in.size(); i++) inR[i] = in[i] * 0.5f;
    for (size_t p = 0; p < in.size(); p += block)
        m.ProcessStereoBlock(&in[p], &inR[p], &o.l[p], &o.r[p], std::min(block, in.size() - p));
    return o;
}
static Out runStereoSample(A &m, const std::vector<float> &in) {
    Out o{std::vector<float>(in.size()), std::vector<float>(in.size())};
    for (size_t i = 0; i < in.size(); i++) {
        m.ProcessStereo(in[i], in[i] * 0.5f);
        o.l[i] = m.GetAudioLeft();
        o.r[i] = m.GetAudioRight();
    }
    return o;
}

static bool same(const std::vector<float> &a, const std::vector<float> &b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (a[i] != b[i]) return false;
    return true;
}

int main() {
    // --- block path vs per-sample path, bit-exact -------------------------------------------
    {
        const std::vector<float> in = pluck(48000, 110.0f);
        auto m1 = make();
        auto m2 = make();
        Out a = runBlock(*m1, in, 48), b = runSample(*m2, in);
        check(same(a.l, b.l) && same(a.r, b.r), "block 48 (mono) equals per-sample bit for bit");
        m1 = make();
        m2 = make();
        a = runBlock(*m1, in, 37);
        b = runSample(*m2, in);
        check(same(a.l, b.l), "block 37 (mono) equals per-sample bit for bit");
        m1 = make();
        m2 = make();
        a = runStereoBlock(*m1, in, 48);
        b = runStereoSample(*m2, in);
        check(same(a.l, b.l) && same(a.r, b.r), "stereo block 48 equals per-sample bit for bit");
        // both channels carry the mono result
        check(same(a.l, a.r), "mono effect: both output channels equal");
    }
    // --- block vs per-sample with random settings changed while playing ----------------------
    {
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> f01(0.0f, 1.0f);
        auto m1 = make();
        auto m2 = make();
        const std::vector<float> sig = pluck(96000, 82.0f);
        std::vector<float> in(96000);
        Out a{std::vector<float>(in.size()), std::vector<float>(in.size())};
        Out b{std::vector<float>(in.size()), std::vector<float>(in.size())};
        bool ok = true;
        for (size_t p = 0; p < in.size(); p += 48) {
            const size_t n = std::min<size_t>(48, in.size() - p);
            for (size_t i = 0; i < n; i++) in[p + i] = sig[p + i];
            if ((p / 48) % 7 == 0) { // change settings while playing, identically on both
                const float mix = f01(rng), time = f01(rng), rep = f01(rng), busy = f01(rng), gl = f01(rng), sm = f01(rng);
                const bool gon = f01(rng) > 0.5f, ouija = f01(rng) > 0.5f;
                const int pitch = 1 + (int)(f01(rng) * 6) % 6, routing = 1 + (int)(f01(rng) * 4) % 4;
                for (A *m : {m1.get(), m2.get()}) {
                    m->SetParameterAsFloat(A::MIX, mix);
                    m->SetParameterAsFloat(A::TIME, time);
                    m->SetParameterAsFloat(A::REPEATS, rep);
                    m->SetParameterAsFloat(A::BUSY, busy);
                    m->SetParameterAsFloat(A::GRAIN_LVL, gl);
                    m->SetParameterAsFloat(A::SMEAR, sm);
                    m->SetParameterAsBool(A::GRAIN_ON, gon);
                    m->SetParameterAsBinnedValue(A::PITCH, pitch);
                    m->SetParameterAsBinnedValue(A::ROUTING, routing);
                    m->SetParameterAsBool(A::OUIJA, ouija);
                }
            }
            m1->ProcessMonoBlock(&in[p], &a.l[p], &a.r[p], n);
            for (size_t i = 0; i < n; i++) {
                m2->ProcessMono(in[p + i]);
                b.l[p + i] = m2->GetAudioLeft();
                b.r[p + i] = m2->GetAudioRight();
            }
            for (size_t i = 0; i < n; i++)
                if (a.l[p + i] != b.l[p + i] || !std::isfinite(a.l[p + i])) ok = false;
        }
        check(ok, "random settings changed while playing: block equals per-sample, output finite");
    }
    // --- bounded output for random settings, every pitch mode and routing --------------------
    {
        std::mt19937 rng(99);
        std::uniform_real_distribution<float> f01(0.0f, 1.0f);
        bool ok = true;
        float peak = 0.0f;
        for (int run = 0; run < 12; run++) {
            auto m = make();
            m->SetParameterAsFloat(A::MIX, 1.0f);
            m->SetParameterAsFloat(A::REPEATS, 0.95f);
            m->SetParameterAsFloat(A::BUSY, f01(rng));
            m->SetParameterAsBool(A::GRAIN_ON, true);
            m->SetParameterAsFloat(A::GRAIN_LVL, f01(rng));
            m->SetParameterAsFloat(A::SMEAR, f01(rng));
            m->SetParameterAsBinnedValue(A::PITCH, 1 + run % 6);
            m->SetParameterAsBinnedValue(A::ROUTING, 1 + run % 4);
            m->SetParameterAsBool(A::OUIJA, run % 3 == 0);
            if (run % 4 == 3) m->SetParameterAsBool(A::INFINITE, true);
            const std::vector<float> in = pluck(24000, 60.0f + 40.0f * f01(rng));
            Out o = runBlock(*m, in, 48);
            for (float v : o.l) {
                if (!std::isfinite(v)) ok = false;
                peak = fmaxf(peak, fabsf(v));
            }
        }
        check(ok && peak <= 1.0f, "bounded output (|out| <= 1) for random settings, every pitch mode and routing");
    }
    // --- silence in gives silence out --------------------------------------------------------
    {
        auto m = make();
        m->SetParameterAsFloat(A::MIX, 1.0f);
        m->SetParameterAsFloat(A::REPEATS, 0.9f);
        m->SetParameterAsBool(A::GRAIN_ON, true);
        const std::vector<float> in(9600, 0.0f);
        Out o = runBlock(*m, in, 48);
        float peak = 0.0f;
        for (float v : o.l) peak = fmaxf(peak, fabsf(v));
        check(peak == 0.0f, "silence in gives silence out");
    }
    // --- the repeat lands at the delay time ---------------------------------------------------
    {
        auto m = make();
        m->SetParameterAsFloat(A::MIX, 1.0f);
        m->SetParameterAsFloat(A::TIME, 0.5f); // 80 * 25^0.5 = 400 ms
        m->SetParameterAsFloat(A::REPEATS, 0.9f);
        std::vector<float> in = pluck(4800, 110.0f);
        in.resize(48000, 0.0f); // burst, then silence
        Out o = runBlock(*m, in, 48);
        const size_t t = (size_t)(400.0f * 0.001f * kSr); // 19200
        double early = rms(o.l, 4800, t - 200), echo = rms(o.l, t - 200, t + 200);
        check(echo > 3.0 * early && echo > 1e-4, "a repeat arrives at the delay time (400 ms)");
    }
    // --- Busy fills the repeat cycle with the cemetery's echoes ------------------------------
    {
        auto tail = [&](float busy) {
            auto m = make();
            m->SetParameterAsFloat(A::MIX, 1.0f);
            m->SetParameterAsFloat(A::TIME, 0.5f); // 400 ms
            m->SetParameterAsFloat(A::REPEATS, 0.0f); // one pass only: the window below reads the burst just once
            m->SetParameterAsFloat(A::BUSY, busy);
            std::vector<float> in = pluck(480, 110.0f); // a 10 ms burst
            in.resize(48000, 0.0f);
            Out o = runBlock(*m, in, 48);
            const size_t t = (size_t)(400.0f * 0.001f * kSr);
            return rms(o.l, t / 3, t - 100); // inside the first repeat cycle, before the main repeat at t
        };
        const double clean = tail(0.0f), busy = tail(1.0f);
        std::printf("    (busy window rms: clean %.2e, busy %.2e)\n", clean, busy);
        check(busy > 1e-4 && busy > 10.0 * clean, "Busy 100% adds the cemetery echo pattern to each repeat cycle");
    }
    // --- Freeze holds the loop; the alternate footswitch toggles Freeze / Infinite -----------
    {
        auto tail = [&](bool freeze) {
            auto m = make();
            m->SetParameterAsFloat(A::MIX, 1.0f);
            m->SetParameterAsFloat(A::TIME, 0.25f); // ~179 ms
            m->SetParameterAsFloat(A::REPEATS, 0.6f);
            m->SetParameterAsBool(A::FREEZE, freeze);
            std::vector<float> in = pluck(4800, 110.0f);
            in.resize(96000, 0.0f); // then 1.5 s of silence
            Out o = runBlock(*m, in, 48);
            return rms(o.l, 72000, 96000); // the last 0.5 s
        };
        check(tail(true) > 5.0 * tail(false), "Freeze keeps the loop ringing after the input stops");
        auto m = make();
        check(!m->GetParameterAsBool(A::FREEZE) && !m->GetParameterAsBool(A::INFINITE), "Freeze/Infinite off by default");
        m->AlternateFootswitchPressed();
        check(m->GetParameterAsBool(A::FREEZE) && !m->GetParameterAsBool(A::INFINITE), "pressing the left button sets Freeze");
        m->AlternateFootswitchReleased();
        check(!m->GetParameterAsBool(A::FREEZE), "releasing the left button clears Freeze again (momentary)");
        m->SetParameterAsBool(A::FREEZE, true);
        m->AlternateFootswitchPressed();
        m->AlternateFootswitchReleased();
        check(m->GetParameterAsBool(A::FREEZE), "a held Freeze from the menu is restored on release");
    }
    // --- switching on starts from silence ------------------------------------------------------
    {
        auto m = make();
        m->SetParameterAsFloat(A::MIX, 1.0f);
        m->SetParameterAsFloat(A::REPEATS, 0.95f);
        m->SetParameterAsFloat(A::BUSY, 1.0f);
        Out o = runBlock(*m, pluck(24000, 110.0f), 48);
        check(rms(o.l, 12000, 24000) > 1e-4, "the delay is ringing before it is switched off and on");
        m->SetEnabled(false);
        m->SetEnabled(true); // starts the clear of the lines
        const std::vector<float> in(48000, 0.0f);
        o = runBlock(*m, in, 48);
        float peak = 0.0f;
        for (float v : o.l) peak = fmaxf(peak, fabsf(v));
        check(peak == 0.0f, "after switching on again, nothing of the old loop comes back (silence in, silence out)");
    }

    if (fails == 0) std::printf("cemetery delay: all tests passed\n");
    return fails ? 1 : 0;
}
