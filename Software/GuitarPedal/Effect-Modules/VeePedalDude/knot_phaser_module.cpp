// Knot Phaser: port of KnotPhaser by VeePedalDude (https://github.com/VeePedalDude/CompletedFX, MIT).
// A bead winds a (2,3) torus knot; its position sweeps the 6 allpass stages, breathes the stage
// spread, leans the octaves/crush between the rims and chops a stutter on the tube's ribs.
#include "knot_phaser_module.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -65.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kRateMinHz = 0.05f, kRateMaxHz = 8.0f;
constexpr float kRateGlideMs = 200.0f, kFreezeGlideMs = 60.0f;
constexpr float kRingSpread = 0.5f, kRimDepth = 0.5f;
constexpr float kSweepCenterHz = 700.0f, kDepthMaxOct = 5.0f, kSpreadMaxOct = 2.0f;
constexpr float kFeedbackMax = 0.9f, kFeedbackCurve = 2.0f, kFeedbackLowcutHz = 200.0f;
constexpr float kDriveMax = 20.0f, kDriveCurve = 2.0f, kDriveMakeupDb = 14.0f;
constexpr float kOctLevelMax = 1.0f, kOctDownTrackHz = 400.0f, kOctDownToneHz = 600.0f, kOctDownHyst = 0.15f, kOctUpToneHz = 5000.0f;
constexpr int kStutterRibs = 8;
constexpr float kStutterDuty = 0.5f, kStutterDutySwing = 0.2f, kStutterEdgeMs = 2.0f;
constexpr int kCrushHoldMax = 16;
constexpr float kCrushBitsMin = 5.0f, kCrushBitsMax = 10.0f, kCrushMix = 0.6f, kCrushFadeMs = 20.0f;
constexpr float kLevelRangeDb = 12.0f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f, kSwitchFadeMs = 15.0f;

float RateTarget(float k) { return kRateMinHz * powf(kRateMaxHz / kRateMinHz, k); }
float FeedbackTarget(float k) { return kFeedbackMax * (1.0f - powf(1.0f - k, kFeedbackCurve)); }
float DriveTarget(float k) { return kDriveMax * powf(k, kDriveCurve); }
float MakeupTarget(float k) { return vpd::DbToGain(kDriveMakeupDb * powf(k, kDriveCurve)); }
float LevelTarget(float k) { return vpd::DbToGain(kLevelRangeDb * (2.0f * k - 1.0f)); }
} // namespace

static const auto s_metaData = [] {
    std::array<ParameterMetaData, KnotPhaserModule::PARAM_COUNT> params{};

    params[KnotPhaserModule::RATE] = {
        name : "Rate", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 42,
        unit : " Hz", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kRateMinHz, kRateMaxHz); }};
    params[KnotPhaserModule::DEPTH] = {
        name : "Depth", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 43,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[KnotPhaserModule::SPREAD] = {
        name : "Spread", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 2, midiCCMapping : 44,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[KnotPhaserModule::DRIVE] = {
        name : "Drive", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 3, midiCCMapping : 45,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[KnotPhaserModule::RES] = {
        name : "Resonance", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 4, midiCCMapping : 46,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[KnotPhaserModule::LEVEL] = {
        name : "Level", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 5, midiCCMapping : 47,
        unit : " dB", decimals : 1, showSign : true,
        displayFn : [](float v) { return ParamDisplay::Lin(v, -kLevelRangeDb, kLevelRangeDb); }};
    params[KnotPhaserModule::CRUSH] = {
        name : "Crush", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 48};
    params[KnotPhaserModule::STUTTER] = {
        name : "Stutter", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 49};
    params[KnotPhaserModule::OCT_UP] = {
        name : "Oct Up", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 50};
    params[KnotPhaserModule::OCT_DOWN] = {
        name : "Oct Down", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 51};
    params[KnotPhaserModule::FREEZE] = {
        name : "Freeze", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 52};

    return params;
}();

KnotPhaserModule::KnotPhaserModule() : BaseEffectModule() {
    m_name = "Knot Phaser";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

KnotPhaserModule::~KnotPhaserModule() {
}

void KnotPhaserModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    const float ctrlRate = sample_rate / (float)kCtrlStep;
    m_rateCoef = vpd::CoefFromMs(kRateGlideMs, ctrlRate);
    m_freezeCoef = vpd::CoefFromMs(kFreezeGlideMs, ctrlRate);
    m_paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    m_switchCoef = vpd::CoefFromMs(kSwitchFadeMs, ctrlRate);
    m_crushCoef = vpd::CoefFromMs(kCrushFadeMs, ctrlRate);
    m_lowcutCoef = vpd::OnePoleCoef(kFeedbackLowcutHz, sample_rate);

    m_inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    m_octDown.Init(kOctDownTrackHz, kOctDownToneHz, kOctDownHyst, sample_rate);
    m_octUp.Init(kOctUpToneHz, sample_rate);
    m_stutter.ribs = kStutterRibs;
    m_stutter.duty = kStutterDuty;
    m_stutter.duty_swing = kStutterDutySwing;
    m_stutter.Init(kStutterEdgeMs, sample_rate);
    m_limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);

    m_knot.speed = RateTarget(0.5f);
    m_knot.SetSpeedStep(sample_rate);
    m_ctrl = 0;
    ControlStep();
    m_firstStep = true; // the first ControlStep after the settings are loaded takes the stored Rate
    m_depth = GetParameterAsFloat(DEPTH);
    m_spread = GetParameterAsFloat(SPREAD);
    m_driveK = GetParameterAsFloat(DRIVE);
    m_levelK = GetParameterAsFloat(LEVEL);
    m_fbT = FeedbackTarget(GetParameterAsFloat(RES));
    m_driveG.Jump(DriveTarget(m_driveK));
    m_driveIg.Jump(m_driveG.v > 1e-4f ? 1.0f / m_driveG.v : 0.0f);
    m_makeup.Jump(MakeupTarget(m_driveK));
    m_level.Jump(LevelTarget(m_levelK));
    m_fb.Jump(m_fbT);
}

void KnotPhaserModule::ControlStep() {
    const bool frozen = GetParameterAsBool(FREEZE);
    vpd::Fonepole(m_depth, GetParameterAsFloat(DEPTH), m_paramCoef);
    vpd::Fonepole(m_spread, GetParameterAsFloat(SPREAD), m_paramCoef);
    vpd::Fonepole(m_fbT, FeedbackTarget(GetParameterAsFloat(RES)), m_paramCoef);
    vpd::Fonepole(m_driveK, GetParameterAsFloat(DRIVE), m_paramCoef);
    vpd::Fonepole(m_levelK, GetParameterAsFloat(LEVEL), m_paramCoef);
    vpd::Fonepole(m_upT, GetParameterAsBool(OCT_UP) ? 1.0f : 0.0f, m_switchCoef);
    vpd::Fonepole(m_downT, GetParameterAsBool(OCT_DOWN) ? 1.0f : 0.0f, m_switchCoef);
    vpd::Fonepole(m_stutT, GetParameterAsBool(STUTTER) ? 1.0f : 0.0f, m_switchCoef);
    vpd::Fonepole(m_crushT, GetParameterAsBool(CRUSH) ? 1.0f : 0.0f, m_crushCoef);

    if (m_firstStep && !frozen) m_knot.speed = RateTarget(GetParameterAsFloat(RATE)); // start at the stored Rate (settings load after Init)
    m_firstStep = false;
    vpd::Fonepole(m_knot.speed, frozen ? 0.0f : RateTarget(GetParameterAsFloat(RATE)), frozen ? m_freezeCoef : m_rateCoef);
    m_knot.SetSpeedStep(GetSampleRate());
    m_knot.Advance(kCtrlStep);
    m_tubeNow = m_knot.tube;

    const float height = m_knot.Height(), rim = m_knot.Rim(), ring = m_knot.Ring();
    const float spread_oct = fmaxf(0.0f, m_spread * kSpreadMaxOct * (1.0f + kRingSpread * ring));
    m_phaser.Place(log2f(kSweepCenterHz) + 0.5f * m_depth * kDepthMaxOct * height, spread_oct, GetSampleRate(), kCtrlStep);

    const float oct = kOctLevelMax * m_spread;
    m_upG.To(oct * m_upT * (1.0f + kRimDepth * rim), kCtrlStep);
    m_downG.To(oct * m_downT * (1.0f - kRimDepth * rim), kCtrlStep);
    const float heavy = 0.5f - 0.5f * kRimDepth * rim; // inner rim crushes harder
    m_crushHold = 1 + (int)((float)(kCrushHoldMax - 1) * heavy);
    m_crushStep = 2.0f / powf(2.0f, kCrushBitsMax - (kCrushBitsMax - kCrushBitsMin) * heavy);

    const float g = DriveTarget(m_driveK);
    m_driveG.To(g, kCtrlStep);
    m_driveIg.To(g > 1e-4f ? 1.0f / g : 0.0f, kCtrlStep);
    m_makeup.To(MakeupTarget(m_driveK), kCtrlStep);
    m_fb.To(m_fbT, kCtrlStep);
    m_level.To(LevelTarget(m_levelK), kCtrlStep);
    m_stutAmt.To(m_stutT, kCtrlStep);
    m_crushAmt.To(m_crushT * kCrushMix, kCtrlStep);
    m_gate.Update();
}

void KnotPhaserModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;

        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x0 = m_gate.Process(m_inCond.Process(dry));
        float x = x0 + m_upG.Next() * m_octUp.Process(x0) + m_downG.Next() * m_octDown.Process(x0);
        x = m_makeup.Next() * vpd::Saturate(x, m_driveG.Next(), m_driveIg.Next());
        m_xLow += m_lowcutCoef * (x - m_xLow);
        float y = m_phaser.Process(x, m_xLow, m_fb.Next(), m_lowcutCoef);
        const bool frozen = GetParameterAsBool(FREEZE);
        y = m_stutter.Process(y, m_tubeNow, frozen, m_stutAmt.Next());
        m_tubeNow += m_knot.tube_step;
        if (m_tubeNow >= vpd::kTwoPi) m_tubeNow -= vpd::kTwoPi;
        y = m_crush.Process(y, m_crushHold, m_crushStep, m_crushAmt.Next());
        y *= m_level.Next();
        y = m_limiter.Process(m_outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void KnotPhaserModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void KnotPhaserModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void KnotPhaserModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void KnotPhaserModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void KnotPhaserModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled) {
        m_inCond.Reset();
        m_outCond.Reset();
        m_gate.Reset();
        m_octDown.Reset();
        m_octUp.Reset();
        m_phaser.Reset();
        m_stutter.Reset();
        m_crush.Reset();
        m_limiter.Reset();
        m_xLow = 0.0f;
        m_ctrl = 0;
    }
}

void KnotPhaserModule::SetTempo(uint32_t bpm) { // one tube winding per beat (Freeze stays a menu parameter)
    SetParameterAsMagnitude(RATE, vpd::RateParamFromHz((float)bpm / 60.0f, kRateMinHz, kRateMaxHz));
}

float KnotPhaserModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    // the left LED follows the bead over the tube, which is what sweeps the phaser
    return led_id == 1 ? vpd::SweepLed(value, 0.5f + 0.5f * m_knot.Height()) : value;
}
