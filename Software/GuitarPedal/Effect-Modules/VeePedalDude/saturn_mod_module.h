#pragma once
#ifndef SATURN_MOD_MODULE_H
#define SATURN_MOD_MODULE_H

#include "../base_effect_module.h"
#include <cstdint>
#ifdef __cplusplus

/** @file saturn_mod_module.h */

namespace bkshepherd {

// Saturn Mod: port of SaturnMod by VeePedalDude (CompletedFX, MIT) - modulation effects on a Sega
// Saturn sound-chip (SCSP) DSP emulator: nine compiled DSP microprograms (chorus, flanger, vibrato,
// phaser, tremolo, harmonic trem, ring mod, rotary, detune) run one step per sample on the emulated
// chip, driven by a 7-shape LFO on the chip's MIXS inputs. Two engine copies crossfade on a program
// change. The pedal's framework takes care of bypass and of the knobs; FS2 tap steps the program,
// holding it down is the RAMP (rate speeds up while held). Mono. Single-instance only (the two sound
// RAM rings live in SDRAM).
class SaturnModModule : public BaseEffectModule {
  public:
    enum Param {
        RATE = 0,   // KNOB_1
        DEPTH,      // KNOB_2
        FEEDBACK,   // KNOB_3
        DRIVE,      // KNOB_4
        TONE,       // KNOB_5
        MIX,        // KNOB_6
        PROGRAM,    // SWITCH_1 scroll (also FS2 tap)
        LOFI,       // SWITCH_2
        WAVE,       // SWITCH_3 scroll
        DYNAMIC,    // SWITCH_4
        PARAM_COUNT
    };

    static constexpr int kCtrlStep = 16;

    SaturnModModule();
    ~SaturnModModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 1.0f; }
    bool AlternateFootswitchForTempo() const override { return false; } // tap: next program, hold: RAMP
    void AlternateFootswitchPressed() override;
    void AlternateFootswitchReleased() override;
    void AlternateFootswitchHeldFor1Second() override;

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    uint32_t m_ctrl = 0;
};
} // namespace bkshepherd
#endif
#endif
