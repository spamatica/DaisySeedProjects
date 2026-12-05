#pragma once
#ifndef SATURN_MOD_MODULE_H
#define SATURN_MOD_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <cstdint>
#ifdef __cplusplus

/** @file saturn_mod_module.h */

namespace bkshepherd {

// Saturn Mod: port of SaturnMod by VeePedalDude (CompletedFX, MIT) - modulation effects on a Sega
// Saturn sound-chip (SCSP) DSP emulator: nine compiled DSP microprograms (chorus, flanger, vibrato,
// phaser, tremolo, harmonic trem, ring mod, rotary, detune) run one step per sample on the emulated
// chip, driven by a 7-shape LFO on the chip's MIXS inputs. Two engine copies crossfade on a program
// change. The pedal's framework takes care of bypass and of the knobs; the left footswitch taps
// the tempo (Rate) and the left LED blinks at it. Mono. Single-instance only (the two sound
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
        PROGRAM,    // SWITCH_1 scroll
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
    void SetTempo(uint32_t bpm) override; // the left footswitch taps the tempo: one LFO cycle per beat
    float GetBrightnessForLED(int led_id) const override; // the left LED blinks at the Rate

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();

    uint32_t m_ctrl = 0;
    vpd::TempoBlink m_ledBlink; // the left LED
};
} // namespace bkshepherd
#endif
#endif
