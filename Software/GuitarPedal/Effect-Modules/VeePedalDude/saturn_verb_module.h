#pragma once
#ifndef SATURN_VERB_MODULE_H
#define SATURN_VERB_MODULE_H

#include "../base_effect_module.h"
#include <cstdint>
#ifdef __cplusplus

/** @file saturn_verb_module.h */

namespace bkshepherd {

// Saturn Verb: port of SaturnVerb by VeePedalDude (CompletedFX, MIT) - reverbs and echoes on a Sega
// Saturn sound-chip (SCSP) DSP emulator: eight compiled DSP microprograms (room, hall, plate, echo,
// multi-tap, swell, chorus-verb, echo-verb) run one step per sample on the emulated chip, with
// pre-delay, loop feedback ("pack"), a chip guard, ducking, LO-FI, freeze and infinite. Two engine
// copies crossfade on a program or size change. The pedal's framework takes care of bypass and of
// the knobs; FS2 tap steps the program, hold toggles Freeze (Infinite is a menu parameter). Mono.
// Single-instance only (the two sound RAM rings live in SDRAM).
class SaturnVerbModule : public BaseEffectModule {
  public:
    enum Param {
        MIX = 0,     // KNOB_1
        DECAY,       // KNOB_2
        SIZE,        // KNOB_3
        DRIVE,       // KNOB_4
        PREDELAY,    // KNOB_5 (echo programs: the echo time; SWELL: the swell time)
        MOD,         // KNOB_6
        PROGRAM,     // SWITCH_1 scroll (also FS2 tap)
        LOFI,        // SWITCH_2
        DUCK,        // SWITCH_3
        FEEDBACK,    // SWITCH_4
        FREEZE,      // FS2 hold
        INFINITE,    // FOOTSWITCH_1+2 in the original
        PARAM_COUNT
    };

    static constexpr int kCtrlStep = 16;

    SaturnVerbModule();
    ~SaturnVerbModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 10.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // tap: next program, hold: Freeze
    void AlternateFootswitchPressed() override;
    void AlternateFootswitchHeldFor1Second() override;

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();
    void ResetDsp(float sample_rate);

    uint32_t m_ctrl = 0;
};
} // namespace bkshepherd
#endif
#endif
