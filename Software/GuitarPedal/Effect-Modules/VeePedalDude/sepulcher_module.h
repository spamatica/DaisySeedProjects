#pragma once
#ifndef SEPULCHER_MODULE_H
#define SEPULCHER_MODULE_H

#include "../base_effect_module.h"
#include <memory>
#include <cstdint>
#ifdef __cplusplus

/** @file sepulcher_module.h */

namespace bkshepherd {

// Sepulcher: port of Sepulcher by VeePedalDude (CompletedFX, MIT) — "Sepulcher of Returning Stars".
// A three-body gravity orbit steers a per-band comb, a gravity phaser, a sub and a reversible
// octave-shimmer halo; collisions add grit. Presets (figure-8, triangle, chaos) on a menu parameter;
// hold the second footswitch for the slingshot. Mono. Single-instance only (SDRAM halo buffer).
class SepulcherModule : public BaseEffectModule {
  public:
    enum Param {
        GRAVITY = 0,
        RATE,
        WET,
        SHIMMER,
        FEEDBACK,
        ECCENTRIC,
        COLLISION,
        WELL,
        REVERSE,
        CHAOS_LOCK,
        PRESET,
        PARAM_COUNT
    };

    SepulcherModule();
    ~SepulcherModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 4.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // hold: slingshot
    void AlternateFootswitchPressed() override;
    void AlternateFootswitchReleased() override;

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    struct Impl;
    std::unique_ptr<Impl> m;
};
} // namespace bkshepherd
#endif
#endif
