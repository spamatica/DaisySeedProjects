#pragma once
#ifndef DYING_LIGHT_MODULE_H
#define DYING_LIGHT_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <memory>
#include <cstdint>
#ifdef __cplusplus

/** @file dying_light_module.h */

namespace bkshepherd {

// Dying Light: port of DyingLight by VeePedalDude (CompletedFX, MIT). A swarm-synchronised spectral
// flanger: the sound is split (FFT, 512-sample frames) into 16 zones, each swept by its own comb by
// its own "firefly" (Kuramoto coupling or pulse-coupled Flash), with pitch lock, a clean bass lane
// and a flock-breathing drive. the left footswitch taps the tempo into Rate. Mono. Single-instance only.
class DyingLightModule : public BaseEffectModule {
  public:
    enum Param {
        RATE = 0,
        COUPLING,
        SPREAD,
        MANUAL,
        RESONANCE,
        DEPTH,
        PHASE,
        WIDE,
        FLASH_SYNC,
        PITCH_LOCK,
        FREEZE,
        PARAM_COUNT
    };

    DyingLightModule();
    ~DyingLightModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 2.0f; }
    void SetTempo(uint32_t bpm) override; // the left footswitch taps the tempo into Rate
    float GetBrightnessForLED(int led_id) const override; // the left LED follows the modulation

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();
    void CaptureFrame();
    void FrameStage();

    struct Impl;
    std::unique_ptr<Impl> m;
};
} // namespace bkshepherd
#endif
#endif
