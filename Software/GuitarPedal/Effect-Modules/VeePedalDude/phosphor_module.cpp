// Phosphor: port of Phosphor by VeePedalDude (https://github.com/VeePedalDude/CompletedFX, MIT).
// Waveform-picture flanger: an oscilloscope snapshot's peaks and dips become the comb's taps, tuned
// to the note (anchoring), then the time base sweeps (zooms) them across the harmonics. Octave up and
// down drawn from the same picture, with optional inverse swell and Roam; the left footswitch
// taps the tempo into Sweep, and the left LED follows the Sweep.
#include "phosphor_module.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -65.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kWindowMinMs = 8.0f, kWindowMaxMs = 40.0f, kRefreshMinHz = 2.0f, kRefreshMaxHz = 40.0f;
constexpr int kTapsMin = 1, kTapsMax = 12;
constexpr float kPictureLpHz = 2000.0f, kPeakSpacingMs = 0.3f, kPictureGateDb = -50.0f, kOnsetPictureMs = 12.0f;
constexpr float kOctUpLevel = 2.4f, kOctDownLevel = 0.8f, kOctShapeMs = 0.7f, kOctLevelHz = 12.0f;
constexpr float kOctDownHyst = 0.15f, kOctDownToneHz = 600.0f, kOctHicutHz = 5000.0f, kSwitchFadeMs = 15.0f;
constexpr float kDelayMinMs = 0.25f, kGlideMinMs = 120.0f, kGlideMaxMs = 300.0f, kMatchMs = 2.0f, kTapFadeMs = 40.0f;
constexpr float kSweepMinHz = 0.05f, kSweepMaxHz = 2.0f, kSweepMaxBend = 0.08f, kSweepDepthOct = 5.0f, kSweepOffKnob = 0.03f;
constexpr float kFeedbackMax = 0.95f, kFeedbackCurve = 0.6f, kLoopCeiling = 0.7f;
constexpr float kWetHicutHz = 14000.0f, kWetLevelDb = 0.0f, kBassKeepHz = 150.0f;
constexpr float kWetPresenceDb = 3.0f, kWetPresenceHz = 2500.0f, kKeeperMaxDb = 9.0f, kKeeperCutDb = 6.0f, kKeeperMs = 300.0f;
constexpr float kTapsMakeup = 0.4f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f;

int WindowTarget(float k, float spm) { return (int)((kWindowMinMs + k * (kWindowMaxMs - kWindowMinMs)) * spm); }
float RefreshTarget(float k) { return kRefreshMinHz * powf(kRefreshMaxHz / kRefreshMinHz, k); }
int TapsTarget(float k) { return kTapsMin + (int)(k * k * (float)(kTapsMax - kTapsMin) + 0.5f); }
float GlideMs(float refresh_hz) { return vpd::Clamp(1000.0f / refresh_hz, kGlideMinMs, kGlideMaxMs); }
bool SweepOn(float k) { return k >= kSweepOffKnob; }
float SweepHz(float k) { return kSweepMinHz * powf(kSweepMaxHz / kSweepMinHz, (k - kSweepOffKnob) / (1.0f - kSweepOffKnob)); }
float ZoomAt(float phase) { return exp2f(-kSweepDepthOct * (0.5f + 0.5f * cosf(vpd::kTwoPi * phase))); }
float FeedbackTarget(float k) { return kFeedbackMax * powf(k, kFeedbackCurve); }
} // namespace

static const auto s_metaData = [] {
    std::array<ParameterMetaData, PhosphorModule::PARAM_COUNT> params{};

    params[PhosphorModule::WINDOW] = {
        name : "Window", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 86,
        unit : " ms", decimals : 0, displayFn : [](float v) { return ParamDisplay::Lin(v, kWindowMinMs, kWindowMaxMs); }};
    params[PhosphorModule::REFRESH] = {
        name : "Refresh", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 87,
        unit : " Hz", decimals : 1, displayFn : [](float v) { return ParamDisplay::Exp(v, kRefreshMinHz, kRefreshMaxHz); }};
    params[PhosphorModule::TAPS] = {
        name : "Taps", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 2, midiCCMapping : 88,
        unit : "", decimals : 0, displayFn : [](float v) { return (float)TapsTarget(v); }};
    params[PhosphorModule::FEEDBACK] = {
        name : "Feedback", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 3, midiCCMapping : 89,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v * kFeedbackMax); }};
    params[PhosphorModule::SWEEP] = {
        name : "Sweep", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 4, midiCCMapping : 90,
        unit : " Hz", decimals : 2, displayFn : [](float v) { return SweepOn(v) ? SweepHz(v) : 0.0f; }};
    params[PhosphorModule::MIX] = {
        name : "Mix", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 5, midiCCMapping : 91,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[PhosphorModule::OCT_UP] = {
        name : "Oct Up", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 92};
    params[PhosphorModule::OCT_DOWN] = {
        name : "Oct Down", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 93};
    params[PhosphorModule::INVERSE] = {
        name : "Inverse", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 94};
    params[PhosphorModule::ROAM] = {
        name : "Roam", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 95};
    params[PhosphorModule::FREEZE] = {
        name : "Freeze", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 96};

    return params;
}();

PhosphorModule::PhosphorModule() : BaseEffectModule() {
    m_name = "Phosphor";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

PhosphorModule::~PhosphorModule() {
}

void PhosphorModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    const float ctrlRate = sample_rate / (float)kCtrlStep;
    m_paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    m_fadeCoef = vpd::CoefFromMs(0.5f * kTapFadeMs, ctrlRate);
    m_switchCoef = vpd::CoefFromMs(kSwitchFadeMs, ctrlRate);
    m_keeperC = vpd::CoefFromMs(kKeeperMs, ctrlRate);

    m_samplesPerMs = sample_rate * 0.001f;
    m_wetGain = vpd::DbToGain(kWetLevelDb);
    m_presenceC = vpd::OnePoleCoef(kWetPresenceHz, sample_rate);
    m_presenceK = vpd::DbToGain(kWetPresenceDb) - 1.0f;
    m_bassC = vpd::OnePoleCoef(kBassKeepHz, sample_rate);
    m_onsetFastC = 1.0f - expf(-1.0f / (0.002f * sample_rate));
    m_onsetSlowC = 1.0f - expf(-1.0f / (0.15f * sample_rate));

    m_inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    m_limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);
    m_traceLp1.Init(false, kPictureLpHz, sample_rate);
    m_traceLp2.Init(false, kPictureLpHz, sample_rate);
    m_wetLp.Init(false, kWetHicutHz, sample_rate);
    m_combLowcut.Init(true, kBassKeepHz, sample_rate);
    m_octaves.Init(kOctShapeMs, kOctLevelHz, kOctDownToneHz, kOctHicutHz, kOctDownHyst, sample_rate);
    m_picture.samples_per_ms = m_samplesPerMs;
    m_picture.delay_min = kDelayMinMs * m_samplesPerMs;
    m_bank.delay_min = kDelayMinMs * m_samplesPerMs;
    m_bank.match_ms = kMatchMs;
    m_bank.taps_makeup = kTapsMakeup;
    m_bank.samples_per_ms = m_samplesPerMs;
    m_bank.Init();
    m_keeper.Init(sample_rate);

    m_windowK = GetParameterAsFloat(WINDOW);
    m_refreshK = GetParameterAsFloat(REFRESH);
    m_tapsK = GetParameterAsFloat(TAPS);
    m_fbK = GetParameterAsFloat(FEEDBACK);
    m_sweepK = GetParameterAsFloat(SWEEP);
    m_mixK = GetParameterAsFloat(MIX);
    m_shortestTap = kDelayMinMs * m_samplesPerMs;
    m_zoomR.Jump(1.0f);
    m_fbR.Jump(FeedbackTarget(m_fbK));
    m_mixR.Jump(m_mixK);
    m_ctrl = 0;
}

void PhosphorModule::ControlStep() {
    const float sr = GetSampleRate();
    const float ctrlMs = 1000.0f * (float)kCtrlStep / sr;
    const bool frozen = GetParameterAsBool(FREEZE);
    vpd::Fonepole(m_windowK, GetParameterAsFloat(WINDOW), m_paramCoef);
    vpd::Fonepole(m_refreshK, GetParameterAsFloat(REFRESH), m_paramCoef);
    vpd::Fonepole(m_tapsK, GetParameterAsFloat(TAPS), m_paramCoef);
    vpd::Fonepole(m_fbK, GetParameterAsFloat(FEEDBACK), m_paramCoef);
    vpd::Fonepole(m_sweepK, GetParameterAsFloat(SWEEP), m_paramCoef);
    vpd::Fonepole(m_mixK, GetParameterAsFloat(MIX), m_paramCoef);

    // 1 a new picture every 1/Refresh seconds (none while frozen); a new note gets one right away
    m_onsetHoldMs -= ctrlMs;
    if (kOnsetPictureMs > 0.0f && m_onsetHoldMs <= 0.0f && m_onsetFast > 2.0f * m_onsetSlow && m_onsetFast > vpd::DbToGain(kPictureGateDb)) {
        m_onsetWaitMs = kOnsetPictureMs;
        m_onsetHoldMs = 80.0f;
    }
    bool onset_frame = false;
    if (m_onsetWaitMs >= 0.0f) {
        m_onsetWaitMs -= ctrlMs;
        if (m_onsetWaitMs < 0.0f) onset_frame = true;
    }
    m_frameClock += RefreshTarget(m_refreshK) * ctrlMs * 0.001f;
    if (m_frameClock >= 1.0f || onset_frame) {
        if (m_frameClock >= 1.0f) m_frameClock -= 1.0f;
        if (!frozen && m_picture.Take(m_trace, WindowTarget(m_windowK, m_samplesPerMs), TapsTarget(m_tapsK), !GetParameterAsBool(ROAM))) {
            m_bank.Assign(m_picture);
        }
    }

    // 3 taps glide toward the latest picture; the time base sweeps (zooms) the whole comb
    m_bank.Glide(vpd::CoefFromMs(GlideMs(RefreshTarget(m_refreshK)), sr / (float)kCtrlStep), m_fadeCoef, kCtrlStep);
    if (SweepOn(m_sweepK)) {
        const float bend_cap = kSweepMaxBend / (kSweepDepthOct * 0.6931f * vpd::kPi * fmaxf(m_bank.Span(m_shortestTap), 1.0f) / sr);
        m_sweepPhase += fminf(SweepHz(m_sweepK), bend_cap) * ctrlMs * 0.001f;
        if (m_sweepPhase >= 1.0f) m_sweepPhase -= 1.0f;
        m_zoomT = ZoomAt(m_sweepPhase);
    } else {
        m_sweepPhase = 0.5f;
        vpd::Fonepole(m_zoomT, 1.0f, m_paramCoef);
    }
    m_zoomR.To(m_zoomT, kCtrlStep);
    m_fbR.To(FeedbackTarget(m_fbK), kCtrlStep);
    m_mixR.To(m_mixK, kCtrlStep);
    vpd::Fonepole(m_upT, GetParameterAsBool(OCT_UP) ? kOctUpLevel : 0.0f, m_switchCoef);
    vpd::Fonepole(m_downT, GetParameterAsBool(OCT_DOWN) ? kOctDownLevel : 0.0f, m_switchCoef);
    vpd::Fonepole(m_inverseT, GetParameterAsBool(INVERSE) ? 1.0f : 0.0f, m_switchCoef);
    m_upR.To(m_upT, kCtrlStep);
    m_downR.To(m_downT, kCtrlStep);
    m_inverseR.To(m_inverseT, kCtrlStep);
    m_keeper.Update(m_keeperC, kCtrlStep);
    m_gate.Update();
}

void PhosphorModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;

        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x = m_gate.Process(m_inCond.Process(dry));
        m_onsetFast += m_onsetFastC * (fabsf(x) - m_onsetFast);
        m_onsetSlow += m_onsetSlowC * (fabsf(x) - m_onsetSlow);
        const float t = m_traceLp2.Process(m_traceLp1.Process(x));
        m_trace.Write(t);
        float up, down;
        m_octaves.Process(t, m_inverseR.Next(), up, down);
        const float s = x + m_upR.Next() * up;
        const float wet = m_wetLp.Process(m_bank.Read(m_line, m_zoomR.Next(), m_shortestTap));
        const float fb = m_fbR.Next();
        m_line.Write(vpd::SoftBound(s + fb * wet, kLoopCeiling));
        m_presenceLp += m_presenceC * (wet - m_presenceLp);
        const float bright = wet + m_presenceK * (wet - m_presenceLp); // presence lift, outside the loop
        const float m = m_mixR.Next();
        const float raw = m_wetGain * m_bank.makeup_r.Next() * bright;
        m_bassClean += m_bassC * (s - m_bassClean);
        const float comb = m_combLowcut.Process(raw);
        const float c = cosf(m * vpd::kHalfPi);
        const float top = s - m_bassClean;
        float y = m_keeper.Process(top, c * top + sinf(m * vpd::kHalfPi) * comb);
        y += m_bassClean;
        y += m_downR.Next() * down;
        y = m_limiter.Process(m_outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void PhosphorModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void PhosphorModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void PhosphorModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void PhosphorModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void PhosphorModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        m_trace.Clear();
        m_line.Clear();
        m_inCond.Reset();
        m_outCond.Reset();
        m_gate.Reset();
        m_traceLp1.Reset();
        m_traceLp2.Reset();
        m_wetLp.Reset();
        m_combLowcut.Reset();
        m_octaves.Reset();
        m_bank.Reset();
        m_keeper.Reset();
        m_limiter.Reset();
        m_presenceLp = 0.0f;
        m_bassClean = 0.0f;
        m_onsetFast = m_onsetSlow = 0.0f;
        m_onsetWaitMs = -1.0f;
        m_onsetHoldMs = 0.0f;
        m_frameClock = 0.0f;
        m_ctrl = 0;
    }
}

void PhosphorModule::SetTempo(uint32_t bpm) { // one Sweep cycle per beat, 3..120 BPM (Freeze stays a menu parameter)
    const float k = vpd::RateParamFromHz((float)bpm / 60.0f, kSweepMinHz, kSweepMaxHz); // 0..1 over the Sweep range
    SetParameterAsMagnitude(SWEEP, kSweepOffKnob + (1.0f - kSweepOffKnob) * k);          // past the "off" stretch
}

float PhosphorModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    if (led_id != 1) return value;
    // the left LED follows the Sweep (the time base zooming in and out); steady with Sweep off
    return SweepOn(m_sweepK) ? vpd::SweepLed(value, 0.5f - 0.5f * cosf(vpd::kTwoPi * m_sweepPhase)) : value;
}
