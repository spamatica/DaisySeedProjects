// Saturn Mod: port of SaturnMod by VeePedalDude (https://github.com/VeePedalDude/CompletedFX,
// MIT) to the bkshepherd effect-module framework. Modulation effects on a Sega Saturn sound-chip
// (SCSP) DSP emulator: nine compiled DSP microprograms (generated from dsp/*.scsp, kept verbatim
// below) run one step per sample on the emulated chip, driven by a 7-shape LFO on the chip's MIXS
// inputs; two engine copies crossfade on a program change. The sketch's Terrarium knob/switch reads
// are replaced by the module's parameters, its footswitch logic by the alternate-footswitch hooks
// (the left footswitch taps the tempo, the left LED follows the LFO), and the pedal framework
// takes care of bypass. Control updates
// run every kCtrlStep samples keyed on a sample counter, so the block and per-sample paths stay
// identical. The two sound RAM rings (2 x 64 K words) live in SDRAM; single-instance only.
#include "saturn_mod_module.h"
#include "vpd_common.h"
#include "daisysp.h"
#include <array>
#include <cmath>
#include <cstring>

using namespace bkshepherd;

static SaturnModModule *s_self = nullptr;
static float Knob(int p) { return s_self->GetParameterAsFloat(p); }
static bool ParBool(int p) { return s_self->GetParameterAsBool(p); }
static int ParBin(int p) { return s_self->GetParameterAsBinnedValue(p) - 1; }

namespace {
// the two engines' sound RAM rings in SDRAM (64 K words each)
uint16_t DSY_SDRAM_BSS s_scspRam[2][65536];

// =============================================================================
// TWEAK ZONE
// =============================================================================

// --- Programs (SWITCH_1 steps through them in this order) --------------------
const int   START_PROGRAM    = 0;        // 0 CHORUS 1 FLANGER 2 VIBRATO 3 PHASER 4 TREMOLO 5 HARMONIC 6 RING 7 ROTARY 8 DETUNE
//                              CHORUS FLANG  VIBR   PHASE  TREM   HARM   RING   ROTARY DETUNE
const float PROGRAM_LEVEL[9] = {2.6f,  1.4f,  1.94f, 1.65f, 1.91f, 1.91f, 1.91f, 3.17f, 3.33f};  // x wet level. Safe 0.1..8

// --- LFO (SWITCH_3 steps through the shapes) ---------------------------------
const int   START_WAVE       = 0;        // 0 SINE 1 TRIANGLE 2 SQUARE 3 RAMP UP 4 RAMP DOWN 5 RANDOM STEPS 6 RANDOM DRIFT
const float RATE_MIN_HZ      = 0.05f;    // Hz at KNOB_1 = 0. Safe 0.01..1
const float RATE_MAX_HZ      = 10.0f;    // Hz at full knob. Safe 2..20
const float EDGE_MS          = 8.0f;     // ms: square / ramp / step edges are rounded this much (no clicks,
                                         //   no pitch jumps on the delay programs). Safe 1..20
const float WAVE_GLIDE_MS    = 120.0f;   // ms a new shape (SWITCH_3) glides in over. Safe 20..500

// --- tap tempo (FOOTSWITCH_1 + 2 in the sketch; the left footswitch here) ----------
const float TAP_MAX_MS       = 2500.0f;  // ms: two taps further apart than this start over. Safe 1000..5000
const float TAP_RELEASE      = 0.04f;    // 0..1: turning RATE this far leaves tap tempo. Safe 0.01..0.2

// --- DYNAMIC (SWITCH_4) -----------------------------------------------------------
const float DYN_FULL_LEVEL   = 0.2f;     // input level (0..1) that gives full depth. Safe 0.02..0.6
const float DYN_MIN_DEPTH    = 0.15f;    // 0..1 of DEPTH left when you play softly. Safe 0..0.8
const float DYN_RATE         = 0.5f;     // x rate added when you dig in (0.5 = up to 1.5x). Safe 0..2
const float DYN_ATTACK_MS    = 5.0f;     // ms. Safe 1..50
const float DYN_RELEASE_MS   = 200.0f;   // ms. Safe 30..2000

// --- The programs ---------------------------------------------------------------------
const float CHORUS_CENTER_MS = 7.0f;     // ms delay the voices sweep around. Safe 3..12
const float CHORUS_DEPTH_MS  = 3.5f;     // ms of sweep at full DEPTH. Safe 0.5..5
const float FLANGER_MIN_MS   = 0.25f;    // ms at the near end of the sweep. Safe 0.05..2
const float FLANGER_DEPTH_MS = 6.0f;     // ms of sweep at full DEPTH. Safe 1..10
const float FLANGER_FB_MAX   = 0.9f;     // 0..1 feedback at full FEEDBACK. Keep < 0.95
const float VIBRATO_CENTER_MS = 4.0f;    // ms. Safe 2..10
const float VIBRATO_DEPTH_MS = 3.5f;     // ms of sweep each way at full DEPTH. Safe 0.5..VIBRATO_CENTER_MS
const float VIBRATO_FB_MAX   = 0.5f;     // 0..1. Safe 0..0.8
const float PHASER_LOW_HZ    = 150.0f;   // Hz: the bottom of the sweep. Safe 50..500
const float PHASER_OCTAVES   = 4.0f;     // octaves of sweep at full DEPTH. Safe 1..5
const float PHASER_FB_MAX    = 0.75f;    // 0..1. Keep < 0.9
const float TREM_CHOP_MAX    = 8.0f;     // x: how square full FEEDBACK makes the tremolo. Safe 1..20
const float HARM_LOW_HZ      = 200.0f;   // Hz crossover at FEEDBACK = 0. Safe 80..800
const float HARM_HIGH_HZ     = 2000.0f;  // Hz at full FEEDBACK. Safe 500..5000
const float RING_MIN_HZ      = 20.0f;    // Hz carrier at RATE = 0. Safe 1..100
const float RING_MAX_HZ      = 2000.0f;  // Hz at full RATE. Safe 300..5000
const float RING_WOBBLE_OCT  = 0.5f;     // octaves of carrier wobble at full FEEDBACK. Safe 0..2
const float RING_WOBBLE_HZ   = 5.0f;     // Hz of that wobble. Safe 0.5..20
const float RING_EDGE_X      = 4.0f;     // x the carrier's pitch: where its edges are rounded off (lower = softer). Safe 3..40
const float ROTARY_SLOW_MIN_HZ = 0.3f;   // Hz the rotors spin at RATE = 0 (slow). Safe 0.1..2
const float ROTARY_SLOW_MAX_HZ = 1.5f;   // Hz at full RATE. Safe 0.5..3
const float ROTARY_DRUM_RATIO = 0.85f;   // x the horn's speed. Safe 0.5..1
const float ROTARY_XOVER_HZ  = 800.0f;   // Hz between drum and horn. Safe 300..2000
const float ROTARY_HORN_MS_DOPPLER = 0.5f; // ms the horn's path changes the delay. Safe 0.1..1.5
const float ROTARY_DRUM_MS_DOPPLER = 0.25f;
const float ROTARY_HORN_AM   = 0.4f;     // 0..1 how much the horn's level swings. Safe 0..0.8
const float ROTARY_DRUM_AM   = 0.25f;
const float DETUNE_CENTS     = 25.0f;    // cents up and down at full DEPTH. Safe 2..100
const float DETUNE_WINDOW_MS = 18.0f;    // ms window of each pitch shifter (shorter = more flutter). Safe 8..20
const float DETUNE_WOBBLE    = 0.3f;     // 0..1: RATE's LFO moves the detune this much. Safe 0..1
const float DETUNE_FB_MAX    = 0.6f;     // 0..1 regeneration at full FEEDBACK. Keep < 0.8

// --- 1 Drive (KNOB_4) ------------------------------------------------------------
const float DRIVE_CLEAN_UNTIL = 0.5f;    // 0..1: below this DRIVE is a clean boost only. Safe 0..0.8
const float DRIVE_PRE_MAX_DB = 24.0f;    // dB more into the chip at full knob. Safe 6..36
const float IN_GAIN_MIN      = 0.25f;    // the programs' input gain at knob 0. Safe 0.1..0.5
const float IN_GAIN_MAX      = 0.6f;     // at full knob: the chip saturates inside. Safe 0.3..0.99
const float DRIVE_POST_MAX_DB = 9.0f;    // dB of boost on the whole output at full knob. Safe 0..18
const float DRIVE_WET_COMP   = 0.7f;     // 0..1 how much of the drive is taken back off the wet. Safe 0..1

// --- 0 PRE-CONDITIONING: into the pedal ------------------------------------------
const float PRE_BOOST_DB     = 0.0f;     // dB into the whole pedal, dry and chip: the "EXTS" input (how CD audio
                                         //   entered the Saturn's sound chip). Its mixer moved in 6 dB steps, so
                                         //   6 = one step. Above 0 the chip saturates earlier on the DRIVE knob
                                         //   (raise it for a weak pickup or a grittier chip). Safe -12..+12
const float GATE_THRESHOLD_DB = -60.0f;  // dBFS (average level). Below it the soft gate turns hiss down. Safe -90..-45
const float GATE_RATIO       = 2.0f;     // 2 = every 1 dB under the threshold becomes 2 dB. Safe 1.5..4
const float GATE_RANGE_DB    = 18.0f;    // dB. The most it ever turns down (soft: never a hard mute). 0 = off. Safe 0..40
const float GATE_DETECT_MS   = 30.0f;    // ms. How long the level detector takes to fall (it rises in 1 ms). Safe 10..100
const float GATE_OPEN_MS     = 1.0f;     // ms. How fast it opens when you play. Safe 0.5..5
const float GATE_CLOSE_MS    = 150.0f;   // ms. How gently it closes as a note dies. Safe 50..500

// --- 11 POST-CONDITIONING: the SATURN BOOST ------------------------------------------
const float POST_BOOST_DB    = 6.0f;     // dB after the mix: one step of the chip's mixer. Set in 6 dB steps for
                                         //   the theme (0, 6, 12), or any dB you like. The limiter (12) holds the
                                         //   peaks, so more = louder and denser. Safe -12..+12

// --- 0b / 11b Clean-up (input) and DAC smoothing (output), 2 low cut, 3 soft clip ------
const float CLEAN_HP_HZ      = 20.0f;    // Hz subsonic cut, in and out. Safe 10..60
const float CLEAN_LP_HZ      = 20000.0f; // Hz ultrasonic cut, in and out. Safe 10000..21000
const float CHIP_LOW_CUT_HZ  = 40.0f;    // Hz, 24 dB/oct, into the chip (modulation keeps the lows). Safe 20..200
const float SEND_KNEE        = 0.5f;     // 0..1 of the chip's full scale where the soft clip starts. Safe 0.3..0.9
const float SEND_CEILING     = 0.9f;     // 0..1 the most the chip's input sees. Safe SEND_KNEE..0.99

// --- LO-FI (SWITCH_2) ----------------------------------------------------------------
const int   LOFI_RAM_BITS    = 12;       // bits kept in the linear sample RAM. Safe 8..16
const float LOFI_LOWPASS_HZ  = 9000.0f;  // Hz on the wet. Safe 4000..11000

// --- 6 DC, 7 tail gate, 8 tone, 9 crossfade, 10 mix, 12 limiter -------------------------
const float DC_TRACK_HZ      = 5.0f;     // Hz. Safe 2..20 (low: the tremolo programs pass sub-bass)
const float TAIL_GATE_STEPS  = 4.0f;     // chip output steps under which the wet fades to silence. Safe 2..64
const float TAIL_GATE_RANGE  = 2.5f;     // x: fully shut at TAIL_GATE_STEPS / this. Safe 2..8
const float TONE_MIN_HZ      = 800.0f;   // Hz wet low-pass at KNOB_5 = 0. Safe 300..3000
const float TONE_MAX_HZ      = 20000.0f; // Hz at full knob (open). Safe 8000..21000
const float TONE_GLIDE_MS    = 30.0f;    // ms. Safe 5..200
const float XFADE_MS         = 150.0f;   // ms a new program crossfades in. Safe 30..1000
const float GATE_OUT_MS      = 15.0f;    // ms fade out before a LO-FI change. Safe 5..50
const float GATE_IN_MS       = 40.0f;    // ms fade in after. Safe 5..200
const float MIX_GLIDE_MS     = 20.0f;    // ms. Safe 5..100
const float COEF_GLIDE_MS    = 300.0f;   // ms for a chip coefficient to go from 0 to 1. Safe 10..1000
const float LIMIT_THRESHOLD  = 0.7f;     // output level the limiter holds peaks to. Safe 0.4..0.9
const float LIMIT_ATTACK_MS  = 1.0f;     // ms. Safe 0.2..5
const float LIMIT_HOLD_MS    = 20.0f;    // ms a peak is held. Safe 10..50
const float LIMIT_RELEASE_MS = 150.0f;   // ms. Safe 30..1000
const float LIMIT_KNEE       = 0.85f;    // a last soft clip. Safe 0.7..0.95
const float LIMIT_CEILING    = 0.97f;    // the most that gets out. Safe LIMIT_KNEE..1

// --- LED_2 -------------------------------------------------------------------------
const uint32_t BLINK_MS      = 160;      // ms on and off per blink of a program / wave number
const uint32_t TEMPO_FLASH_MS = 40;      // ms flash per LFO cycle while tap tempo is in use

// =============================================================================
// MODULES (signal-flow order)
// =============================================================================
float s_sr = 48000.0f;

float CoefFromMs(float ms, float rate) { return 1.0f / (ms * 0.001f * rate); }
float DbToGain(float db) { return powf(10.0f, db * 0.05f); }
int16_t ToCoef(float v) {                                // -1..1 -> 13-bit DSP coefficient (4096 = 1)
  int32_t c = (int32_t)lrintf(v * 4096.0f);
  return (int16_t)(c < -4096 ? -4096 : (c > 4095 ? 4095 : c));
}
float KneeClip(float x, float knee, float ceiling) {   // straight below knee, then a tanh bend up to ceiling
  const float a = fabsf(x);
  if (a <= knee) return x;
  const float y = knee + (ceiling - knee) * tanhf((a - knee) / (ceiling - knee));
  return x < 0.0f ? -y : y;
}

struct Butter2 {
  float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f, z1 = 0.0f, z2 = 0.0f;
  void Init(bool highpass, float hz, float rate) { SetCoefs(highpass, hz, rate); z1 = z2 = 0.0f; }
  void SetCoefs(bool highpass, float hz, float rate) {     // new coefficients, the state kept (a moving filter)
    const float w = 2.0f * vpd::kPi * hz / rate, c = cosf(w), alpha = sinf(w) * 0.70710678f;   // Q = 1/sqrt(2)
    const float a0 = 1.0f + alpha;
    b1 = (highpass ? -(1.0f + c) : (1.0f - c)) / a0;
    b0 = b2 = (highpass ? (1.0f + c) : (1.0f - c)) * 0.5f / a0;
    a1 = -2.0f * c / a0;
    a2 = (1.0f - alpha) / a0;
  }
  float Process(float x) {             // transposed direct form II
    const float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

// ---- The programs' memory layouts (generated from dsp/*.scsp by dsp/gen_mod.py) ----
enum LineClass { SIZE_LINE, TIME_LINE, FIXED_LINE };
struct LineDef { uint16_t length; uint8_t cls; };         // a delay line, its length at 44.1 kHz
struct AddrDef { uint8_t line; uint16_t offset; };        // a memory address: a line + an offset in it
struct CoefDef { uint8_t index; int16_t value; };         // a fixed coefficient
enum SharedCoef { IN_GAIN, FB, DAMP, DAMP1, WET, DRY, P1, P2, SHARED_COEFS };
const int RING_WORDS = 65536;
const int MIXS_N = 9;                                    // MIXS 0: the audio; 1..8: the LFO side's signals
// chorus: 41 steps, 2 addresses, 1101 words of delay lines
const LineDef CHORUS_LINES[] = { {1100, FIXED_LINE} };
const AddrDef CHORUS_ADDRS[] = { {0, 0}, {0, 4} };
const CoefDef CHORUS_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 1638}, {12, 0} };
// flanger: 18 steps, 2 addresses, 1101 words of delay lines
const LineDef FLANGER_LINES[] = { {1100, FIXED_LINE} };
const AddrDef FLANGER_ADDRS[] = { {0, 2}, {0, 0} };
const CoefDef FLANGER_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 0} };
// phaser: 33 steps, 0 addresses, 0 words of delay lines
const LineDef PHASER_LINES[] = { {0, FIXED_LINE} };
const AddrDef PHASER_ADDRS[] = { {0, 0} };
const CoefDef PHASER_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 0} };
// tremolo: 6 steps, 0 addresses, 0 words of delay lines
const LineDef TREMOLO_LINES[] = { {0, FIXED_LINE} };
const AddrDef TREMOLO_ADDRS[] = { {0, 0} };
const CoefDef TREMOLO_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 0} };
// harmonic: 15 steps, 0 addresses, 0 words of delay lines
const LineDef HARMONIC_LINES[] = { {0, FIXED_LINE} };
const AddrDef HARMONIC_ADDRS[] = { {0, 0} };
const CoefDef HARMONIC_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 0} };
// rotary: 41 steps, 4 addresses, 2202 words of delay lines
const LineDef ROTARY_LINES[] = { {1100, FIXED_LINE}, {1100, FIXED_LINE} };
const AddrDef ROTARY_ADDRS[] = { {0, 0}, {1, 0}, {0, 2}, {1, 2} };
const CoefDef ROTARY_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 0} };
// detune: 62 steps, 2 addresses, 1101 words of delay lines
const LineDef DETUNE_LINES[] = { {1100, FIXED_LINE} };
const AddrDef DETUNE_ADDRS[] = { {0, 0}, {0, 2} };
const CoefDef DETUNE_CONSTS[] = { {8, 4095}, {9, -4096}, {10, 2048}, {11, 2048}, {12, 0} };

struct ScspDsp;
typedef void (*ProgramFn)(ScspDsp& d, const int32_t* mx);   // one pass of a compiled program
enum ProgramKind { K_CHORUS, K_FLANGER, K_VIBRATO, K_PHASER, K_TREMOLO, K_HARMONIC, K_RING, K_ROTARY, K_DETUNE };
struct ProgramDef {
  ProgramFn run;
  const LineDef* lines; int line_count;
  const AddrDef* addrs; int addr_count;
  const CoefDef* consts; int const_count;
  uint8_t kind;           // how the LFO side drives it (MIXS 1..8 and the coefficients)
};
#define N(a) (int)(sizeof(a) / sizeof(a[0]))
#define PROG(P, F, kd) {F, P##_LINES, N(P##_LINES), P##_ADDRS, N(P##_ADDRS), P##_CONSTS, N(P##_CONSTS), kd}
extern const ProgramDef PROGRAMS[9];
const int PROGRAM_COUNT = 9, WAVE_COUNT = 7;

// 0 / 11 Clean-up
struct CleanUp {
  Butter2 hp, lp;
  void Init() { hp.Init(true, CLEAN_HP_HZ, s_sr); lp.Init(false, CLEAN_LP_HZ, s_sr); }
  float Process(float x) { return lp.Process(hp.Process(x)); }
};

// 0a / 11a Boost: a fixed gain (PRE_BOOST_DB / POST_BOOST_DB)
struct FixedBoost {
  float g = 1.0f;
  void Init(float db) { g = DbToGain(db); }
  float Process(float x) const { return x * g; }
};

// 0c Soft gate: a downward expander on the input. Turns hiss down gently when you're not playing,
// never a hard mute; it sits before the chip, so reverb tails ring out untouched.
struct SoftGate {
  float env = 0.0f, gain = 1.0f, target = 1.0f, env_att = 0.02f, env_rel = 0.001f, open_c = 0.02f, close_c = 0.0001f;
  void Init() {
    env_att = CoefFromMs(1.0f, s_sr);
    env_rel = CoefFromMs(GATE_DETECT_MS, s_sr);
    open_c = CoefFromMs(GATE_OPEN_MS, s_sr);
    close_c = CoefFromMs(GATE_CLOSE_MS, s_sr);
  }
  void Update() {                                            // once per block: level -> gain target
    const float under = GATE_THRESHOLD_DB - 20.0f * log10f(env + 1e-9f);
    const float cut_db = under > 0.0f ? fminf(GATE_RANGE_DB, under * (GATE_RATIO - 1.0f)) : 0.0f;
    target = DbToGain(-cut_db);
  }
  float Process(float x) {
    const float ax = fabsf(x);
    env += (ax > env ? env_att : env_rel) * (ax - env);      // average-level detector
    gain += (target > gain ? open_c : close_c) * (target - gain);   // fast open, gentle close
    return x * gain;
  }
};

// 1 Drive
struct Drive {
  float g = 1.0f, coef = 0.002f;
  void Init() { coef = CoefFromMs(MIX_GLIDE_MS, s_sr); }
  float Process(float x, float target) { vpd::Fonepole(g, target, coef); return x * g; }
};

// 2 Low cut into the chip: 24 dB/oct
struct LowCut {
  Butter2 hp1, hp2;
  void Init() { hp1.Init(true, CHIP_LOW_CUT_HZ, s_sr); hp2.Init(true, CHIP_LOW_CUT_HZ, s_sr); }
  float Process(float x) { return hp2.Process(hp1.Process(x)); }
};

// 3 To Saturn: soft clip under the chip's hard clip, then float -> a 16-bit voice (20-bit MIXS)
struct ToSaturn {
  int32_t Process(float x) {
    float v = floorf(KneeClip(x, SEND_KNEE, SEND_CEILING) * 32768.0f);
    v = v < -32768.0f ? -32768.0f : (v > 32767.0f ? 32767.0f : v);
    return (int32_t)v * 16;
  }
};

// 4 SCSP DSP: the chip's state. Each program is compiled to a function (generated by dsp/gen_mod.py)
// the chip's state. Each program is compiled to a function (generated by dsp/gen.py from
//   dsp/*.scsp) that does one pass of its steps per sample, with Mednafen's SS_SCSP_RunDSPStep() semantics
//   (ADRS/FRC/YSEL: MAME). Compiled, a step costs about 1/8 of a step decoded at run time; the output is the same,
//   sample for sample.
struct ScspDsp {
  int16_t coef[64];
  uint16_t madrs[32];
  uint32_t line_base[16], line_len[16];     // where Layout() put each line (the echo time moves reads on them)
  int32_t temp[128], mems[32], efreg[2];
  uint32_t sft;
  int32_t inputs, read_value, mdec, frc, adrs, yreg;
  int8_t pending;                           // 0 none, 1 read, 2 write
  uint16_t pending_addr, pending_value;
  bool nofl = false;                        // linear 16-bit sample RAM (LO-FI) instead of the float format
  uint16_t nofl_mask = 0xFFFF;

  static int32_t Sx(int bits, uint32_t v) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }
  static uint16_t ToFloat(int32_t in) {     // 24 bits -> ring format (4-bit exponent, 11-bit mantissa)
    const uint32_t invsl8 = (uint32_t)in << 8;
    const uint32_t sign_xor = (uint32_t)((int32_t)invsl8 >> 31);
    const uint32_t e = (uint32_t)__builtin_clz(((invsl8 ^ sign_xor) << 1) | (1u << 19));
    const uint32_t sh = e - (e == 12 ? 1 : 0);
    const uint32_t r = (uint32_t)((int32_t)invsl8 >> (19 - sh));
    return (uint16_t)(((r & 0x87FFu) | (e << 11)) & 0xFFFFu);
  }
  static int32_t FromFloat(uint16_t in) {   // ring format -> 24 bits
    const uint32_t sign_xor = (uint32_t)((int32_t)((uint32_t)(in & 0x8000u) << 16) >> 1);
    const uint32_t e = (in >> 11) & 0xFu;
    uint32_t r = in & 0x7FFu;
    if (e < 12) r |= 0x800u;
    r = (r << 19) ^ sign_xor;
    return (int32_t)r >> (8 + (e < 11 ? e : 11));
  }

  void Load(const ProgramDef& p) {          // what the Saturn's SH-2 did: coefficients, clear the RAM
    for (int i = 0; i < 64; i++) coef[i] = 0;
    for (int i = 0; i < p.const_count; i++) coef[p.consts[i].index] = p.consts[i].value;
    ClearRam();
  }
  void ClearRam() {
    for (int i = 0; i < RING_WORDS; i++) ram[i] = nofl ? 0 : 0x6000;   // 0 (0x0000 is +0.5 in the float format)
    for (int i = 0; i < 128; i++) temp[i] = 0;
    for (int i = 0; i < 32; i++) mems[i] = 0;
    efreg[0] = efreg[1] = 0;
    sft = 0; inputs = read_value = 0; mdec = 0; frc = adrs = yreg = 0; pending = 0; pending_addr = pending_value = 0;
  }
  // Lay the delay lines out in the ring: each class of line scaled by its own factor
  void Layout(const ProgramDef& p, float size_scale, float time_scale, float fixed_scale) {
    uint32_t base[16], len[16], next = 0;
    float other = 0.0f, timed = 0.0f;         // the lines must fit the ring: long echo times give way first
    for (int l = 0; l < p.line_count; l++) {
      if (p.lines[l].cls == TIME_LINE) timed += p.lines[l].length + 1.0f;
      else other += (p.lines[l].length + 1.0f) * (p.lines[l].cls == SIZE_LINE ? size_scale : fixed_scale);
    }
    const float room = (float)RING_WORDS - 64.0f - other;
    if (timed > 0.0f && timed * time_scale > room) time_scale = room / timed;
    for (int l = 0; l < p.line_count; l++) {
      const float k = p.lines[l].cls == SIZE_LINE ? size_scale : (p.lines[l].cls == TIME_LINE ? time_scale : fixed_scale);
      base[l] = next;
      len[l] = (uint32_t)lrintf(p.lines[l].length * k);
      next += len[l] + 1;
    }
    for (int l = 0; l < p.line_count && l < 16; l++) { line_base[l] = base[l]; line_len[l] = len[l]; }
    for (int a = 0; a < p.addr_count && a < 32; a++) {
      const AddrDef& d = p.addrs[a];
      const uint32_t off = (uint32_t)lrintf((float)d.offset * (float)len[d.line] / (float)p.lines[d.line].length);
      madrs[a] = (uint16_t)((base[d.line] + off) & (RING_WORDS - 1));
    }
  }

  uint16_t *ram = nullptr;                 // the sound RAM ring buffer (SDRAM, one per engine)
};


// ---- The compiled programs (generated by dsp/gen_mod.py: do not edit by hand) ------
struct Compiled {   // (a struct, so the Arduino IDE does not write prototypes for these)
static void RunChorus(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: x=t10 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 3: mwt=ch
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 4: ira=mixs1 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 5: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 6: (keep)
  // 7: mrd=ch+4>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 8: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: mrd=ch+4>1 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 10: ira=mems0 x=in y=one
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 11: ira=mems0 x=in y=frc b=acc neg
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[1] = read_value;
  // 12: ira=mems1 x=in y=frc b=acc neg
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 13: twt=t12
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  // 14: ira=mixs2 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[2]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 15: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 16: (keep)
  // 17: mrd=ch+4>2 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 18: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 19: mrd=ch+4>3 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[2] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 20: ira=mems2 x=in y=one
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 21: ira=mems2 x=in y=frc b=acc neg
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[3] = read_value;
  // 22: ira=mems3 x=in y=frc b=acc neg
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 23: twt=t14
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  // 24: ira=mixs3 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[3]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 25: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 26: (keep)
  // 27: mrd=ch+4>4 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 28: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 29: mrd=ch+4>5 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[4] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 30: ira=mems4 x=in y=one
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 31: ira=mems4 x=in y=frc b=acc neg
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[5] = read_value;
  // 32: ira=mems5 x=in y=frc b=acc neg
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 33: twt=t16
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  // 34: x=t12 y=vgain
  sft = (uint32_t)((int32_t)(((int64_t)(1638) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 35: x=t14 y=vgain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(1638) * (tp[(14 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 36: x=t16 y=p1 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (tp[(16 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 37: x=t10 y=dry b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[5]) * (tp[(10 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 38: twt=t18
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(18 + md) & 0x7F] = so;
  // 39: x=t18 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(18 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 40: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunFlanger(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: ira=mixs1 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 3: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 4: (keep)
  // 5: mrd=fl+2>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[0] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 6: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 7: mrd=fl+2>1 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[0] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 8: ira=mems0 x=in y=one
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: ira=mems0 x=in y=frc b=acc neg
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[1] = read_value;
  // 10: ira=mems1 x=in y=frc b=acc neg
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 11: twt=t12 x=t10 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  // 12: x=t12 y=fb b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(12 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 13: mwt=fl x=t12 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 14: x=t10 y=dry b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[5]) * (tp[(10 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 15: twt=t14
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  // 16: x=t14 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(14 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 17: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunPhaser(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs1 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 2: twt=t10 x=t28' y=fb b=acc
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(29 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 3: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  // 4: x=t22' y=mone
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(23 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 5: x=t20 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(20 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 6: twt=t40
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(40 + md) & 0x7F] = so;
  // 7: x=t40 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(40 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 8: x=t20' y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(21 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 9: twt=t22
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  // 10: x=t24' y=mone
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(25 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 11: x=t22 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(22 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 12: twt=t40
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(40 + md) & 0x7F] = so;
  // 13: x=t40 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(40 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 14: x=t22' y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(23 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 15: twt=t24
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(24 + md) & 0x7F] = so;
  // 16: x=t26' y=mone
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(27 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 17: x=t24 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(24 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 18: twt=t40
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(40 + md) & 0x7F] = so;
  // 19: x=t40 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(40 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 20: x=t24' y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(25 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 21: twt=t26
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(26 + md) & 0x7F] = so;
  // 22: x=t28' y=mone
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(29 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 23: x=t26 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(26 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 24: twt=t40
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(40 + md) & 0x7F] = so;
  // 25: x=t40 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(40 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 26: x=t26' y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(27 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 27: twt=t28
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(28 + md) & 0x7F] = so;
  // 28: x=t28 y=half
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(28 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 29: x=t10 y=dry b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[5]) * (tp[(10 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 30: twt=t30
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(30 + md) & 0x7F] = so;
  // 31: x=t30 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(30 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 32: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunTremolo(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10 ira=mixs1 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(10 + md) & 0x7F] = so;
  // 2: x=t10 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 3: twt=t12
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  // 4: x=t12 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 5: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunHarmonic(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: x=t10 y=damp1
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 3: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 4: twt=t0
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  // 5: x=t10 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 6: x=t0 y=mone b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(0 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 7: twt=t12 ira=mixs1 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(12 + md) & 0x7F] = so;
  // 8: x=t0 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(0 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 9: twt=t14 ira=mixs2 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[2]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(14 + md) & 0x7F] = so;
  // 10: x=t12 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 11: x=t14 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(14 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 12: twt=t16
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  // 13: x=t16 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(16 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 14: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunRotary(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: x=t10 y=damp1
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 3: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 4: twt=t0
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  // 5: x=t10 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 6: x=t0 y=mone b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(0 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 7: twt=t12
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  // 8: x=t12 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 9: mwt=hr x=t0 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(0 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 10: (keep)
  ram[pa] = pv;
  // 11: mwt=dr
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 12: ira=mixs1 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 13: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 14: (keep)
  // 15: mrd=hr+2>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[2] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 16: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 17: mrd=hr+2>1 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[2] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 18: ira=mems0 x=in y=one
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 19: ira=mems0 x=in y=frc b=acc neg
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[1] = read_value;
  // 20: ira=mems1 x=in y=frc b=acc neg
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 21: twt=t14 ira=mixs2 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[2]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(14 + md) & 0x7F] = so;
  // 22: x=t14 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(14 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 23: twt=t16
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  // 24: ira=mixs3 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[3]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 25: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 26: (keep)
  // 27: mrd=dr+2>2 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[3] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 28: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 29: mrd=dr+2>3 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[2] = read_value;
  pa = ((uint32_t)d.madrs[3] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 30: ira=mems2 x=in y=one
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 31: ira=mems2 x=in y=frc b=acc neg
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[3] = read_value;
  // 32: ira=mems3 x=in y=frc b=acc neg
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 33: twt=t18 ira=mixs4 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[4]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(18 + md) & 0x7F] = so;
  // 34: x=t18 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(18 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 35: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  // 36: x=t16 y=p1
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (tp[(16 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 37: x=t20 y=p2 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(20 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 38: twt=t22
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  // 39: x=t22 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(22 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 40: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunDetune(ScspDsp& d, const int32_t* mx) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, yreg = d.yreg, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)yreg; (void)co; (void)mx; (void)ms;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mx[0]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10 x=t30' y=fb b=acc
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(31 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: (keep)
  // 3: mwt=dt
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 4: ira=mixs1 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[1]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 5: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 6: (keep)
  // 7: mrd=dt+2>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 8: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: mrd=dt+2>1 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 10: ira=mems0 x=in y=one
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 11: ira=mems0 x=in y=frc b=acc neg
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[1] = read_value;
  // 12: ira=mems1 x=in y=frc b=acc neg
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 13: twt=t12 ira=mixs3 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[3]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(12 + md) & 0x7F] = so;
  // 14: x=t12 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 15: twt=t52
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(52 + md) & 0x7F] = so;
  // 16: ira=mixs2 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[2]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 17: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 18: (keep)
  // 19: mrd=dt+2>2 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 20: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 21: mrd=dt+2>3 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[2] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 22: ira=mems2 x=in y=one
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 23: ira=mems2 x=in y=frc b=acc neg
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[3] = read_value;
  // 24: ira=mems3 x=in y=frc b=acc neg
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 25: twt=t14 ira=mixs4 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[4]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(14 + md) & 0x7F] = so;
  // 26: x=t14 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(14 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 27: twt=t54
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(54 + md) & 0x7F] = so;
  // 28: ira=mixs5 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[5]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 29: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 30: (keep)
  // 31: mrd=dt+2>4 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 32: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 33: mrd=dt+2>5 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[4] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 34: ira=mems4 x=in y=one
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 35: ira=mems4 x=in y=frc b=acc neg
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[5] = read_value;
  // 36: ira=mems5 x=in y=frc b=acc neg
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 37: twt=t16 ira=mixs7 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[7]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(16 + md) & 0x7F] = so;
  // 38: x=t16 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(16 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 39: twt=t56
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(56 + md) & 0x7F] = so;
  // 40: ira=mixs6 x=in y=half
  inputs = ScspDsp::Sx(20, (uint32_t)mx[6]) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 41: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 42: (keep)
  // 43: mrd=dt+2>6 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 44: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 45: mrd=dt+2>7 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[6] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 46: ira=mems6 x=in y=one
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 47: ira=mems6 x=in y=frc b=acc neg
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[7] = read_value;
  // 48: ira=mems7 x=in y=frc b=acc neg
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 49: twt=t18 ira=mixs8 yrl
  inputs = ScspDsp::Sx(20, (uint32_t)mx[8]) * 16;
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  yreg = inputs;
  tp[(18 + md) & 0x7F] = so;
  // 50: x=t18 y=yreg
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, ((uint32_t)yreg >> 11) & 0x1FFFu)) * (tp[(18 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 51: twt=t58
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(58 + md) & 0x7F] = so;
  // 52: x=t52 y=vgain
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(52 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 53: x=t54 y=vgain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(54 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 54: x=t56 y=vgain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(56 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 55: x=t58 y=vgain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(58 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 56: twt=t30
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(30 + md) & 0x7F] = so;
  // 57: x=t30 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(30 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 58: x=t10 y=dry b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[5]) * (tp[(10 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 59: twt=t32
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(32 + md) & 0x7F] = so;
  // 60: x=t32 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(32 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 61: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs; d.yreg = yreg;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}
};

const ProgramDef PROGRAMS[9] = {
  PROG(CHORUS, Compiled::RunChorus, K_CHORUS),
  PROG(FLANGER, Compiled::RunFlanger, K_FLANGER),
  PROG(FLANGER, Compiled::RunFlanger, K_VIBRATO),        // VIBRATO: FLANGER's program, no dry, swept both ways
  PROG(PHASER, Compiled::RunPhaser, K_PHASER),
  PROG(TREMOLO, Compiled::RunTremolo, K_TREMOLO),
  PROG(HARMONIC, Compiled::RunHarmonic, K_HARMONIC),
  PROG(TREMOLO, Compiled::RunTremolo, K_RING),           // RING MOD: TREMOLO's program, a carrier for its gain
  PROG(ROTARY, Compiled::RunRotary, K_ROTARY),
  PROG(DETUNE, Compiled::RunDetune, K_DETUNE),
};

// LFO: 7 shapes from one phase; square / ramp / step edges rounded (EDGE_MS); unipolar 0..1.
// A new shape glides in from where the old one was (WAVE_GLIDE_MS): no jump, no click.
struct Lfo {
  float phase = 0.0f, smooth = 0.5f, vsmooth[3] = {0.5f, 0.5f, 0.5f}, edge = 0.01f, rnd_a = 0.5f, rnd_b = 0.5f;
  float glide = 1.0f, glide_step = 0.001f, hold[4] = {0.5f, 0.5f, 0.5f, 0.0f}, last[4] = {0.5f, 0.5f, 0.5f, 0.0f};
  int shape = -1;
  uint32_t seed = 22222u;
  bool wrapped = false;
  float Rand() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) * (1.0f / 16777216.0f); }
  void Init(float rate) { edge = CoefFromMs(EDGE_MS, rate); glide_step = 1.0f / (WAVE_GLIDE_MS * 0.001f * rate); }
  static float Shape(int w, float ph, float a, float b) {   // raw shape at a phase (0..1)
    switch (w) {
      case 0: return 0.5f - 0.5f * cosf(2.0f * vpd::kPi * ph);              // sine (starts at 0)
      case 1: return ph < 0.5f ? 2.0f * ph : 2.0f - 2.0f * ph;           // triangle
      case 2: return ph < 0.5f ? 1.0f : 0.0f;                            // square
      case 3: return ph;                                                 // ramp up
      case 4: return 1.0f - ph;                                          // ramp down
      case 5: return a;                                                  // random steps (a new value each cycle)
      default: { const float s = 0.5f - 0.5f * cosf(vpd::kPi * ph); return a + (b - a) * s; }   // random drift
    }
  }
  static bool Hard(int w) { return w >= 2 && w <= 5; }       // the shapes with edges: rounded
  float Glide(int k, float v) {             // during a shape change: from the held value to the new shape
    if (glide < 1.0f) { const float g = glide * glide * (3.0f - 2.0f * glide); v = hold[k] + (v - hold[k]) * g; }
    last[k] = v;
    return v;
  }
  float Process(float hz, float rate, int w) {              // once per DSP sample
    if (w != shape) {
      if (shape >= 0) { for (int k = 0; k < 4; k++) hold[k] = last[k]; glide = 0.0f; }
      shape = w;
    }
    if (glide < 1.0f) glide = fminf(1.0f, glide + glide_step);
    phase += hz / rate;
    wrapped = phase >= 1.0f;
    if (wrapped) { phase -= floorf(phase); rnd_a = rnd_b; rnd_b = Rand(); }
    const float raw = Shape(w, phase, w == 5 ? rnd_b : rnd_a, rnd_b);
    if (Hard(w)) vpd::Fonepole(smooth, raw, edge); else smooth = raw;
    return Glide(0, smooth);
  }
  float Voice(int k, float offset) {                         // the same shape at another phase (chorus voices 1, 2)
    float ph = phase + offset; ph -= floorf(ph);
    const float raw = Shape(shape, ph, shape == 5 ? rnd_b : rnd_a, rnd_b);
    if (shape >= 2) vpd::Fonepole(vsmooth[k], raw, edge); else vsmooth[k] = raw;   // (random drift too: its values change at the main wrap)
    return Glide(k, vsmooth[k]);
  }
};

// 5 From Saturn: EFREG 0 (16-bit) -> float
struct FromSaturn { float Process(const int32_t* ef) { return (float)ef[0] * (1.0f / 32768.0f); } };

// 6 DC remover
struct DcRemover {
  float dc = 0.0f, coef = 0.001f;
  void Init() { coef = 2.0f * vpd::kPi * DC_TRACK_HZ / s_sr; }
  float Process(float x) { vpd::Fonepole(dc, x, coef); return x - dc; }
};

// 7 Tail gate
struct TailGate {
  float env = 0.0f, g = 1.0f, ea = 0.1f, ecoef = 0.001f, gcoef = 0.001f;
  void Init() { ea = CoefFromMs(0.5f, s_sr); ecoef = CoefFromMs(50.0f, s_sr);
                gcoef = CoefFromMs(30.0f, s_sr); }
  float Process(float x, bool lofi, float level) {
    const float p = x * x;
    vpd::Fonepole(env, p, p > env ? ea : ecoef);                   // rises at once, falls slowly
    const float step = (lofi ? (float)(1 << (16 - LOFI_RAM_BITS)) : 1.0f) / 32768.0f * level;   // one output step
    const float r = sqrtf(env), h = TAIL_GATE_STEPS * step, l = h / TAIL_GATE_RANGE;
    const float target = r >= h ? 1.0f : (r <= l ? 0.0f : (r - l) / (h - l));
    if (target > g) g = target;                               // opens at once: no attack is ever lost
    else vpd::Fonepole(g, target, gcoef);                          // closes gently
    if (target == 0.0f && g < 0.0001f) g = 0.0f;              // shut: exact silence, not the chip's last ticks
    return x * g;
  }
};

// 8 daisysp::Tone: a 12 dB/oct low-pass on the wet that glides with KNOB_5
struct ToneFilter {
  Butter2 lp; float hz = 20000.0f, coef = 0.01f;
  void Init(float block_rate) { lp.Init(false, hz, s_sr); coef = CoefFromMs(TONE_GLIDE_MS, block_rate); }
  void SetTarget(float target) {                            // once per block
    vpd::Fonepole(hz, target, coef);
    lp.SetCoefs(false, fminf(hz, 0.45f * s_sr), s_sr);
  }
  float Process(float x) { return lp.Process(x); }
};

// 9 Gate (LO-FI changes)
struct Gate {
  float g = 0.0f, out_step = 0.001f, in_step = 0.001f;
  bool closing = false;
  void Init() { out_step = 1.0f / (GATE_OUT_MS * 0.001f * s_sr); in_step = 1.0f / (GATE_IN_MS * 0.001f * s_sr); }
  void Close() { closing = true; }
  bool Closed() const { return closing && g <= 0.0f; }
  void Open() { closing = false; }
  float Process(float x) {
    g = closing ? fmaxf(0.0f, g - out_step) : fminf(1.0f, g + in_step);
    return x * g;
  }
};

// 10 Mix
struct Mix {
  float m = 0.3f, coef = 0.002f;
  void Init() { coef = CoefFromMs(MIX_GLIDE_MS, s_sr); }
  float Process(float dry, float wet, float target) {
    vpd::Fonepole(m, target, coef);
    return (1.0f - m) * dry + m * wet;          // a straight crossfade: wet and dry are alike here
  }
};

// 12 DRIVE boost + limiter (the 16-bit wall)
struct Boost {
  float g = 1.0f, coef = 0.002f, peak = 0.0f, lim = 1.0f, att = 0.1f, rel = 0.0001f;
  int hold = 0, hold_samples = 960;
  void Init() { coef = CoefFromMs(MIX_GLIDE_MS, s_sr);
                att = CoefFromMs(LIMIT_ATTACK_MS, s_sr); rel = CoefFromMs(LIMIT_RELEASE_MS, s_sr);
                hold_samples = (int)(LIMIT_HOLD_MS * 0.001f * s_sr); }
  float Process(float x, float target) {
    vpd::Fonepole(g, target, coef);
    x *= g;
    const float a = fabsf(x);
    if (a >= peak) { peak = a; hold = hold_samples; }       // the peak: held, then released slowly
    else if (hold > 0) hold--;
    else vpd::Fonepole(peak, a, rel);
    const float want = peak > LIMIT_THRESHOLD ? LIMIT_THRESHOLD / peak : 1.0f;
    vpd::Fonepole(lim, want, want < lim ? att : rel);             // the gain itself moves smoothly
    return KneeClip(x * lim, LIMIT_KNEE, LIMIT_CEILING);
  }
};

CleanUp in_clean, out_clean;
FixedBoost pre_boost, post_boost;
SoftGate soft_gate;
Drive drive;
LowCut low_cut;
ToSaturn to_saturn;
FromSaturn from_saturn;
DcRemover dc_remover;
TailGate tail_gate;
ToneFilter tone_filter;
Gate gate;
Mix mix;
Boost boost;
Lfo lfo;
daisysp::Oscillator carrier;                         // RING MOD's carrier (band-limited shapes)
daisysp::Oscillator wobble;                          // RING MOD's carrier wobble
int carrier_shape = -1;                              // the shape the carrier is set to (-1 = none yet)
void SetCarrierShape(int w);
// (Re)start the RING MOD oscillators at a DSP rate. Oscillator::Init puts them back to a sine at half
// amplitude and 100 Hz, so their settings are applied again here: the sketch did this only once in
// setup(), and its LO-FI restart left the carrier a sine and the wobble at 100 Hz until Wave changed.
void InitOscillators(float fs) {
  carrier.Init(fs);
  carrier.SetAmp(1.0f);
  wobble.Init(fs);
  wobble.SetWaveform(daisysp::Oscillator::WAVE_SIN);
  wobble.SetAmp(1.0f);
  wobble.SetFreq(RING_WOBBLE_HZ);
  const int w = carrier_shape;
  carrier_shape = -1;
  if (w >= 0) SetCarrierShape(w);
}
daisysp::Tone lofi_lp;

// =============================================================================
// CONTROLS: params -> targets (computed in the control step)
// =============================================================================
int16_t coef_target[SHARED_COEFS];
float drive_target = 1.0f, boost_target = 1.0f, wet_comp_target = 1.0f, tone_target = 20000.0f, mix_target = 0.5f;
float rate_hz = 1.0f, depth = 0.5f, feedback = 0.0f, fs_g = 48000.0f;
bool lofi_wanted = false, dynamic_on = false, rotary = false;
float led_pos = 1.0f; // the left LED: where the modulation is (0..1); steady for the ring mod
int program = START_PROGRAM, wave = START_WAVE;
int targets_for = -1;
bool running_lofi = false;
float DspRate(bool lofi) { return lofi ? s_sr * 0.5f : s_sr; }

float DrivePush(float k)   { return fmaxf(0.0f, (k - DRIVE_CLEAN_UNTIL) / (1.0f - DRIVE_CLEAN_UNTIL)); }
float DriveDb(float k)     { return DRIVE_PRE_MAX_DB * DrivePush(k); }
float InGain(float k)      { return IN_GAIN_MIN + (IN_GAIN_MAX - IN_GAIN_MIN) * DrivePush(k); }
float RateHz(float k)      { return RATE_MIN_HZ * powf(RATE_MAX_HZ / RATE_MIN_HZ, k); }
float ToneHz(float k)      { return TONE_MIN_HZ * powf(TONE_MAX_HZ / TONE_MIN_HZ, k); }

void UpdateTargets() {      // control step: params -> coefficients and targets
  program = ParBin(SaturnModModule::PROGRAM);
  wave = ParBin(SaturnModModule::WAVE);
  if (program < 0) program = 0;
  if (program >= PROGRAM_COUNT) program = PROGRAM_COUNT - 1;
  if (wave < 0) wave = 0;
  if (wave >= WAVE_COUNT) wave = WAVE_COUNT - 1;
  const ProgramDef& p = PROGRAMS[program];
  const float k_rate = Knob(SaturnModModule::RATE), k_fb = Knob(SaturnModModule::FEEDBACK);
  const float k_drive = Knob(SaturnModModule::DRIVE), k_tone = Knob(SaturnModModule::TONE);
  rate_hz = RateHz(k_rate);
  depth = Knob(SaturnModModule::DEPTH);
  feedback = k_fb;
  float fb = 0.0f, dry = 0.0f, damp = 0.0f, p1 = 0.0f, p2 = 0.0f;
  switch (p.kind) {
    case K_CHORUS:   dry = 0.5f; p1 = 0.4f * k_fb; break;
    case K_FLANGER:  fb = FLANGER_FB_MAX * k_fb; dry = 0.99976f; break;
    case K_VIBRATO:  fb = VIBRATO_FB_MAX * k_fb; break;
    case K_PHASER:   fb = PHASER_FB_MAX * k_fb; dry = 0.5f; break;
    case K_HARMONIC: damp = expf(-2.0f * vpd::kPi * HARM_LOW_HZ * powf(HARM_HIGH_HZ / HARM_LOW_HZ, k_fb) / DspRate(lofi_wanted)); break;
    case K_ROTARY:   damp = expf(-2.0f * vpd::kPi * ROTARY_XOVER_HZ / DspRate(lofi_wanted));
                     p1 = fminf(1.0f, 2.0f * (1.0f - k_fb)) * 0.7f; p2 = fminf(1.0f, 2.0f * k_fb) * 0.7f; break;
    case K_DETUNE:   fb = DETUNE_FB_MAX * k_fb; dry = 0.0f; break;
    default: break;
  }
  coef_target[IN_GAIN] = ToCoef(InGain(k_drive));
  coef_target[FB] = ToCoef(fb);
  coef_target[DAMP] = ToCoef(damp);
  coef_target[DAMP1] = ToCoef(1.0f - damp);
  coef_target[WET] = ToCoef(0.99976f);
  coef_target[DRY] = ToCoef(dry);
  coef_target[P1] = ToCoef(p1);
  coef_target[P2] = ToCoef(p2);
  drive_target = vpd::DbToGain(DriveDb(k_drive));
  boost_target = vpd::DbToGain(DRIVE_POST_MAX_DB * k_drive);
  wet_comp_target = powf(IN_GAIN_MIN / InGain(k_drive) / drive_target, DRIVE_WET_COMP);
  tone_target = ToneHz(k_tone);
  mix_target = Knob(SaturnModModule::MIX);
  lofi_wanted = ParBool(SaturnModModule::LOFI);
  dynamic_on = ParBool(SaturnModModule::DYNAMIC);
  targets_for = program;
}

// =============================================================================
// THE LFO SIDE: per program, the signals the chip reads on MIXS 1..8
// =============================================================================
const float OFF_SCALE = 512.0f;             // MIXS = offset (samples) x 512: ADRS = MIXS >> 9, FRC = the rest
int32_t Off(float samples, float max_samples) { return (int32_t)lrintf(fminf(fmaxf(samples, 0.0f), max_samples) * OFF_SCALE); }
int32_t Gain(float g) { return (int32_t)lrintf(fminf(fmaxf(g, -1.0f), 0.999998f) * 524287.0f); }

struct ModState {           // the per-engine part of the LFO side (DETUNE's ramps, ROTARY's rotors)
  float carrier_lp = 0.0f, det_ph[2] = {0.0f, 0.5f}, horn_ph = 0.0f, drum_ph = 0.0f;
};

// u: the LFO (0..1, after DYNAMIC), d: depth (0..1), hz: the rate, fs: the DSP's rate, max: the line's room
struct LfoSide {   // (a struct, so the Arduino IDE does not write a prototype before ModState exists)
static void Fill(int kind, ModState& m, int32_t* mx, float u, float d, float hz, float fs, float max_off) {
  const float ms = 0.001f * fs;
  switch (kind) {
    case K_CHORUS:
      for (int v = 0; v < 3; v++) {
        const float uv = v == 0 ? u : lfo.Voice(v, v / 3.0f);
        mx[1 + v] = Off((CHORUS_CENTER_MS + CHORUS_DEPTH_MS * d * (uv - 0.5f) * 2.0f) * ms, max_off);
      }
      break;
    case K_FLANGER: mx[1] = Off((FLANGER_MIN_MS + FLANGER_DEPTH_MS * d * u) * ms, max_off); break;
    case K_VIBRATO: mx[1] = Off((VIBRATO_CENTER_MS + VIBRATO_DEPTH_MS * d * (u - 0.5f) * 2.0f) * ms, max_off); break;
    case K_PHASER: {
      const float f = PHASER_LOW_HZ * powf(2.0f, PHASER_OCTAVES * d * u);
      const float w = tanf(vpd::kPi * fminf(f, 0.45f * fs) / fs);
      mx[1] = Gain((1.0f - w) / (1.0f + w));                 // the all-passes' coefficient
      break;
    }
    case K_TREMOLO: {
      const float c = TREM_CHOP_MAX * feedback + 1.0f;       // FEEDBACK: chop (towards a square)
      const float uc = fminf(1.0f, fmaxf(0.0f, 0.5f + (u - 0.5f) * c));
      mx[1] = Gain(1.0f - d * uc);
      break;
    }
    case K_HARMONIC: mx[1] = Gain(1.0f - d * u); mx[2] = Gain(1.0f - d * (1.0f - u)); break;
    case K_RING: {
      const float wob = powf(2.0f, RING_WOBBLE_OCT * feedback * wobble.Process());
      carrier.SetFreq(fminf(hz * wob, 0.45f * fs));
      vpd::Fonepole(m.carrier_lp, wave < 5 ? carrier.Process() : 2.0f * u - 1.0f,   // shapes 1..5: band-limited carrier,
               fminf(0.9f, 2.0f * vpd::kPi * RING_EDGE_X * hz * wob / fs));  // its edges rounded a little
      const float c = lfo.Glide(3, m.carrier_lp);                          // a new shape glides in
      mx[1] = Gain((1.0f - d) + d * c);
      break;
    }
    case K_ROTARY: {
      m.horn_ph += hz / fs; m.horn_ph -= floorf(m.horn_ph);
      m.drum_ph += hz * ROTARY_DRUM_RATIO / fs; m.drum_ph -= floorf(m.drum_ph);
      const float hs = sinf(2.0f * vpd::kPi * m.horn_ph), hc = cosf(2.0f * vpd::kPi * m.horn_ph);
      const float ds = sinf(2.0f * vpd::kPi * m.drum_ph), dc = cosf(2.0f * vpd::kPi * m.drum_ph);
      mx[1] = Off((1.0f + d * hs) * ROTARY_HORN_MS_DOPPLER * ms, max_off);
      mx[2] = Gain(1.0f - d * ROTARY_HORN_AM * (0.5f + 0.5f * hc));
      mx[3] = Off((1.0f + d * ds) * ROTARY_DRUM_MS_DOPPLER * ms, max_off);
      mx[4] = Gain(1.0f - d * ROTARY_DRUM_AM * (0.5f + 0.5f * dc));
      break;
    }
    case K_DETUNE: {
      const float window = DETUNE_WINDOW_MS * ms;
      const float cents = DETUNE_CENTS * d * (1.0f + DETUNE_WOBBLE * (2.0f * u - 1.0f));
      for (int v = 0; v < 2; v++) {                          // v 0: up, v 1: down
        const float ratio = powf(2.0f, (v == 0 ? cents : -cents) / 1200.0f);
        m.det_ph[v] += fabsf(1.0f - ratio) / window; m.det_ph[v] -= floorf(m.det_ph[v]);
        for (int t = 0; t < 2; t++) {
          float ph = m.det_ph[v] + 0.5f * t; ph -= floorf(ph);
          const float delay = (v == 0 ? 1.0f - ph : ph) * window + 2.0f;   // up: the delay shrinks
          mx[1 + v * 4 + t] = Off(delay, max_off);
          mx[3 + v * 4 + t] = Gain(sinf(vpd::kPi * ph));         // each tap silent at its jump
        }
      }
      break;
    }
    default: break;
  }
}
};

// Two copies of the chip: a program change starts in the idle one and crossfades in
struct Engine {
  ScspDsp dsp; ModState mod; int prog = -1; float max_off = 1000.0f; int id = 0;
  void Start(int prog_index, bool lofi) {
    const ProgramDef& p = PROGRAMS[prog_index];
    dsp.ram = s_scspRam[id];
    dsp.nofl = lofi;
    dsp.nofl_mask = (uint16_t)(0xFFFFu << (16 - LOFI_RAM_BITS));
    dsp.Load(p);                             // also clears the ring
    for (int c = 0; c < SHARED_COEFS; c++) dsp.coef[c] = coef_target[c];
    const float rate_scale = DspRate(lofi) / 44100.0f;
    dsp.Layout(p, rate_scale, rate_scale, rate_scale);
    max_off = fminf(1020.0f, (float)dsp.line_len[0] - 4.0f);    // the reads' room on the line (<= 1023)
    mod = ModState();
    prog = prog_index;
  }
};
Engine eng[2];
int act = 0, old_eng = -1;
float xf = 1.0f, xf_step = 0.0001f;

// a program change: crossfade to a fresh engine; a LO-FI change: gate, then restart (the rate changes)
void ApplyChanges() {       // callback, once per block
  if (old_eng >= 0) return;
  if (targets_for != program) return;
  Engine& e = eng[act];
  if (running_lofi != lofi_wanted) {
    gate.Close();
    if (!gate.Closed()) return;
    running_lofi = lofi_wanted;
    e.Start(program, running_lofi);
    lfo.Init(DspRate(running_lofi));
    InitOscillators(DspRate(running_lofi));
    gate.Open();
    return;
  }
  gate.Open();
  if (e.prog == program) return;
  old_eng = act; act = 1 - act; xf = 0.0f;
  eng[act].Start(program, running_lofi);
}

void SetCarrierShape(int w) {               // RING MOD: shapes 1..5 band-limited
  if (w == carrier_shape) return;
  carrier_shape = w;
  const uint8_t shapes[5] = {daisysp::Oscillator::WAVE_SIN, daisysp::Oscillator::WAVE_POLYBLEP_TRI, daisysp::Oscillator::WAVE_POLYBLEP_SQUARE,
                             daisysp::Oscillator::WAVE_POLYBLEP_SAW, daisysp::Oscillator::WAVE_POLYBLEP_SAW};
  if (w < 5) { carrier.SetWaveform(shapes[w]); carrier.SetAmp(w == 4 ? -1.0f : 1.0f); }
}

// =============================================================================
// AUDIO
// =============================================================================
float held_wet = 0.0f, lofi_acc = 0.0f, wet_comp = 1.0f, wet_coef = 0.001f;
float dyn_env = 0.0f, dyn_att = 0.01f, dyn_rel = 0.0001f;
bool lofi_phase = false;
int coef_step = 1;


} // namespace

static const char *s_programNames[9] = {"Chorus", "Flanger", "Vibrato", "Phaser", "Tremolo", "Harmonic", "Ring Mod", "Rotary", "Detune"};
static const char *s_waveNames[7] = {"Sine", "Triangle", "Square", "Ramp Up", "Ramp Dn", "Rnd Steps", "Rnd Drift"};

static const auto s_metaData = [] {
    std::array<ParameterMetaData, SaturnModModule::PARAM_COUNT> params{};

    params[SaturnModModule::RATE] = {
        name : "Rate",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 0,
        midiCCMapping : 30,
        unit : " Hz",
        decimals : 2,
        displayFn : [](float v) { return ParamDisplay::Exp(v, RATE_MIN_HZ, RATE_MAX_HZ); }};
    params[SaturnModModule::DEPTH] = {
        name : "Depth",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 1,
        midiCCMapping : 31,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnModModule::FEEDBACK] = {
        name : "Feedback",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 2,
        midiCCMapping : 32,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnModModule::DRIVE] = {
        name : "Drive",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 3,
        midiCCMapping : 33,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnModModule::TONE] = {
        name : "Tone",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 4,
        midiCCMapping : 34,
        unit : " Hz",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Exp(v, TONE_MIN_HZ, TONE_MAX_HZ); }};
    params[SaturnModModule::MIX] = {
        name : "Mix",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 5,
        midiCCMapping : 35,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnModModule::PROGRAM] = {
        name : "Program",
        valueType : ParameterValueType::Binned,
        valueBinCount : 9,
        valueBinNames : s_programNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 36};
    params[SaturnModModule::LOFI] = {
        name : "LoFi",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 37};
    params[SaturnModModule::WAVE] = {
        name : "Wave",
        valueType : ParameterValueType::Binned,
        valueBinCount : 7,
        valueBinNames : s_waveNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 38};
    params[SaturnModModule::DYNAMIC] = {
        name : "Dynamic",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 39};

    return params;
}();

SaturnModModule::SaturnModModule() : BaseEffectModule() {
    s_self = this;
    m_name = "Saturn Mod";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

SaturnModModule::~SaturnModModule() {
}

void SaturnModModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    s_sr = sample_rate;
    in_clean.Init();
    out_clean.Init();
    pre_boost.Init(PRE_BOOST_DB);
    post_boost.Init(POST_BOOST_DB);
    soft_gate.Init();
    drive.Init();
    low_cut.Init();
    dc_remover.Init();
    tail_gate.Init();
    tone_filter.Init(sample_rate / (float)kCtrlStep);
    gate.Init();
    mix.Init();
    boost.Init();
    lofi_lp.Init(sample_rate);
    lofi_lp.SetFreq(LOFI_LOWPASS_HZ);
    wet_coef = vpd::CoefFromMs(MIX_GLIDE_MS, sample_rate);
    coef_step = (int)ceilf(4096.0f * (float)kCtrlStep / (COEF_GLIDE_MS * 0.001f * sample_rate));
    xf_step = 1.0f / (XFADE_MS * 0.001f * sample_rate);
    dyn_att = vpd::CoefFromMs(DYN_ATTACK_MS, sample_rate);
    dyn_rel = vpd::CoefFromMs(DYN_RELEASE_MS, sample_rate);
    lofi_wanted = ParBool(LOFI);
    running_lofi = lofi_wanted;
    fs_g = DspRate(running_lofi);
    lfo.Init(fs_g);
    InitOscillators(fs_g);
    eng[0].id = 0;
    eng[1].id = 1;
    UpdateTargets();
    eng[0].Start(program, running_lofi);
    act = 0;
    old_eng = -1;
    xf = 1.0f;
    m_ctrl = 0;
    ControlStep();
}

// Once per kCtrlStep samples: params -> targets, program/LO-FI changes, the coefficient glide, the
// tone target, the gate update, the carrier shape. Keyed on a sample counter, not on the call, so
// the block and per-sample paths stay identical.
void SaturnModModule::ControlStep() {
    UpdateTargets();
    ApplyChanges();
    ScspDsp &dsp = eng[act].dsp;
    for (int c = 0; c < SHARED_COEFS; c++) { // glide each coefficient toward its target
        const int d = coef_target[c] - dsp.coef[c];
        dsp.coef[c] = (int16_t)(dsp.coef[c] + (d > coef_step ? coef_step : (d < -coef_step ? -coef_step : d)));
    }
    tone_filter.SetTarget(tone_target);
    soft_gate.Update();
    SetCarrierShape(wave);
    fs_g = DspRate(running_lofi);
    rotary = PROGRAMS[eng[act].prog].kind == K_ROTARY;
}

void SaturnModModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;

        const float raw = 0.5f * (inL[i] + inR[i]); // mono: average the two input channels
        const float dry = soft_gate.Process(in_clean.Process(pre_boost.Process(raw))); // 0a, 0b, 0c
        float send = drive.Process(dry, drive_target); // 1
        send = low_cut.Process(send); // 2
        send *= gate.g;
        const float a = fabsf(dry); // DYNAMIC: how hard you play
        vpd::Fonepole(dyn_env, a, a > dyn_env ? dyn_att : dyn_rel);
        Engine &e = eng[act];
        const ProgramDef &p = PROGRAMS[e.prog];
        const float level = PROGRAM_LEVEL[e.prog];
        if (!running_lofi || (lofi_phase = !lofi_phase)) { // LO-FI: the DSP runs every other sample
            const float s = running_lofi ? 0.5f * (send + lofi_acc) : send;
            const float dyn = dynamic_on ? fminf(1.0f, dyn_env / DYN_FULL_LEVEL) : 1.0f;
            const float d = depth * (dynamic_on ? DYN_MIN_DEPTH + (1.0f - DYN_MIN_DEPTH) * dyn : 1.0f);
            const float k_rate = Knob(RATE);
            const float hz = (p.kind == K_RING ? RING_MIN_HZ * powf(RING_MAX_HZ / RING_MIN_HZ, k_rate)
                              : (rotary ? ROTARY_SLOW_MIN_HZ + (ROTARY_SLOW_MAX_HZ - ROTARY_SLOW_MIN_HZ) * k_rate
                              : rate_hz)) *
                             (dynamic_on ? 1.0f + DYN_RATE * dyn : 1.0f);
            const float u = lfo.Process(p.kind == K_RING || rotary ? rate_hz : hz, fs_g, wave);
            led_pos = p.kind == K_RING ? 1.0f : (rotary ? 0.5f + 0.5f * sinf(vpd::kTwoPi * e.mod.horn_ph) : u);
            int32_t mx[MIXS_N] = {0};
            const int32_t m0 = to_saturn.Process(s); // 3
            mx[0] = m0;
            LfoSide::Fill(p.kind, e.mod, mx, u, d, hz, fs_g, e.max_off);
            if (old_eng >= 0) { // 9: the new engine's input fades in quickly
                const float in_x = fminf(1.0f, xf * 4.0f);
                mx[0] = (int32_t)((float)m0 * in_x * in_x * (3.0f - 2.0f * in_x));
            }
            p.run(e.dsp, mx); // 4
            held_wet = from_saturn.Process(e.dsp.efreg) * level; // 5
            if (old_eng >= 0) {
                Engine &o = eng[old_eng];
                const ProgramDef &q = PROGRAMS[o.prog];
                int32_t mo[MIXS_N] = {0};
                mo[0] = m0;
                LfoSide::Fill(q.kind, o.mod, mo, u, d, hz, fs_g, o.max_off);
                q.run(o.dsp, mo);
                const float ang = xf * (0.5f * vpd::kPi);
                held_wet = held_wet * sinf(ang) + from_saturn.Process(o.dsp.efreg) * PROGRAM_LEVEL[o.prog] * cosf(ang);
            }
        } else
            lofi_acc = send;
        if (old_eng >= 0 && (xf += xf_step) >= 1.0f) {
            xf = 1.0f;
            old_eng = -1;
        }
        vpd::Fonepole(wet_comp, wet_comp_target, wet_coef);
        float wet = (running_lofi ? lofi_lp.Process(held_wet) : held_wet) * wet_comp;
        wet = dc_remover.Process(wet); // 6
        wet = tail_gate.Process(wet, running_lofi, level); // 7
        wet = tone_filter.Process(wet); // 8
        wet = gate.Process(wet); // (LO-FI change fade)
        float y = mix.Process(dry, wet, mix_target); // 10
        y = out_clean.Process(post_boost.Process(y)); // 11a, 11b
        y = boost.Process(y, boost_target); // 12
        outL[i] = y;
        outR[i] = y;
    }
}

void SaturnModModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void SaturnModModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void SaturnModModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void SaturnModModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

// Switching the effect on restarts the chip's program (both rings and all DSP state are cleared by
// Engine::Start). Not while the tail is still ringing out (Trails).
void SaturnModModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) {
        const float sr = GetSampleRate();
        s_sr = sr;
        // fresh state, not only fresh coefficients: the structs' Init() set coefficients only (the sketch
        // ran it once in setup()), so envelopes, DC trackers, the limiter and the LFO carried over
        in_clean = CleanUp{};
        out_clean = CleanUp{};
        pre_boost = FixedBoost{};
        post_boost = FixedBoost{};
        soft_gate = SoftGate{};
        drive = Drive{};
        low_cut = LowCut{};
        to_saturn = ToSaturn{};
        dc_remover = DcRemover{};
        tail_gate = TailGate{};
        tone_filter = ToneFilter{};
        gate = Gate{};
        mix = Mix{};
        boost = Boost{};
        lfo = Lfo{};
        in_clean.Init();
        out_clean.Init();
        pre_boost.Init(PRE_BOOST_DB);
        post_boost.Init(POST_BOOST_DB);
        soft_gate.Init();
        drive.Init();
        low_cut.Init();
        dc_remover.Init();
        tail_gate.Init();
        tone_filter.Init(sr / (float)kCtrlStep);
        gate.Init();
        gate.g = 1.0f;
        gate.closing = false;
        mix.Init();
        mix.m = Knob(MIX);
        boost.Init();
        lofi_lp.Init(sr);
        lofi_lp.SetFreq(LOFI_LOWPASS_HZ);
        wet_coef = vpd::CoefFromMs(MIX_GLIDE_MS, sr);
        coef_step = (int)ceilf(4096.0f * (float)kCtrlStep / (COEF_GLIDE_MS * 0.001f * sr));
        xf_step = 1.0f / (XFADE_MS * 0.001f * sr);
        dyn_att = vpd::CoefFromMs(DYN_ATTACK_MS, sr);
        dyn_rel = vpd::CoefFromMs(DYN_RELEASE_MS, sr);
        lofi_wanted = ParBool(LOFI);
        running_lofi = lofi_wanted;
        fs_g = DspRate(running_lofi);
        lfo.Init(fs_g);
        InitOscillators(fs_g);
        held_wet = lofi_acc = 0.0f;
        wet_comp = 1.0f;
        dyn_env = 0.0f;
        lofi_phase = false;
        UpdateTargets();
        eng[0].Start(program, running_lofi); // clears engine 0's ring and state
        eng[1].Start(program, running_lofi); // ...and engine 1's
        act = 0;
        old_eng = -1;
        xf = 1.0f;
        m_ctrl = 0;
    }
}

void SaturnModModule::SetTempo(uint32_t bpm) { // one LFO cycle (rotary: one horn turn) per beat
    const float hz = (float)bpm / 60.0f;
    switch (PROGRAMS[program].kind) {
    case K_RING: return; // Rate is the carrier pitch there, not a tempo
    case K_ROTARY:
        SetParameterAsMagnitude(RATE, vpd::Clamp((hz - ROTARY_SLOW_MIN_HZ) / (ROTARY_SLOW_MAX_HZ - ROTARY_SLOW_MIN_HZ), 0.0f, 1.0f));
        return;
    default: SetParameterAsMagnitude(RATE, vpd::RateParamFromHz(hz, RATE_MIN_HZ, RATE_MAX_HZ)); return;
    }
}

float SaturnModModule::GetBrightnessForLED(int led_id) const {
    const float value = BaseEffectModule::GetBrightnessForLED(led_id);
    return led_id == 1 ? vpd::SweepLed(value, led_pos) : value; // the left LED follows the LFO
}
