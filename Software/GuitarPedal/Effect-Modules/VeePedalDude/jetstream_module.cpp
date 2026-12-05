// Jetstream: port of Jetstream by VeePedalDude (https://github.com/VeePedalDude/CompletedFX, MIT).
// A classic flanger with every control put to work: Manual, Width, Rate, Regen, Color and Mix, plus
// negative regen, through-zero, envelope sweep, seven sweep shapes and freeze
// (Freeze while the left footswitch is held; the left LED blinks at the sweep rate).
#include "jetstream_module.h"
#include <array>

using namespace bkshepherd;

namespace {
// TWEAK ZONE of the original sketch (defaults)
constexpr float kInputLowcutHz = 25.0f, kInputHicutHz = 18000.0f;
constexpr float kGateThresholdDb = -65.0f, kGateRatio = 2.0f, kGateRangeDb = 18.0f;
constexpr float kGateDetectMs = 30.0f, kGateOpenMs = 0.1f, kGateCloseMs = 150.0f;
constexpr float kManualMinMs = 0.2f, kManualMaxMs = 10.0f;
constexpr float kWidthMaxOct = 4.0f, kDelayFloorMs = 0.05f, kDelayCeilMs = 20.0f;
constexpr float kRateMinHz = 0.03f, kRateMaxHz = 8.0f;
constexpr float kShapeFadeMs = 60.0f, kRampReturn = 0.15f, kSquareEdge = 0.25f, kStepGlide = 0.12f;
constexpr float kSweepMaxBend = 0.12f, kCornerRound = 12.0f;
constexpr float kEnvAttackMs = 5.0f, kEnvReleaseMinMs = 40.0f, kEnvReleaseMaxMs = 2000.0f;
constexpr float kEnvFloorDb = -50.0f, kEnvTopDb = -12.0f, kModeFadeMs = 50.0f;
constexpr float kRegenMax = 0.95f, kLoopCeiling = 0.7f, kLoopLowcutHz = 120.0f;
constexpr float kColorDarkHz = 1200.0f, kColorBrightHz = 16000.0f, kNotchKeepMax = 0.6f;
constexpr float kPolarityFadeMs = 20.0f, kTzFadeMs = 30.0f;
constexpr float kBassKeepHz = 150.0f, kKeeperMaxDb = 6.0f, kKeeperCutDb = 18.0f, kKeeperMs = 300.0f;
constexpr float kLimitDbfs = -0.5f, kLimitReleaseMs = 150.0f, kLimitLookaheadMs = 1.0f;
constexpr float kParamGlideMs = 40.0f, kTapReleaseKnob = 0.05f;

constexpr int kShapeCount = 7;
const char *s_shapeNames[kShapeCount] = {"Triangle", "Sine", "Rise", "Fall", "Square", "Drift", "Steps"};

float ManualMs(float k) { return kManualMinMs * powf(kManualMaxMs / kManualMinMs, k); }
float WidthOct(float k) { return kWidthMaxOct * k; }
float CentreMs(float manual_ms, float width_oct) { // slides the centre so the whole sweep fits
    const float half = exp2f(0.5f * width_oct);
    return vpd::Clamp(manual_ms, kDelayFloorMs * half, kDelayCeilMs / half);
}
float RateHz(float k) { return kRateMinHz * powf(kRateMaxHz / kRateMinHz, k); }
float ReleaseMs(float k) { return kEnvReleaseMaxMs * powf(kEnvReleaseMinMs / kEnvReleaseMaxMs, k); }
float RegenTarget(float k) { return kRegenMax * k; }
float ColorHz(float k) { return kColorDarkHz * powf(kColorBrightHz / kColorDarkHz, k); }
} // namespace

static const auto s_metaData = [] {
    std::array<ParameterMetaData, JetstreamModule::PARAM_COUNT> params{};

    params[JetstreamModule::MANUAL] = {
        name : "Manual", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 0, midiCCMapping : 53,
        unit : " ms", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kManualMinMs, kManualMaxMs); }};
    params[JetstreamModule::WIDTH] = {
        name : "Width", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 1, midiCCMapping : 54,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[JetstreamModule::RATE] = {
        name : "Rate", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 2, midiCCMapping : 55,
        unit : " Hz", decimals : 2, displayFn : [](float v) { return ParamDisplay::Exp(v, kRateMinHz, kRateMaxHz); }};
    params[JetstreamModule::REGEN] = {
        name : "Regen", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.0f}, knobMapping : 3, midiCCMapping : 56,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v * kRegenMax); }};
    params[JetstreamModule::COLOR] = {
        name : "Color", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 4, midiCCMapping : 57,
        unit : " Hz", decimals : 0, displayFn : [](float v) { return ParamDisplay::Exp(v, kColorDarkHz, kColorBrightHz); }};
    params[JetstreamModule::MIX] = {
        name : "Mix", valueType : ParameterValueType::Float, valueBinCount : 0,
        defaultValue : {.float_value = 0.5f}, knobMapping : 5, midiCCMapping : 58,
        unit : " %", decimals : 0, displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[JetstreamModule::NEGATIVE] = {
        name : "Negative", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 59};
    params[JetstreamModule::THROUGH_ZERO] = {
        name : "ThruZero", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 60};
    params[JetstreamModule::ENVELOPE] = {
        name : "Envelope", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 61};
    params[JetstreamModule::SHAPE] = {
        name : "Shape", valueType : ParameterValueType::Binned, valueBinCount : kShapeCount,
        valueBinNames : s_shapeNames, defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 62};
    params[JetstreamModule::FREEZE] = {
        name : "Freeze", valueType : ParameterValueType::Bool, valueBinCount : 0,
        defaultValue : {.uint_value = 0}, knobMapping : -1, midiCCMapping : 63};

    return params;
}();

JetstreamModule::JetstreamModule() : BaseEffectModule() {
    m_name = "Jetstream";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

JetstreamModule::~JetstreamModule() {
}

void JetstreamModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    const float ctrlRate = sample_rate / (float)kCtrlStep;
    m_paramCoef = vpd::CoefFromMs(kParamGlideMs, ctrlRate);
    m_keeperC = vpd::CoefFromMs(kKeeperMs, ctrlRate);
    m_polarityCoef = vpd::CoefFromMs(kPolarityFadeMs, ctrlRate);
    m_tzCoef = vpd::CoefFromMs(kTzFadeMs, ctrlRate);
    m_envModeCoef = vpd::CoefFromMs(kModeFadeMs, ctrlRate);

    m_samplesPerMs = sample_rate * 0.001f;
    m_inCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_outCond.Init(0.0f, kInputLowcutHz, kInputHicutHz, sample_rate);
    m_gate.Init(kGateThresholdDb, kGateRatio, kGateRangeDb, kGateDetectMs, kGateOpenMs, kGateCloseMs, sample_rate);
    m_limiter.Init(kLimitDbfs, kLimitReleaseMs, kLimitLookaheadMs, sample_rate);
    m_lfo.ramp_return = kRampReturn;
    m_lfo.square_edge = kSquareEdge;
    m_lfo.step_glide = kStepGlide;
    m_lfo.Init(kShapeFadeMs, sample_rate);
    m_envelope.floor_db = kEnvFloorDb;
    m_envelope.top_db = kEnvTopDb;
    m_envelope.Init(kEnvAttackMs, sample_rate);
    m_flangeLine.Init();
    m_dryLine.Init();
    m_flange.Init(&m_flangeLine, kLoopLowcutHz, sample_rate);
    m_keeper.keeper_max_db = kKeeperMaxDb;
    m_keeper.keeper_cut_db = kKeeperCutDb;
    m_keeper.Init(sample_rate);
    m_wetLowcut.Init(true, kBassKeepHz, sample_rate);
    m_bassC = vpd::OnePoleCoef(kBassKeepHz, sample_rate);

    m_manualK = GetParameterAsFloat(MANUAL);
    m_widthK = GetParameterAsFloat(WIDTH);
    m_rateK = GetParameterAsFloat(RATE);
    m_regenK = GetParameterAsFloat(REGEN);
    m_colorK = GetParameterAsFloat(COLOR);
    m_mixK = GetParameterAsFloat(MIX);
    m_shape = GetParameterAsBinnedValue(SHAPE) - 1;
    m_polarityT = GetParameterAsBool(NEGATIVE) ? -1.0f : 1.0f;
    m_manualR.Jump(CentreMs(ManualMs(m_manualK), WidthOct(m_widthK)));
    m_widthR.Jump(WidthOct(m_widthK));
    m_regenR.Jump(RegenTarget(m_regenK) * m_polarityT);
    m_mixR.Jump(m_mixK);
    m_flange.color_c = vpd::OnePoleCoef(ColorHz(m_colorK), sample_rate);
    m_ctrl = 0;
}

void JetstreamModule::SetTempo(uint32_t bpm) {
    m_tapHz = vpd::Clamp((float)bpm / 60.0f, kRateMinHz, kRateMaxHz);
    m_tapActive = true;
    m_rateAtTap = GetParameterAsFloat(RATE);
}

void JetstreamModule::AlternateFootswitchPressed() { vpd::FreezePressed(*this, FREEZE, m_freezeSaved); }

void JetstreamModule::AlternateFootswitchReleased() { vpd::FreezeReleased(*this, FREEZE, m_freezeSaved); }

void JetstreamModule::ControlStep() {
    const float sr = GetSampleRate();
    vpd::Fonepole(m_manualK, GetParameterAsFloat(MANUAL), m_paramCoef);
    vpd::Fonepole(m_widthK, GetParameterAsFloat(WIDTH), m_paramCoef);
    vpd::Fonepole(m_rateK, GetParameterAsFloat(RATE), m_paramCoef);
    vpd::Fonepole(m_regenK, GetParameterAsFloat(REGEN), m_paramCoef);
    vpd::Fonepole(m_colorK, GetParameterAsFloat(COLOR), m_paramCoef);
    vpd::Fonepole(m_mixK, GetParameterAsFloat(MIX), m_paramCoef);
    if (m_tapActive && fabsf(GetParameterAsFloat(RATE) - m_rateAtTap) > kTapReleaseKnob) m_tapActive = false;

    const int shape = vpd::Clamp(GetParameterAsBinnedValue(SHAPE) - 1, 0, kShapeCount - 1);
    if (shape != m_shape) {
        m_shape = shape;
        m_lfo.SetShape(shape);
    }

    const bool frozen = GetParameterAsBool(FREEZE);
    const float width_oct = WidthOct(m_widthK), centre_ms = CentreMs(ManualMs(m_manualK), width_oct);
    const float bend_per_hz = centre_ms * 0.001f * exp2f(0.5f * width_oct) * 0.6931f * width_oct * m_lfo.Steepness();
    const float rate_hz = fminf(m_tapActive ? m_tapHz : RateHz(m_rateK), kSweepMaxBend / fmaxf(bend_per_hz, 1e-6f));
    m_lfoInc = frozen ? 0.0f : rate_hz / sr;
    m_ledBlink.SetHz(rate_hz, sr);
    m_ledBlink.Advance(kCtrlStep);
    m_roundC = frozen ? 0.0f : vpd::OnePoleCoef(kCornerRound * rate_hz, sr);
    m_envelope.SetRelease(ReleaseMs(m_rateK), sr);
    m_envPosR.To(m_envelope.Position(), kCtrlStep);
    vpd::Fonepole(m_polarityT, GetParameterAsBool(NEGATIVE) ? -1.0f : 1.0f, m_polarityCoef);
    vpd::Fonepole(m_tzT, GetParameterAsBool(THROUGH_ZERO) ? 1.0f : 0.0f, m_tzCoef);
    vpd::Fonepole(m_envModeT, GetParameterAsBool(ENVELOPE) ? 1.0f : 0.0f, m_envModeCoef);
    m_manualR.To(centre_ms, kCtrlStep);
    m_widthR.To(width_oct, kCtrlStep);
    m_regenR.To(RegenTarget(m_regenK) * m_polarityT, kCtrlStep);
    m_mixR.To(m_mixK, kCtrlStep);
    m_tzR.To(m_tzT, kCtrlStep);
    m_envModeR.To(m_envModeT, kCtrlStep);
    m_flange.color_c = vpd::OnePoleCoef(ColorHz(m_colorK), sr);
    m_keeper.Update(m_keeperC, kCtrlStep);
    m_gate.Update();
}

void JetstreamModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    const bool frozen = GetParameterAsBool(FREEZE);
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;

        const float dry = 0.5f * (inL[i] + inR[i]);
        const float x = m_gate.Process(m_inCond.Process(dry));
        if (!frozen) m_envelope.Process(x);
        const float lfo_pos = m_lfo.Next(m_lfoInc, m_roundC);
        const float pos = vpd::Lerp(lfo_pos, m_envPosR.Next(), m_envModeR.Next());
        const float manual_ms = m_manualR.Next();
        const float delay_ms = vpd::Clamp(manual_ms * exp2f(m_widthR.Next() * (pos - 0.5f)), kDelayFloorMs, kDelayCeilMs);
        const float regen = m_regenR.Next();
        const float wet = (1.0f + vpd::Clamp(regen, -kNotchKeepMax, kNotchKeepMax)) *
                          m_flange.Process(x, delay_ms * m_samplesPerMs, regen, kLoopCeiling);
        const float late = m_dryLine.ReadHermite(manual_ms * m_samplesPerMs); // through-zero: the dry
        m_dryLine.Write(x);                                                   // sits at the sweep's centre
        const float s = vpd::Lerp(x, late, m_tzR.Next());
        m_bassClean += m_bassC * (s - m_bassClean);
        const float top = s - m_bassClean; // equal-power mix above the bass (no dip at noon)
        const float m = m_mixR.Next();
        float y = m_keeper.Process(top, cosf(m * vpd::kHalfPi) * top + sinf(m * vpd::kHalfPi) * m_wetLowcut.Process(wet));
        y += m_bassClean; // the deep bass stays clean
        y = m_limiter.Process(m_outCond.Process(y));
        outL[i] = y;
        outR[i] = y;
    }
}

void JetstreamModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void JetstreamModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void JetstreamModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void JetstreamModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void JetstreamModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        m_flange.Reset();
        m_dryLine.Init();
        m_inCond.Reset();
        m_outCond.Reset();
        m_gate.Reset();
        m_limiter.Reset();
        m_keeper.Reset();
        m_wetLowcut.Reset();
        m_bassClean = 0.0f;
        m_ctrl = 0;
    }
}

float JetstreamModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    return led_id == 1 ? m_ledBlink.Led(value) : value; // the left LED blinks at the Rate (or the tapped tempo)
}
