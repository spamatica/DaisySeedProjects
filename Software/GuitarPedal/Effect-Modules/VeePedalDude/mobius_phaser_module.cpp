// Mobius Phaser: port of MobiusPhaser by VeePedalDude (https://github.com/VeePedalDude/CompletedFX,
// MIT). A barber-pole phaser steered by a Moebius strip: two voices travel the front and back laps of
// the strip (stage count 2..12 on a menu parameter), with drive, a linked cut band, a motion expander
// and a front/back tilt. The left footswitch taps the tempo (one lap per beat); its LED swells once per lap.
#include "mobius_phaser_module.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -60.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 1.0f, kGateCloseMs = 150.0f;
constexpr float kDriveBoostDb = 6.0f;
constexpr float kLapRateMinHz = 0.03f, kLapRateMaxHz = 5.0f, kRateGlideMs = 300.0f;
constexpr float kRampFastHz = 8.0f, kRampDownMs = 2500.0f;
constexpr float kGravity = 0.3f, kFling = 0.8f;
constexpr float kSweepCenterHz = 650.0f, kSpanMinOct = 1.5f, kSpanMaxOct = 6.0f;
constexpr float kWidthMaxOct = 1.5f, kSideFadeMs = 40.0f;
constexpr float kFeedbackMax = 0.9f, kFeedbackCurve = 2.0f, kFeedbackLowcutHz = 200.0f;
constexpr float kDriveMax = 20.0f, kDriveCurve = 2.0f, kContourHz = 300.0f, kContourCutDb = 9.0f;
constexpr float kFizzCutHz = 6000.0f, kDriveMakeupDb = 10.0f;
constexpr float kCutSpeedRatio = 0.5f, kCutFadeMs = 300.0f;
constexpr float kTiltMaxDb = 3.0f, kTiltPivotHz = 900.0f;
constexpr float kPhaserLevel = 0.71f;
constexpr float kMotionExpand = 0.75f, kMotionRangeDb = 9.0f, kMotionDetectMs = 15.0f, kMotionCenterMs = 1000.0f, kMotionFloorDb = -70.0f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f, kStageFadeMs = 30.0f;

constexpr int kStageCounts[5] = {2, 4, 6, 8, 12};
const char *s_stageNames[5] = {"2", "4", "6", "8", "12"};

float RateTarget(float k) { return kLapRateMinHz * powf(kLapRateMaxHz / kLapRateMinHz, k); }
float SpanTarget(float k) { return kSpanMinOct + (kSpanMaxOct - kSpanMinOct) * k; }
float WidthTarget(float k) { return kWidthMaxOct * k; }
float FeedbackTarget(float k) { return kFeedbackMax * (1.0f - powf(1.0f - k, kFeedbackCurve)); }
float BoostTarget(float k) { return vpd::DbToGain(kDriveBoostDb * fminf(1.0f, 2.0f * k)); }
float SatTarget(float k) { return k <= 0.5f ? 0.0f : powf(2.0f * k - 1.0f, kDriveCurve); }
float MixDry(float k) { return k < 0.5f ? 1.0f - 2.0f * k : 0.0f; }
float MixPhaser(float k) { return kPhaserLevel * (k < 0.5f ? 2.0f * k : 2.0f - 2.0f * k); }
float MixAllpass(float k) { return k < 0.5f ? 0.0f : 2.0f * k - 1.0f; }
float FlungWidth(float width_oct, float speed) {
    const float s = fminf(1.0f, fabsf(speed) / kRampFastHz);
    return width_oct + (kWidthMaxOct - width_oct) * kFling * s * s;
}
} // namespace

static const auto s_metaData = [] {
    std::array<ParameterMetaData, MobiusPhaserModule::PARAM_COUNT> params{};

    params[MobiusPhaserModule::RATE] = {
        name : "Rate", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 64,
        unit : " Hz", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kLapRateMinHz, kLapRateMaxHz); }};
    params[MobiusPhaserModule::SPAN] = {
        name : "Span", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 65,
        unit : " oct", decimals : 1, displayFn : [](float v) { return ParamDisplay::Lin(v, kSpanMinOct, kSpanMaxOct); }};
    params[MobiusPhaserModule::WIDTH] = {
        name : "Width", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 2, midiCCMapping : 66,
        unit : " oct", decimals : 2, displayFn : [](float v) { return ParamDisplay::Lin(v, 0.0f, kWidthMaxOct); }};
    params[MobiusPhaserModule::FEEDBACK] = {
        name : "Feedback", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 3, midiCCMapping : 67,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[MobiusPhaserModule::MIX] = {
        name : "Mix", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 4, midiCCMapping : 68,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[MobiusPhaserModule::DRIVE] = {
        name : "Drive", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 5, midiCCMapping : 69,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[MobiusPhaserModule::MOBIUS] = {
        name : "Mobius", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 70};
    params[MobiusPhaserModule::CUT] = {
        name : "Cut", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 71};
    params[MobiusPhaserModule::FALL] = {
        name : "Fall", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 72};
    params[MobiusPhaserModule::STAGES] = {
        name : "Stages", valueType : ParameterValueType::Binned, valueBinCount : 5,
        valueBinNames : s_stageNames, defaultValue : {.uint_value = 1}, knobMapping : -1, midiCCMapping : 73};

    return params;
}();

MobiusPhaserModule::MobiusPhaserModule() : BaseEffectModule() {
    m_name = "Mobius Phaser";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

MobiusPhaserModule::~MobiusPhaserModule() {
}

void MobiusPhaserModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    const float ctrlRate = sample_rate / (float)kCtrlStep;
    m_rateCoef = vpd::CoefFromMs(kRateGlideMs, ctrlRate);
    m_rampDownCoef = vpd::CoefFromMs(kRampDownMs, ctrlRate);
    m_sideCoef = vpd::CoefFromMs(kSideFadeMs, ctrlRate);
    m_paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    m_stageCoef = vpd::CoefFromMs(kStageFadeMs, ctrlRate);
    m_cutCoef = vpd::CoefFromMs(kCutFadeMs, ctrlRate);
    m_lowcutCoef = vpd::kTwoPi * kFeedbackLowcutHz / sample_rate;

    m_inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    m_limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);

    const float cut = vpd::DbToGain(-kContourCutDb);
    m_contourIn.Init(kContourHz, cut, 1.0f, sample_rate);
    m_contourOutP.Init(kContourHz, 1.0f, cut, sample_rate);
    m_contourOutA.Init(kContourHz, 1.0f, cut, sample_rate);
    m_fizzP.Init(kFizzCutHz, sample_rate);
    m_fizzA.Init(kFizzCutHz, sample_rate);
    m_tilt.Init(kTiltPivotHz, sample_rate);
    m_motion.expand = kMotionExpand;
    m_motion.range_db = kMotionRangeDb;
    m_motion.Init(kMotionDetectMs, kMotionCenterMs, kMotionFloorDb, sample_rate, ctrlRate);

    m_travel.gravity = kGravity;
    m_travel.cut_speed_ratio = kCutSpeedRatio;
    for (Voice *v : {&m_stripA, &m_stripB, &m_bandA, &m_bandB}) {
        v->Clear();
        v->width_max_oct = kWidthMaxOct;
    }

    m_travel.speed = RateTarget(0.5f);
    m_firstStep = true;
    m_span = SpanTarget(GetParameterAsFloat(SPAN));
    m_width = WidthTarget(GetParameterAsFloat(WIDTH));
    m_mixK = GetParameterAsFloat(MIX);
    m_driveK = GetParameterAsFloat(DRIVE);
    m_fbTarget = FeedbackTarget(GetParameterAsFloat(FEEDBACK));
    m_stageIndex = vpd::Clamp(GetParameterAsBinnedValue(STAGES) - 1, 0, 4);
    m_mixX.Jump(MixDry(m_mixK));
    m_mixP.Jump(MixPhaser(m_mixK));
    m_mixA.Jump(MixAllpass(m_mixK));
    m_boost.Jump(BoostTarget(m_driveK));
    m_tapTarget[kStageCounts[m_stageIndex] / 2 - 1] = 1.0f;
    for (int i = 0; i < kPairs; i++) m_tapW[i].Jump(m_tapTarget[i]);
    m_ctrl = 0;
}

void MobiusPhaserModule::ControlStep() {
    const float sr = GetSampleRate();
    m_motion.Update(kCtrlStep);
    const float dir = GetParameterAsBool(FALL) ? -1.0f : 1.0f;
    const float rate_target = RateTarget(GetParameterAsFloat(RATE));
    if (m_firstStep) { // start at the stored Rate (the settings are loaded after Init), as the sketch starts at the knob
        m_travel.speed = dir * rate_target;
        m_firstStep = false;
    }
    const float coef = fabsf(m_travel.speed) > rate_target * 1.05f ? m_rampDownCoef : m_rateCoef;
    vpd::Fonepole(m_span, SpanTarget(GetParameterAsFloat(SPAN)), m_paramCoef);
    vpd::Fonepole(m_width, WidthTarget(GetParameterAsFloat(WIDTH)), m_paramCoef);
    vpd::Fonepole(m_fbTarget, FeedbackTarget(GetParameterAsFloat(FEEDBACK)), m_paramCoef);
    vpd::Fonepole(m_mixK, GetParameterAsFloat(MIX), m_paramCoef);
    vpd::Fonepole(m_driveK, GetParameterAsFloat(DRIVE), m_paramCoef);
    vpd::Fonepole(m_bandTarget, GetParameterAsBool(CUT) ? 1.0f : 0.0f, m_cutCoef);
    if (!GetParameterAsBool(CUT) && m_bandTarget < 0.001f) m_bandTarget = 0.0f;
    const int newStage = vpd::Clamp(GetParameterAsBinnedValue(STAGES) - 1, 0, 4);
    if (newStage != m_stageIndex) m_stageIndex = newStage;
    const int pairs_on = kStageCounts[m_stageIndex] / 2;
    for (int i = 0; i < kPairs; i++) {
        vpd::Fonepole(m_tapTarget[i], i == pairs_on - 1 ? 1.0f : 0.0f, m_stageCoef);
        m_tapW[i].To(m_tapTarget[i], kCtrlStep);
    }
    const float sat = SatTarget(m_driveK);
    m_boost.To(BoostTarget(m_driveK), kCtrlStep);
    m_fizzAmt.To(sat, kCtrlStep);
    m_makeup.To(vpd::DbToGain(kDriveMakeupDb * sat), kCtrlStep);
    m_fb.To(m_fbTarget, kCtrlStep);
    m_mixX.To(MixDry(m_mixK), kCtrlStep);
    m_mixP.To(MixPhaser(m_mixK), kCtrlStep);
    m_mixA.To(MixAllpass(m_mixK), kCtrlStep);
    m_bandMix.To(m_bandTarget, kCtrlStep);

    m_travel.Advance(dir * rate_target, coef, kCtrlStep, sr);
    const bool one_sided = GetParameterAsBool(MOBIUS);
    const float log2_center = log2f(kSweepCenterHz);
    const float w = FlungWidth(m_width, m_travel.speed);
    const float g = kDriveMax * sat;
    m_stripA.Place(m_travel.q, log2_center, m_span, w, one_sided, m_sideCoef, g, sr, kCtrlStep);
    m_stripB.Place(Travel::Wrap(m_travel.q + 0.5f), log2_center, m_span, w, one_sided, m_sideCoef, g, sr, kCtrlStep);
    const bool band_on = m_bandTarget > 0.0f || m_bandMix.v > 0.0f;
    if (band_on && !m_bandRunning) {
        m_bandA.Clear();
        m_bandB.Clear();
    }
    m_bandRunning = band_on;
    if (band_on) {
        m_bandA.Place(m_travel.q_band, log2_center, m_span, w, false, m_sideCoef, g, sr, kCtrlStep);
        m_bandB.Place(Travel::Wrap(m_travel.q_band + 0.5f), log2_center, m_span, w, false, m_sideCoef, g, sr, kCtrlStep);
    }
    const float facing = m_stripA.loud.v * m_stripA.twist * m_stripA.side.v + m_stripB.loud.v * m_stripB.twist * m_stripB.side.v;
    m_tilt.Set(one_sided ? kTiltMaxDb * facing : 0.0f, kCtrlStep);
    m_gate.Update();
}

void MobiusPhaserModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;

        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x = m_boost.Next() * m_gate.Process(m_inCond.Process(dry));
        const float xc = m_contourIn.Process(x);
        const float f = m_fb.Next(), b = m_bandMix.Next();
        float tap[kPairs];
        for (int k = 0; k < kPairs; k++) tap[k] = m_tapW[k].Next();
        float a1, a2;
        m_xcLow += m_lowcutCoef * (xc - m_xcLow);
        float ph = m_stripA.Process(xc, m_xcLow, f, m_lowcutCoef, tap, a1) +
                   m_stripB.Process(xc, m_xcLow, f, m_lowcutCoef, tap, a2);
        float ap = a1 + a2;
        if (m_bandRunning) { // set by ControlStep, as the sketch decides it after the block's control update
            const float band = m_bandA.Process(xc, m_xcLow, f, m_lowcutCoef, tap, a1) +
                               m_bandB.Process(xc, m_xcLow, f, m_lowcutCoef, tap, a2);
            ph += 0.5f * b * (band - ph);
            ap += 0.5f * b * (a1 + a2 - ap);
        }
        const float mk = m_makeup.Next(), fz = m_fizzAmt.Next();
        ph = mk * m_fizzP.Process(m_contourOutP.Process(ph), fz);
        ap = mk * m_fizzA.Process(m_contourOutA.Process(ap), fz);
        float y = m_mixX.Next() * x + m_mixP.Next() * ph + m_mixA.Next() * ap;
        y = m_motion.Process(x, y);
        y = m_tilt.Process(y);
        y = m_limiter.Process(m_outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void MobiusPhaserModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void MobiusPhaserModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void MobiusPhaserModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void MobiusPhaserModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void MobiusPhaserModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled) {
        m_inCond.Reset();
        m_outCond.Reset();
        m_gate.Reset();
        m_contourIn.Reset();
        m_contourOutP.Reset();
        m_contourOutA.Reset();
        m_stripA.Clear();
        m_stripB.Clear();
        m_bandA.Clear();
        m_bandB.Clear();
        m_fizzP.Reset();
        m_fizzA.Reset();
        m_tilt.Reset();
        m_motion.Reset();
        m_limiter.Reset();
        m_xcLow = 0.0f;
        m_ctrl = 0;
    }
}

void MobiusPhaserModule::SetTempo(uint32_t bpm) { // one lap per beat
    SetParameterAsMagnitude(RATE, vpd::RateParamFromHz((float)bpm / 60.0f, kLapRateMinHz, kLapRateMaxHz));
}

float MobiusPhaserModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    // the left LED swells once per lap of the strip (once per beat after a tap)
    return led_id == 1 ? vpd::SweepLed(value, 0.5f - 0.5f * cosf(vpd::kTwoPi * m_travel.q)) : value;
}
