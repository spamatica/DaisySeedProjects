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
// the knobs; Freeze is on while the left footswitch is held (Infinite is a menu parameter). Mono.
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
        PROGRAM,     // SWITCH_1 scroll
        LOFI,        // SWITCH_2
        DUCK,        // SWITCH_3
        FEEDBACK,    // SWITCH_4
        FREEZE,      // also on while the left footswitch is held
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
    bool AlternateFootswitchForTempo() const override { return false; } // the left footswitch is Freeze (while held)
    void AlternateFootswitchPressed() override;                          // Freeze on while the left button is held
    void AlternateFootswitchReleased() override;                         // Freeze back to its previous state

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();
    void ResetDsp(float sample_rate);

    uint32_t m_ctrl = 0;
    bool m_freezeSaved = false;
};
} // namespace bkshepherd
#endif
#endif
