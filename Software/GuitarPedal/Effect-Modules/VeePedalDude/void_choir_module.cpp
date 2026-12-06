// Void Choir: port of VoidChoir by VeePedalDude (https://github.com/VeePedalDude/CompletedFX, MIT).
// A 12-voice stepped-LFO chorus with a two-lane grain arpeggiator gated by PWM LFOs, a sub octave,
// a tight low lane (Linkwitz-Riley split), feedback that can swell into self-oscillation, crush, and
// a 6-step rotor arpeggiator (the Rotor parameter). The left footswitch taps the tempo (Rate).
#include "void_choir_module.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -65.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kRateMinHz = 0.03f, kRateMaxHz = 5.0f;
constexpr float kPwmASpeed = 1.37f, kPwmBSpeed = 0.787f, kDriftSpeed = 0.23f;
constexpr int kTriStepsDrift = 15;
constexpr float kBaseMinMs = 8.0f, kBaseMaxMs = 26.0f, kDepthMaxMs = 4.0f;
constexpr float kDelayMinMs = 5.0f, kDelayMaxMs = 35.0f, kVoiceSpreadMs = 0.33f, kDriftMs = 0.2f;
constexpr float kDutyMin = 0.08f, kDutyMax = 0.92f, kPwmEdgeMs = 5.0f, kDelayGlideMs = 10.0f, kChoirLevelDb = 10.0f;
constexpr float kGrainMs = 10.7f, kGrainWinSteps = 16, kGrainMix = 0.3f, kGrainHicutHz = 8500.0f, kGrainGateMs = 4.6f;
constexpr float kLaneASpeed = 2.0f, kLaneBSpeed = 1.5f;
constexpr float kRotorStepsPerDrift = 12.0f, kRotorFadeMs = 5.0f, kRotorBaseGlideMs = 8.0f;
constexpr float kRotorLaneA[6] = {2.0f, 1.0f, 1.5f, 2.0f, 1.0f, 1.5f};
constexpr float kRotorLaneB[6] = {1.5f, 2.0f, 1.0f, 1.0f, 1.5f, 2.0f};
constexpr float kRotorBaseMs[6] = {0.0f, 2.0f, 4.0f, 2.0f, 0.0f, -2.0f};
constexpr float kFeedbackRest = 0.0f, kFeedbackSwell = 1.3f, kSwellRiseMs = 1200.0f, kSwellFallMs = 600.0f;
constexpr float kFeedbackTapMs = 20.0f, kFeedbackLowcutHz = 80.0f, kFeedbackHicutHz = 6000.0f;
constexpr float kDriveMax = 18.0f, kDriveCurve = 2.0f, kDriveMakeupDb = 5.0f;
constexpr float kSubLevel = 0.8f, kSubTrackHz = 400.0f, kSubToneHz = 600.0f, kSubHyst = 0.15f;
constexpr float kLowLaneHz = 120.0f, kLowLaneLevel = 1.0f;
constexpr float kCrushBitsLight = 12.0f, kCrushBitsHeavy = 6.0f, kCrushHoldMax = 3, kCrushMix = 0.7f, kCrushFadeMs = 7.0f;
constexpr float kHarmSoft = 0.084f, kHarmCube = 0.042f, kMudLowHz = 150.0f, kMudHighHz = 300.0f, kMudSway = 0.25f, kMudCut = 0.245f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f, kSwitchFadeMs = 15.0f, kLinkFadeMs = 14.0f;

float BaseTarget(float k) { return kBaseMinMs + k * (kBaseMaxMs - kBaseMinMs); }
float RateTarget(float k) { return kRateMinHz * powf(kRateMaxHz / kRateMinHz, k); }
float DutyTarget(float k) { return kDutyMin + k * (kDutyMax - kDutyMin); }
float DriveTarget(float k) { return kDriveMax * powf(k, kDriveCurve); }
float MakeupTarget(float k) { return vpd::DbToGain(kDriveMakeupDb * powf(k, kDriveCurve)); }
} // namespace

static const auto s_metaData = [] {
    std::array<ParameterMetaData, VoidChoirModule::PARAM_COUNT> params{};

    params[VoidChoirModule::BASE] = {
        name : "Base", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 74,
        unit : " ms", decimals : 1, displayFn : [](float v) { return ParamDisplay::Lin(v, kBaseMinMs, kBaseMaxMs); }};
    params[VoidChoirModule::DEPTH] = {
        name : "Depth", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 75,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[VoidChoirModule::MIX] = {
        name : "Mix", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 2, midiCCMapping : 76,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[VoidChoirModule::RATE] = {
        name : "Rate", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 3, midiCCMapping : 77,
        unit : " Hz", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kRateMinHz, kRateMaxHz); }};
    params[VoidChoirModule::DRIVE] = {
        name : "Drive", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 4, midiCCMapping : 78,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[VoidChoirModule::DUTY] = {
        name : "Duty", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 5, midiCCMapping : 79,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[VoidChoirModule::CRUSH] = {
        name : "Crush", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 80};
    params[VoidChoirModule::SUB] = {
        name : "Sub", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 81};
    params[VoidChoirModule::LINK_A] = {
        name : "Link A", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 82};
    params[VoidChoirModule::LINK_B] = {
        name : "Link B", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 83};
    params[VoidChoirModule::ROTOR] = {
        name : "Rotor", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 84};
    params[VoidChoirModule::SWELL] = {
        name : "Swell", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 85};

    return params;
}();

VoidChoirModule::VoidChoirModule() : BaseEffectModule() {
    m_name = "Void Choir";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

VoidChoirModule::~VoidChoirModule() {
}

void VoidChoirModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    const float ctrlRate = sample_rate / (float)kCtrlStep;
    m_paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    m_switchCoef = vpd::CoefFromMs(kSwitchFadeMs, ctrlRate);
    m_linkCoef = vpd::CoefFromMs(kLinkFadeMs, ctrlRate);
    m_crushCoef = vpd::CoefFromMs(kCrushFadeMs, ctrlRate);
    m_rotorCoef = vpd::CoefFromMs(kRotorFadeMs, ctrlRate);
    m_rotorBaseCoef = vpd::CoefFromMs(kRotorBaseGlideMs, ctrlRate);

    m_samplesPerMs = sample_rate * 0.001f;
    m_gateCoef = 1.0f - expf(-1.0f / (kGrainGateMs * 0.001f * sample_rate));
    m_mudLoC = vpd::kTwoPi * kMudLowHz / sample_rate;
    m_mudHiC = vpd::kTwoPi * kMudHighHz / sample_rate;
    m_choirGain = vpd::DbToGain(kChoirLevelDb);
    m_riseStep = (float)kCtrlStep / (kSwellRiseMs * 0.001f * sample_rate);
    m_fallStep = (float)kCtrlStep / (kSwellFallMs * 0.001f * sample_rate);

    m_inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    m_sub.Init(kSubTrackHz, kSubToneHz, kSubHyst, sample_rate);
    m_feedback.Init(kFeedbackLowcutHz, kFeedbackHicutHz, kFeedbackTapMs, m_samplesPerMs, sample_rate);
    m_lowLane.Init(kLowLaneHz, sample_rate);
    m_lfo.pwm_a_speed = kPwmASpeed;
    m_lfo.pwm_b_speed = kPwmBSpeed;
    m_lfo.drift_speed = kDriftSpeed;
    m_rotor.steps_per_drift = kRotorStepsPerDrift;
    m_laneA.Init(0.0f, kLaneASpeed, kGrainMs, kGrainHicutHz, m_samplesPerMs, sample_rate);
    m_laneB.Init(0.25f, kLaneBSpeed, kGrainMs, kGrainHicutHz, m_samplesPerMs, sample_rate);
    m_laneA.win_steps = m_laneB.win_steps = kGrainWinSteps;
    m_choir.Init(kPwmEdgeMs, kDelayGlideMs, kVoiceSpreadMs, m_samplesPerMs, sample_rate);
    m_character.harm_soft = kHarmSoft;
    m_character.harm_cube = kHarmCube;
    m_character.mud_cut = kMudCut;
    m_limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);

    m_baseK = GetParameterAsFloat(BASE);
    m_depthK = GetParameterAsFloat(DEPTH);
    m_mixK = GetParameterAsFloat(MIX);
    m_rateK = GetParameterAsFloat(RATE);
    m_driveK = GetParameterAsFloat(DRIVE);
    m_dutyK = GetParameterAsFloat(DUTY);
    m_baseR.Jump(BaseTarget(m_baseK) * m_samplesPerMs);
    m_depthR.Jump(m_depthK * kDepthMaxMs * m_samplesPerMs);
    m_mixR.Jump(m_mixK);
    m_makeup.Jump(MakeupTarget(m_driveK));
    m_driveG.Jump(DriveTarget(m_driveK));
    m_driveIg.Jump(m_driveG.v > 1e-4f ? 1.0f / m_driveG.v : 0.0f);
    m_ctrl = 0;
}

void VoidChoirModule::ControlStep() {
    const float sr = GetSampleRate();
    vpd::Fonepole(m_baseK, GetParameterAsFloat(BASE), m_paramCoef);
    vpd::Fonepole(m_depthK, GetParameterAsFloat(DEPTH), m_paramCoef);
    vpd::Fonepole(m_mixK, GetParameterAsFloat(MIX), m_paramCoef);
    vpd::Fonepole(m_rateK, GetParameterAsFloat(RATE), m_paramCoef);
    vpd::Fonepole(m_driveK, GetParameterAsFloat(DRIVE), m_paramCoef);
    vpd::Fonepole(m_dutyK, GetParameterAsFloat(DUTY), m_paramCoef);
    vpd::Fonepole(m_linkA, GetParameterAsBool(LINK_A) ? 1.0f : 0.0f, m_linkCoef);
    vpd::Fonepole(m_linkB, GetParameterAsBool(LINK_B) ? 1.0f : 0.0f, m_linkCoef);
    vpd::Fonepole(m_subT, GetParameterAsBool(SUB) ? 1.0f : 0.0f, m_switchCoef);
    vpd::Fonepole(m_crushT, GetParameterAsBool(CRUSH) ? 1.0f : 0.0f, m_crushCoef);
    const bool swellOn = GetParameterAsBool(SWELL);
    m_swell = swellOn ? fminf(1.0f, m_swell + m_riseStep) : fmaxf(0.0f, m_swell - m_fallStep);
    vpd::Fonepole(m_rotorOn, GetParameterAsBool(ROTOR) ? 1.0f : 0.0f, m_rotorCoef);

    m_lfo.inc = RateTarget(m_rateK) / sr;
    // duty and crush from the smoothed Duty/Drive, as in the sketch (and at the control step, so the
    // block and per-sample paths agree when they change)
    m_dutyA = DutyTarget(m_dutyK);
    m_dutyB = fminf(kDutyMax, fmaxf(kDutyMin, 1.0f - m_dutyA));
    m_crushHold = 1 + (int)((float)(kCrushHoldMax - 1) * m_driveK + 0.5f);
    m_crushStep = 2.0f / powf(2.0f, kCrushBitsLight - (kCrushBitsLight - kCrushBitsHeavy) * m_driveK);
    vpd::Fonepole(m_rotorBaseMs, kRotorBaseMs[m_rotor.step] * m_rotorOn, m_rotorBaseCoef);
    m_baseR.To(fminf(kDelayMaxMs, fmaxf(kDelayMinMs, BaseTarget(m_baseK) + m_rotorBaseMs)) * m_samplesPerMs, kCtrlStep);
    m_depthR.To(m_depthK * kDepthMaxMs * m_samplesPerMs, kCtrlStep);
    m_mixR.To(m_mixK, kCtrlStep);
    const float g = DriveTarget(m_driveK);
    m_driveG.To(g, kCtrlStep);
    m_driveIg.To(g > 1e-4f ? 1.0f / g : 0.0f, kCtrlStep);
    m_makeup.To(MakeupTarget(m_driveK), kCtrlStep);
    m_fbAmt.To(kFeedbackRest + (kFeedbackSwell - kFeedbackRest) * m_swell, kCtrlStep);
    m_subG.To(kSubLevel * m_subT, kCtrlStep);
    m_crushAmt.To(kCrushMix * m_crushT, kCtrlStep);
    m_gate.Update();
}

void VoidChoirModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;

        m_lfo.Advance();
        m_rotor.Advance(m_lfo.inc, kDriftSpeed);
        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x = m_gate.Process(m_inCond.Process(dry));
        float w = x + m_subG.Next() * m_sub.Process(x);
        w += m_feedback.Process(m_mainBuf, m_fbAmt.Next());
        w = m_makeup.Next() * vpd::Saturate(w, m_driveG.Next(), m_driveIg.Next());
        const float low = m_lowLane.Low(w), high = m_lowLane.High(w);
        m_grainBuf.Write(high);
        const float speed_a = vpd::Lerp(kLaneASpeed, kRotorLaneA[m_rotor.step], m_rotorOn);
        const float speed_b = vpd::Lerp(kLaneBSpeed, kRotorLaneB[m_rotor.step], m_rotorOn);
        const float gate_a = vpd::Lerp(Square(m_lfo.pwm_a, m_dutyA), Square(m_rotor.phase, m_dutyA), m_linkA);
        const float gate_b = vpd::Lerp(Square(m_lfo.pwm_b, m_dutyB), Square(m_rotor.phase, m_dutyB), m_linkB);
        const float grains = m_laneA.Process(m_grainBuf, speed_a, gate_a, m_gateCoef) +
                             m_laneB.Process(m_grainBuf, speed_b, gate_b, m_gateCoef);
        m_mainBuf.Write(high);
        m_pwmBuf.Write(high + kGrainMix * grains);
        const float drift = kDriftMs * m_samplesPerMs * SteppedTri(m_lfo.drift, kTriStepsDrift);
        float c = m_choir.Process(m_mainBuf, m_pwmBuf, m_lfo, m_rotor.phase, m_baseR.Next() + drift, m_depthR.Next(),
                                  m_dutyA, m_dutyB, m_linkA, m_linkB, kDelayMinMs * m_samplesPerMs, kDelayMaxMs * m_samplesPerMs,
                                  kDutyMin, kDutyMax);
        c = m_crush.Process(c, m_crushHold, m_crushStep, m_crushAmt.Next());
        const float sway = 1.0f + kMudSway * SteppedTri(m_lfo.drift, kTriStepsDrift);
        const float mud_lp = fminf(0.5f, m_mudHiC * sway), mud_hp = fminf(0.5f, m_mudLoC * sway);
        c = m_character.Process(c, mud_lp, mud_hp);
        const float wet = kLowLaneLevel * low + m_choirGain * c;
        float y = vpd::Lerp(m_lowLane.Dry(x), wet, m_mixR.Next());
        y = m_limiter.Process(m_outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void VoidChoirModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void VoidChoirModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void VoidChoirModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void VoidChoirModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void VoidChoirModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        m_mainBuf.Clear();
        m_pwmBuf.Clear();
        m_grainBuf.Clear();
        m_inCond.Reset();
        m_outCond.Reset();
        m_gate.Reset();
        m_sub.Reset();
        m_feedback.Reset();
        m_lowLane.Reset();
        m_laneA.Reset();
        m_laneB.Reset();
        m_choir.Reset();
        m_crush.Reset();
        m_character.Reset();
        m_limiter.Reset();
        m_swell = 0.0f;
        m_ctrl = 0;
    }
}

void VoidChoirModule::SetTempo(uint32_t bpm) { // the left footswitch taps the tempo: one LFO cycle per beat
    SetParameterAsMagnitude(RATE, vpd::RateParamFromHz((float)bpm / 60.0f, kRateMinHz, kRateMaxHz));
}

float VoidChoirModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    // the left LED follows the main LFO as a triangle (one swell per cycle, once per beat after a tap)
    return led_id == 1 ? vpd::SweepLed(value, 1.0f - fabsf(2.0f * m_lfo.tri - 1.0f)) : value;
}
