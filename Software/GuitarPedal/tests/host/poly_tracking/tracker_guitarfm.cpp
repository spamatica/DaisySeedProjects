// The GuitarFM tracker exactly as it runs in the pedal: the whole module is compiled into this file (its tracker
// state is file-static), fed through ProcessStereoBlock with the mono input on both channels (the 125B with the
// default "split mono input" setting), and its voice table (on / frequency, before Harmony) read after each block.
#include "VeePedalDude/guitar_fm_module.cpp"
#include "tracker.h"
#include <cstdlib>
#include <string>

namespace polybench {
namespace {
class GuitarFmTracker : public Tracker {
  public:
    void Init(float sr) override {
        m_ = std::make_unique<bkshepherd::GuitarFmModule>();
        m_->Init(sr);
        // GFM_SENS_DB / GFM_FILTER override the Sensitivity (dB) and Note Filter (0/1) for sweeps
        if (const char *e = std::getenv("GFM_SENS_DB")) m_->SetParameterAsFloat(bkshepherd::GuitarFmModule::SENSITIVITY, std::stof(e) / kSensMaxDb);
        if (const char *e = std::getenv("GFM_FILTER")) m_->SetParameterAsBool(bkshepherd::GuitarFmModule::NOTE_FILTER, std::atoi(e) != 0);
        if (const char *e = std::getenv("GFM_GUITAR")) m_->SetParameterAsFloat(bkshepherd::GuitarFmModule::GTR_VOL, std::stof(e));
        if (const char *e = std::getenv("GFM_PATCH")) m_->SetParameterAsBinnedValue(bkshepherd::GuitarFmModule::PATCH, std::atoi(e));
        m_->SetEnabled(true);
    }
    void Process(const float *in, size_t n) override {
        out_.resize(2 * n);
        m_->ProcessStereoBlock(in, in, out_.data(), out_.data() + n, n);
    }
    bool Output(float *o, size_t n) override {
        std::copy(out_.begin(), out_.begin() + (long)n, o);
        return true;
    }
    int Notes(float *hz, int max) override {
        int k = 0;
        for (int v = 0; v < kVoices && k < max; v++)
            if (s_polyOn[v]) hz[k++] = s_polyFreq[v];
        return k;
    }

  private:
    std::unique_ptr<bkshepherd::GuitarFmModule> m_;
    std::vector<float> out_;
};
Register reg("guitarfm", "GuitarFM's tracker (2048-pt FFT at 12 kHz, harmonic sum, pick-gated)",
             [] { return std::unique_ptr<Tracker>(new GuitarFmTracker()); });
} // namespace
} // namespace polybench
