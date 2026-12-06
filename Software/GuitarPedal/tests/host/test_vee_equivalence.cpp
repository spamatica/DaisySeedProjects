// Block path vs per-sample path for the VeePedalDude ports (the two Cemetery effects have their own tests):
// with every parameter moved to random values at random sample positions while playing, ProcessMonoBlock
// with block sizes 48 and 37 must give the same output as ProcessMono, bit for bit. Each run uses a fresh
// module that is switched on (the static buffers are cleared or restarted on enable), one at a time.
#include "VeePedalDude/dying_light_module.h"
#include "VeePedalDude/guitar_fm_module.h"
#include "VeePedalDude/jetstream_module.h"
#include "VeePedalDude/knot_phaser_module.h"
#include "VeePedalDude/mobius_phaser_module.h"
#include "VeePedalDude/phosphor_module.h"
#include "VeePedalDude/saturn_mod_module.h"
#include "VeePedalDude/saturn_verb_module.h"
#include "VeePedalDude/sepulcher_module.h"
#include "VeePedalDude/void_choir_module.h"
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>
using namespace bkshepherd;

static int fails = 0;
static constexpr float kSr = 48000.0f;
static constexpr size_t kLen = 96000; // 2 s

struct Move {
    size_t at;
    int param;
    float value; // 0..1: Float as is, Bool on above 0.5, Binned spread over the bins
};

static std::vector<float> Input() {
    std::vector<float> v(kLen);
    for (size_t i = 0; i < kLen; i++) {
        const float t = fmodf((float)i / kSr, 0.5f);
        v[i] = expf(-6.0f * t) * (0.5f * sinf(6.2831853f * 196.0f * t) + 0.2f * sinf(6.2831853f * 392.0f * t));
    }
    return v;
}

static void Apply(BaseEffectModule &m, const Move &mv) {
    switch (m.GetParameterType(mv.param)) {
    case ParameterValueType::Bool: m.SetParameterAsBool(mv.param, mv.value > 0.5f); break;
    case ParameterValueType::Binned: {
        const int bins = m.GetParameterBinCount(mv.param);
        m.SetParameterAsBinnedValue(mv.param, 1 + (int)(mv.value * (float)bins * 0.999f));
        break;
    }
    default: m.SetParameterAsMagnitude(mv.param, mv.value); break;
    }
}

template <class M> static std::vector<float> Run(const std::vector<float> &in, const std::vector<Move> &moves, size_t block) {
    auto m = std::make_unique<M>();
    m->Init(kSr);
    m->SetEnabled(true);
    std::vector<float> l(in.size()), r(in.size());
    size_t next = 0, p = 0;
    while (p < in.size()) {
        while (next < moves.size() && moves[next].at <= p) Apply(*m, moves[next++]);
        size_t end = std::min(in.size(), block ? p + block : p + 1);
        if (next < moves.size() && moves[next].at < end) end = moves[next].at; // a move inside the block: split it there
        if (block) m->ProcessMonoBlock(&in[p], &l[p], &r[p], end - p);
        else {
            m->ProcessMono(in[p]);
            l[p] = m->GetAudioLeft();
        }
        p = end;
    }
    return l;
}

template <class M> static void Test(const char *name) {
    const std::vector<float> in = Input();
    std::vector<Move> moves;
    {
        auto probe = std::make_unique<M>();
        probe->Init(kSr);
        std::mt19937 rng(1234);
        std::uniform_real_distribution<float> f01(0.0f, 1.0f);
        std::uniform_int_distribution<int> pick(0, probe->GetParameterCount() - 1);
        for (size_t at = 4000; at < kLen; at += 2000 + (size_t)(f01(rng) * 3000.0f)) moves.push_back({at, pick(rng), f01(rng)});
    }
    const std::vector<float> s = Run<M>(in, moves, 0);
    bool finite = true;
    for (float x : s) finite = finite && std::isfinite(x);
    for (size_t block : {48, 37}) {
        const bool same = Run<M>(in, moves, block) == s;
        fails += !same;
        std::printf("  %-14s block %2zu equals per-sample bit for bit (%zu parameter moves)%*s %s\n", name, block, moves.size(), 20, "",
                    same ? "OK" : "FAILED");
    }
    fails += !finite;
    std::printf("  %-14s output finite%*s %s\n", name, 64, "", finite ? "OK" : "FAILED");
}

int main() {
    Test<KnotPhaserModule>("Knot Phaser");
    Test<JetstreamModule>("Jetstream");
    Test<MobiusPhaserModule>("Mobius Phaser");
    Test<VoidChoirModule>("Void Choir");
    Test<PhosphorModule>("Phosphor");
    Test<SepulcherModule>("Sepulcher");
    Test<DyingLightModule>("Dying Light");
    Test<GuitarFmModule>("Guitar FM");
    Test<SaturnModModule>("Saturn Mod");
    Test<SaturnVerbModule>("Saturn Verb");
    if (fails) {
        std::printf("%d VEE EQUIVALENCE TESTS FAILED\n", fails);
        return 1;
    }
    std::printf("ALL VEE EQUIVALENCE TESTS PASSED\n");
    return 0;
}
