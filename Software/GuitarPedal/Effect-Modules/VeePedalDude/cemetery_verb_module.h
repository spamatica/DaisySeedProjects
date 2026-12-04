#pragma once
#ifndef CEMETERY_VERB_MODULE_H
#define CEMETERY_VERB_MODULE_H

#include "../base_effect_module.h"
#include <memory>
#include <cstdint>
#ifdef __cplusplus

/** @file cemetery_verb_module.h */

namespace bkshepherd {

// Cemetery Verb: port of CemeteryVerb by VeePedalDude (CompletedFX, MIT) - the "Take 2" cemetery IR
// rebuilt as an algorithmic reverb: 128 measured early-reflection taps through a reflection kernel,
// plus three 8-line feedback delay networks (Bloom ~1.5 s, Body ~15 s, Long ~25 s) with fitted EQs,
// a grain cloud (Smear..Reverse) and an Ouija board that nudges the network lines with your playing.
// FS2 tap steps the grain pitch (the Terrarium's scroll switch), hold toggles Freeze; Infinite is a
// menu parameter. Mono. Single-instance only (SDRAM network lines + histories).
class CemeteryVerbModule : public BaseEffectModule {
  public:
    enum Param {
        MIX = 0,
        DECAY,
        SIZE,
        TONE,
        EARLY,     // knob: early-reflection level (Cloud off) / cloud amount (Cloud on)
        PREDELAY,
        CLOUD,     // Terrarium SWITCH_2
        SHIMMER,   // Terrarium SWITCH_4 (needs Cloud)
        OUIJA,     // Terrarium SWITCH_1 (Drift + Ouija)
        PITCH,     // grain pitch mode, Terrarium SWITCH_3 scroll (also FS2 tap)
        FREEZE,    // FS2 hold
        INFINITE,  // both footswitches in the original
        PARAM_COUNT
    };

    CemeteryVerbModule();
    ~CemeteryVerbModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 10.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // tap: next pitch, hold: Freeze
    void AlternateFootswitchPressed() override;
    void AlternateFootswitchHeldFor1Second() override;

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    struct Impl;
    std::unique_ptr<Impl> m;
    bool m_clearing = false;
    uint32_t m_clearPos = 0;
};
} // namespace bkshepherd
#endif
#endif
