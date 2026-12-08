// Util/poly_pitch_tracker.h in a few configurations, so each idea in it can be measured on its own.
#define POLY_TRACKER_SHYFFT
#include "poly_pitch_tracker.h"
#include "tracker.h"
#include <cstdlib>
#include <string>

namespace polybench {
namespace {
using Cfg = bkshepherd::PolyPitchTracker::Config;

class PolyTracker : public Tracker {
  public:
    explicit PolyTracker(Cfg c) : c_(c) {}
    void Init(float sr) override {
        t_ = std::make_unique<bkshepherd::PolyPitchTracker>();
        t_->Init(sr, c_);
    }
    void Process(const float *in, size_t n) override { t_->Process(in, n); }
    int Notes(float *hz, int max) override { return t_->Notes(hz, nullptr, max); }

  private:
    Cfg c_;
    std::unique_ptr<bkshepherd::PolyPitchTracker> t_;
};

template <class F> std::unique_ptr<Tracker> Make(F tweak) {
    Cfg c;
    tweak(c);
    return std::unique_ptr<Tracker>(new PolyTracker(c));
}

// POLY_CFG="periods=3,confirm=3,..." overrides the configuration of "poly_env" (for sweeps)
void FromEnv(Cfg &c) {
    const char *e = std::getenv("POLY_CFG");
    if (!e) return;
    std::string s(e);
    size_t p = 0;
    while (p < s.size()) {
        size_t q = s.find(',', p);
        if (q == std::string::npos) q = s.size();
        const std::string kv = s.substr(p, q - p);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            const std::string k = kv.substr(0, eq);
            const float v = std::stof(kv.substr(eq + 1));
#define F(name) if (k == #name) c.name = (decltype(c.name))v;
            F(hopMs) F(minWinMs) F(periods) F(fMin) F(fMax) F(topHz) F(peakRelDb) F(harmTol) F(inharm) F(noteRel) F(keepRel)
            F(smooth) F(deferLow) F(confirm) F(release) F(gateOpenDb) F(gateCloseDb) F(muteDropDb) F(onsetRatio) F(onsetHoldMs) F(fundHz) F(fundRel) F(background) F(bgMarginDb) F(birthMs) F(harmMin) F(lateConfirm)
#undef F
        }
        p = q + 1;
    }
}

Register r0("poly", "Util/poly_pitch_tracker.h, defaults", [] { return Make([](Cfg &) {}); });
Register r1("poly_nosm", "poly without spectral-smoothness subtraction", [] { return Make([](Cfg &c) { c.smooth = false; }); });
Register r2("poly_nodef", "poly without deferring partials of unresolved low notes", [] { return Make([](Cfg &c) { c.deferLow = false; }); });
Register r3("poly_p4", "poly with 4 periods in the window instead of 3", [] { return Make([](Cfg &c) { c.periods = 4.0f; }); });
Register re("poly_env", "poly with the settings in $POLY_CFG (name=value,...)", [] { return Make([](Cfg &c) { FromEnv(c); }); });
} // namespace
} // namespace polybench
