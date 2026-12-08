#pragma once
#ifndef GUITAR_FM_MODULE_H
#define GUITAR_FM_MODULE_H

#include "../base_effect_module.h"
#include "vpd_common.h"
#include <memory>
#include <cstdint>
#ifdef __cplusplus

/** @file guitar_fm_module.h */

namespace bkshepherd {

// Guitar FM: port of GuitarFM by VeePedalDude (CompletedFX, MIT) - a polyphonic YM2612-style FM guitar
// synth. A 2048-point FFT pitch tracker (decimated to 12 kHz) finds up to six notes; each gets a
// four-operator FM voice in one of the chip's eight algorithms and one of six patches. Picking
// strength drives the modulation index. The tracker analysis runs in the audio path, spread one stage
// per 16-sample control step, so no call runs long. A hi-fi guitar lane (leveller, clipping stages,
// cab) can be mixed under the synth, with an optional slap delay. The left footswitch taps the
// tempo (Rate); its LED follows the LFO lane. Mono. Single-instance only (SDRAM delay line).
class GuitarFmModule : public BaseEffectModule {
  public:
    enum Param {
        DEPTH = 0,   // A1: modulation index
        GTR_VOL,     // A2: guitar lane volume
        TOUCH,       // A3: depth follows picking strength
        RATE,        // A4: vibrato / LFO / arp speed
        CONTOUR,     // A5: modulator decay time
        SYNTH_VOL,   // A6
        VIBRATO,     // SW1
        DELAY,       // SW2
        CLEAN,       // SW3: guitar lane clean instead of lead
        PATCH,       // SW4: patch advance
        LFO_DEPTH,   // SW5: LFO -> FM depth
        ARP,         // SW6 tap: arp over the held notes
        HARMONY,     // SW6 hold: harmony (a fifth up)
        SENSITIVITY, // menu: gain into the note detection (gate, tracker, picking strength), not into the guitar lane
        NOTE_FILTER, // menu: only notes a hand could play together (one per string, within a few frets)
        PARAM_COUNT
    };

    GuitarFmModule();
    ~GuitarFmModule();

    void Init(float sample_rate) override;
    void ProcessMono(float in) override;
    void ProcessStereo(float inL, float inR) override;
    void ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) override;
    void ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) override;
    void SetEnabled(bool isEnabled) override;
    float GetMaxTrailSeconds() const override { return 0.5f; }
    void SetTempo(uint32_t bpm) override; // no Freeze parameter: the left footswitch taps the tempo (Rate)
    float GetBrightnessForLED(int led_id) const override; // the left LED follows the modulation
    void GetDebugText(char *buffer, size_t size) const override; // Show Debug: where the CPU peaks come from

  private:
    void ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n);
    void ControlStep();
    void AnalysisStep();
    void WindowIntoFft(int valid);
    void FollowPitch();

    struct Impl;
    std::unique_ptr<Impl> m;
    bool m_clearing = false;
    uint32_t m_clearPos = 0;
};
} // namespace bkshepherd
#endif
#endif
