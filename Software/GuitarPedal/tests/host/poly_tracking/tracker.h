// The interface every tracker under test implements for the bench.
#pragma once
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace polybench {

class Tracker {
  public:
    virtual ~Tracker() = default;
    virtual void Init(float sampleRate) = 0;
    // Mono input as the pedal gives it to an effect (after the global input gain).
    virtual void Process(const float *in, size_t n) = 0;
    // The notes the tracker currently reports (Hz), at most max.
    virtual int Notes(float *hz, int max) = 0;
    // The audio the effect made from the last Process() call (left channel), for trackers that are part of an effect.
    virtual bool Output(float *out, size_t n) { return false; }
};

struct TrackerEntry {
    std::string name, description;
    std::unique_ptr<Tracker> (*make)();
};

std::vector<TrackerEntry> &Registry();

struct Register {
    Register(const char *name, const char *description, std::unique_ptr<Tracker> (*make)()) {
        Registry().push_back({name, description, make});
    }
};

} // namespace polybench
