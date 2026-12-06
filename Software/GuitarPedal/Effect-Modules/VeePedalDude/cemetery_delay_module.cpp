// Cemetery Delay: port of CemeteryDelay by VeePedalDude (https://github.com/VeePedalDude/CompletedFX,
// MIT) to the bkshepherd effect-module framework. Two delays that can feed each other: a bold main delay
// with whole-sample reads whose Busy knob fills each repeat cycle with the cemetery IR's 24 strongest
// echoes, and a grain delay (Smear to a scattered cloud) with six pitch modes and four routings between
// the two. The Ouija board (optional) lifts individual Busy taps and leans the grains with the playing.
// The pedal's framework takes care of bypass and of the knobs; the left footswitch sets Freeze while it
// is held, and the left LED blinks at the tempo implied by Time.
#include "cemetery_delay_module.h"
#include <array>
#include <cmath>
#include <cstring>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults; each has its safe range in the CompletedFX README)
constexpr float kPreBoostDb = 0.0f, kPostBoostDb = 0.0f;
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -60.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kTimeMinMs = 80.0f, kTimeMaxMs = 2000.0f, kTimeXfadeMs = 40.0f;
constexpr float kRepeatsMax = 0.95f, kBusyLevel = 0.55f;
constexpr float kGrainTimeRatio = 0.75f;
constexpr float kWetLowHz = 274.0f, kWetLowDb = -4.0f, kWetHighHz = 3743.0f, kWetHighDb = -3.5f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kRepeatLowcutHz = 60.0f, kRepeatHicutHz = 9000.0f, kLoopCeilingDb = -6.0f, kLoopReleaseMs = 400.0f;
constexpr float kFreezeFadeMs = 150.0f;
constexpr float kOuijaTapBoost = 0.6f;
constexpr float kKnobGlideMs = 20.0f;

// Both delay buffers in SDRAM (64 MB); single-instance only.
float DSY_SDRAM_BSS s_mainMem[CemeteryDelayModule::kMainLen];
float DSY_SDRAM_BSS s_grainMem[CemeteryDelayModule::kGrainLen];

static const char *s_pitchNames[cemetery::kPitchModes] = {"Smear", "Oct Up", "Fifth", "Oct Dn", "Octaves", "Reverse"};
static const char *s_routeNames[cemetery::kRoutings] = {"Parallel", "Main>Grain", "Grain>Main", "Cross"};
} // namespace

static const auto s_metaData = [] {
    std::array<ParameterMetaData, CemeteryDelayModule::PARAM_COUNT> params{};

    params[CemeteryDelayModule::MIX] = {
        name : "Mix",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 0,
        midiCCMapping : 30,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }
    };

    params[CemeteryDelayModule::TIME] = {
        name : "Time",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 1,
        midiCCMapping : 31,
        unit : " ms",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Exp(v, kTimeMinMs, kTimeMaxMs); }
    };

    params[CemeteryDelayModule::REPEATS] = {
        name : "Repeats",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.4f},
        knobMapping : 2,
        midiCCMapping : 32,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v * kRepeatsMax); }
    };

    params[CemeteryDelayModule::BUSY] = {
        name : "Busy",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 3,
        midiCCMapping : 33,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }
    };

    params[CemeteryDelayModule::GRAIN_LVL] = {
        name : "Grain",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 4,
        midiCCMapping : 34,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }
    };

    params[CemeteryDelayModule::SMEAR] = {
        name : "Smear",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 5,
        midiCCMapping : 35,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }
    };

    params[CemeteryDelayModule::GRAIN_ON] = {
        name : "Grain On",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 36
    };

    params[CemeteryDelayModule::PITCH] = {
        name : "Pitch",
        valueType : ParameterValueType::Binned,
        valueBinCount : cemetery::kPitchModes,
        valueBinNames : s_pitchNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 37
    };

    params[CemeteryDelayModule::ROUTING] = {
        name : "Routing",
        valueType : ParameterValueType::Binned,
        valueBinCount : cemetery::kRoutings,
        valueBinNames : s_routeNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 38
    };

    params[CemeteryDelayModule::OUIJA] = {
        name : "Ouija",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 39
    };

    params[CemeteryDelayModule::FREEZE] = {
        name : "Freeze",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 40
    };

    params[CemeteryDelayModule::INFINITE] = {
        name : "Infinite",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 41
    };

    return params;
}();

CemeteryDelayModule::CemeteryDelayModule() : BaseEffectModule() {
    m_name = "Cemetery Dly";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

CemeteryDelayModule::~CemeteryDelayModule() {
}

void CemeteryDelayModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);

    m_cKnob = cemetery::CoefFromMs(kKnobGlideMs, sample_rate);
    m_cBlock = cemetery::CoefFromMs(kKnobGlideMs, sample_rate / (float)kCtrlStep);
    m_cFreeze = cemetery::CoefFromMs(kFreezeFadeMs, sample_rate);

    m_inCond.Init(kPreBoostDb, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_outCond.Init(kPostBoostDb, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    m_main.Init(s_mainMem, kMainLen, kTimeXfadeMs, sample_rate);
    m_grain.Init(s_grainMem, kGrainLen, 6000.0f, sample_rate);
    m_wetTone.Init(kWetLowHz, kWetLowDb, kWetHighHz, kWetHighDb, sample_rate);
    m_limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);
    m_guardMain.Init(kRepeatLowcutHz, kRepeatHicutHz, kLoopCeilingDb, kLoopReleaseMs, sample_rate);
    m_guardGrain.Init(kRepeatLowcutHz, kRepeatHicutHz, kLoopCeilingDb, kLoopReleaseMs, sample_rate);
    m_ouija.Init(kCtrlStep, sample_rate);

    m_ctrl = 0;
    ControlStep(); // targets from the default parameters
    // start the smooths at their targets, so nothing ramps at boot
    m_dryG = m_dryT;
    m_wetG = m_wetT;
    m_repeats = m_repT;
    m_grainG = m_grainT;
    m_rt = m_rtT;
}

// Once per kCtrlStep samples: read the parameters into targets and update the block-rate parts (Busy/Smear
// smoothing, the delay time crossfade, the tap gains, the gate, the Ouija board). Keyed on a sample
// counter, not on the call, so the block and per-sample paths stay identical.
void CemeteryDelayModule::ControlStep() {
    const float mix = GetParameterAsFloat(MIX);
    m_dryT = mix < 0.5f ? 1.0f : 2.0f * (1.0f - mix);
    m_wetT = mix < 0.5f ? 2.0f * mix : 1.0f;
    m_repT = GetParameterAsFloat(REPEATS) * kRepeatsMax;
    m_grainsOn = GetParameterAsBool(GRAIN_ON);
    m_grainT = m_grainsOn ? GetParameterAsFloat(GRAIN_LVL) : 0.0f;
    m_mode = GetParameterAsBinnedValue(PITCH) - 1;
    if (m_mode < 0) m_mode = 0;
    if (m_mode >= cemetery::kPitchModes) m_mode = cemetery::kPitchModes - 1;
    int routing = GetParameterAsBinnedValue(ROUTING) - 1;
    if (routing < 0) routing = 0;
    if (routing >= cemetery::kRoutings) routing = cemetery::kRoutings - 1;
    m_ouijaOn = GetParameterAsBool(OUIJA);
    m_inf = GetParameterAsBool(INFINITE);
    m_fz = GetParameterAsBool(FREEZE) && !m_inf;
    m_rtT = cemetery::kRoute[m_grainsOn ? routing : 0]; // grain delay off: nothing routes through it

    cemetery::Fonepole(m_busy, GetParameterAsFloat(BUSY) * (float)cemetery::kMaxBusy, m_cBlock);
    cemetery::Fonepole(m_smear, GetParameterAsFloat(SMEAR), m_cBlock);

    const float sr = GetSampleRate();
    const float time_ms = kTimeMinMs * powf(kTimeMaxMs / kTimeMinMs, GetParameterAsFloat(TIME));
    m_ledBlink.SetBeat(time_ms * 0.001f, sr); // left LED blinks at the implied tempo
    int t = (int)(time_ms * 0.001f * sr);
    if (t < 1) t = 1;
    if (t > kMainLen - 16) t = kMainLen - 16;
    m_main.SetTime(t);
    m_tGrain = (float)m_main.t_now * kGrainTimeRatio;

    float tap_t[cemetery::kMaxBusy] = {0};
    for (int k = 0; k < cemetery::kMaxBusy; k++) { // Busy: taps come in strongest first, each fades in
        const float fade = fminf(1.0f, fmaxf(0.0f, m_busy - (float)k));
        tap_t[k] = cemetery::kBusy[k].level * kBusyLevel * fade * (1.0f + kOuijaTapBoost * m_ouija.boost[k]);
    }
    m_main.SetGains(tap_t, kCtrlStep);
    m_grain.lean = m_ouija.lean;
    m_gate.Update();
    m_ouija.Step(m_ouijaOn);
}

void CemeteryDelayModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    using namespace cemetery;
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        if (m_clearing) { // one sample's share of clearing both lines, before this sample's write: the clear
                          // stays ahead of the write heads (both restart at 0), so new playing is kept
            for (int k = 0; k < kClearPerSample && m_clearPos < kMainLen; k++, m_clearPos++) {
                s_mainMem[m_clearPos] = 0.0f;
                s_grainMem[m_clearPos] = 0.0f;
            }
            if (m_clearPos >= kMainLen) m_clearing = false;
        }
        m_ctrl++;
        m_ledBlink.Step();

        Fonepole(m_dryG, m_dryT, m_cKnob);
        Fonepole(m_wetG, m_wetT, m_cKnob);
        Fonepole(m_repeats, m_repT, m_cKnob);
        Fonepole(m_grainG, m_grainT, m_cKnob);
        Fonepole(m_freezeAmt, m_fz ? 1.0f : 0.0f, m_cFreeze);
        Fonepole(m_infAmt, m_inf ? 1.0f : 0.0f, m_cFreeze);
        Fonepole(m_inG, m_fz ? 0.0f : 1.0f, m_cFreeze);
        Fonepole(m_rt.mr, m_rtT.mr, m_cKnob);
        Fonepole(m_rt.mg, m_rtT.mg, m_cKnob);
        Fonepole(m_rt.gs, m_rtT.gs, m_cKnob);
        Fonepole(m_rt.gr, m_rtT.gr, m_cKnob);
        Fonepole(m_rt.gf, m_rtT.gf, m_cKnob);

        const float raw = 0.5f * (inL[i] + inR[i]); // mono: average the two input channels
        const float dry = m_gate.Process(m_inCond.Process(raw));
        if (m_ouijaOn) m_ouija.Listen(dry);

        // read both delays (their inputs are written below, once the routing is known)
        float repeat = 0.0f, busy_echoes = 0.0f;
        if (!m_clearing) m_main.Read(repeat, busy_echoes);
        const bool grain_run = m_grainsOn || m_grainG > 1e-6f || m_rt.mg > 1e-6f;
        const float grains = (grain_run && !m_clearing) ? m_grain.Process(m_mode, m_tGrain, m_smear) : 0.0f;

        // feedback: Repeats, pushed to 1 by Freeze / Infinite; every loop goes through its guard
        const float fb = m_repeats + (1.0f - m_repeats) * fmaxf(m_freezeAmt, m_infAmt);
        const float send = dry * m_inG; // Freeze keeps new playing out
        m_main.Write(send + fb * m_guardMain.Process(m_rt.mr * repeat + m_rt.mg * grains, m_freezeAmt));
        m_grain.Write(m_rt.gs * send + m_rt.gr * repeat + m_rt.gf * fb * m_guardGrain.Process(grains, m_freezeAmt));

        const float wet = m_wetTone.Process(repeat + busy_echoes) + m_grainG * grains;
        const float mixed = m_dryG * dry + m_wetG * wet;
        const float out = m_limiter.Process(m_outCond.Process(mixed));
        outL[i] = out;
        outR[i] = out;

    }
}

void CemeteryDelayModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void CemeteryDelayModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void CemeteryDelayModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void CemeteryDelayModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

// Switching the delay on starts from silence: the lines still hold what was played the last time it was on,
// which would otherwise come back as echoes (the lines are cleared over the next samples, the small filter
// and limiter states are reset at once). Not while the tail is still ringing out (Trails).
void CemeteryDelayModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        m_clearing = true;
        m_clearPos = 0;
        m_inCond.Reset();
        m_outCond.Reset();
        m_gate.Reset();
        m_main.Reset();
        m_grain.Reset();
        m_wetTone.Reset();
        m_limiter.Reset();
        m_guardMain.Reset();
        m_guardGrain.Reset();
        m_ouija.Reset();
    }
}

void CemeteryDelayModule::AlternateFootswitchPressed() { vpd::FreezePressed(*this, FREEZE, m_freezeSaved); }

void CemeteryDelayModule::AlternateFootswitchReleased() { vpd::FreezeReleased(*this, FREEZE, m_freezeSaved); }

float CemeteryDelayModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    if (led_id == 1) { // the left LED blinks at the tempo implied by Time
        return value * m_ledBlink.Value();
    }
    return value;
}
