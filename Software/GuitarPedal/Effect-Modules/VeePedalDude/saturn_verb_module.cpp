// Saturn Verb: port of SaturnVerb by VeePedalDude (https://github.com/VeePedalDude/CompletedFX,
// MIT) to the bkshepherd effect-module framework. Reverbs and echoes on a Sega Saturn sound-chip
// (SCSP) DSP emulator: eight compiled DSP microprograms (generated from dsp/*.scsp, kept verbatim
// below) run one step per sample on the emulated chip; two engine copies crossfade on a program or
// size change. The sketch's Terrarium knob/switch reads are replaced by the module's parameters,
// its footswitch logic by the alternate-footswitch hooks (Freeze while the left footswitch is held), and
// the pedal framework takes care of bypass. Control updates run every kCtrlStep samples keyed on a
// sample counter, so the block and per-sample paths stay identical. The two sound RAM rings
// (2 x 64 K words) live in SDRAM; single-instance only.
#include "saturn_verb_module.h"
#include "vpd_common.h"
#include "daisysp.h"
#include <array>
#include <cmath>
#include <cstring>

using namespace bkshepherd;

static SaturnVerbModule *s_self = nullptr;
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
const int   START_PROGRAM    = 0;        // 0 ROOM 1 HALL 2 PLATE 3 ECHO 4 MULTI-TAP 5 SWELL 6 CHORUS-VERB 7 ECHO-VERB
//                              ROOM   HALL   PLATE  ECHO   M-TAP  SWELL  CH-VERB EC-VERB
const float PROGRAM_LEVEL[8] = {1.0f, 5.78f, 1.0f,  3.4f,  4.0f,  3.2f,  1.97f,  3.03f};  // x wet level (matched to the dry). Safe 0.1..12
const float PROGRAM_GUARD[8] = {0.12f, 0.2f, 1.0f,  0.2f,  0.2f,  0.2f,  1.0f,   0.2f};  // 0..1 of the chip's output: above this the send
                                         //   turns down, so a long DECAY's resonances can't build up into the
                                         //   chip's hard clip. Safe 0.1..1 (1 = off)
const float GUARD_ATTACK_MS  = 40.0f;    // ms. Slow enough to follow the level, not each cycle. Safe 20..200
const float GUARD_RELEASE_MS = 300.0f;   // ms. Safe 50..2000
const float PROGRAM_IN_TRIM[8] = {1.0f, 0.32f, 0.55f, 0.5f, 0.5f, 0.7f, 0.55f, 0.5f};  // x the send inside the chip: headroom. Safe 0.1..1
const float PROGRAM_DAMP[8]  = {0.25f, 0.3f, 0.2f, 0.35f, 0.35f, 0.3f, 0.2f, 0.3f};    // 0..1 high cut in the loops. Safe 0..0.6

// --- SWELL / CHORUS-VERB / ECHO-VERB ----------------------------------------------
const float SWELL_MIN_MS     = 80.0f;    // ms the swell takes at KNOB_5 = 0. Safe 20..500
const float SWELL_MAX_MS     = 1500.0f;  // ms at full knob. Safe 300..4000
const float SWELL_ONSET      = 2.0f;     // x: a note counts as new when the fast level jumps this far over the slow.
                                         //   Safe 1.3..4 (lower = re-swells on smaller accents)
const float CHORUS_RATE_HZ   = 0.6f;     // Hz of CHORUS-VERB's two chorus voices (fixed: MOD still moves the tail). Safe 0.1..3
const float ECHOVERB_FB      = 0.75f;    // x: ECHO-VERB's echo feedback at full DECAY (the reverb gets DECAY's time). Safe 0.2..0.95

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

// --- 0b / 11b Clean-up (input) and DAC smoothing (output) ------------------------------
const float CLEAN_HP_HZ      = 20.0f;    // Hz. Subsonic cut (rumble, DC, a stray low runaway); in + out: -3 dB at 25 Hz. Safe 10..60
const float CLEAN_LP_HZ      = 20000.0f; // Hz. Ultrasonic cut (codec hash, aliasing); in + out: flat to 16 kHz. Safe 10000..21000

// --- 1 Drive (KNOB_4) ------------------------------------------------------------
const float DRIVE_CLEAN_UNTIL = 0.5f;    // 0..1 of the knob: below this DRIVE is a clean boost only (the post
                                         //   boost); the chip is pushed into saturation only above it. Safe 0..0.8
const float DRIVE_PRE_MAX_DB = 24.0f;    // dB more into the chip at full knob. Safe 6..36
const float IN_GAIN_MIN      = 0.25f;    // program input gain at knob 0 (jo_engine: 0.25). Safe 0.1..0.5
const float IN_GAIN_MAX      = 0.6f;     // at full knob: the loops saturate inside the chip (0.9 = grittier, more
                                         //   clicky on low notes). Safe 0.3..0.99
const float DRIVE_POST_MAX_DB = 9.0f;    // dB of boost on the whole output at full knob. Safe 0..18
const float DRIVE_WET_COMP   = 0.7f;     // 0..1 how much of the drive is taken back off the wet (1 = DRIVE
                                         //   changes the colour, not the loudness; 0 = louder and louder)

// --- 2 Pre-delay (KNOB_5, reverb programs) ------------------------------------
const float PREDELAY_MAX_MS  = 200.0f;   // ms at full knob. Safe 50..300
const float PREDELAY_GLIDE_MS = 80.0f;   // ms. How fast the pre-delay follows the knob. Safe 20..300

// --- 3 Feedback loop (SWITCH_4) ----------------------------------------------
const float PACK_MIN         = 0.15f;    // x linear fed back at SIZE 0. Safe 0..0.5
const float PACK_MAX         = 0.7f;     // x linear fed back at full SIZE. Safe 0.3..0.9
const float PACK_FADE_MS     = 30.0f;    // ms in/out when SWITCH_4 flips. Safe 5..200
const float PACK_LOW_CUT_HZ  = 150.0f;   // Hz. The loop loses its lows each pass: no boom build-up. Safe 60..400
const float PACK_HIGH_CUT_HZ = 6000.0f;  // Hz. And its highest highs: no fizz build-up. Safe 2000..16000
const float PACK_CEILING_DB  = -20.0f;   // dBFS RMS of the wet: above it the loop turns itself down. Safe -30..-10
const float PACK_IDLE_DB     = -45.0f;   // dBFS input level under which you count as not playing. Safe -60..-30
const float PACK_TAIL_MS     = 2500.0f;  // ms. Once you stop playing the loop fades out over this, so a wash
                                         //   always dies away and never sustains itself. Safe 500..10000

// --- 4 Low cut into the chip --------------------------------------------------
const float CHIP_LOW_CUT_HZ  = 80.0f;    // Hz, 24 dB/oct. Lows below this stay dry: DRIVE can't square them off and
                                         //   they don't pile up in the loops. Safe 20..200

// --- 4b Soft clip into the chip (DRIVE pushes into it) --------------------------
const float SEND_KNEE        = 0.5f;     // 0..1 of the chip's full scale where the soft clip starts. Safe 0.3..0.9
const float SEND_CEILING     = 0.9f;     // 0..1 the most the chip's input sees (below its hard clip). Safe SEND_KNEE..0.99

// --- 5 SCSP DSP: decay, size, echo time, mod ----------------------------------
const float DECAY_MIN_MS     = 300.0f;   // ms RT60 at knob 0 (reverbs). Safe 100..1000
const float DECAY_MAX_MS     = 10000.0f; // ms RT60 at full knob. Safe 2000..10000
const float ECHO_FB_MAX      = 0.92f;    // 0..1 echo feedback at full DECAY. Keep < 0.98
const float SIZE_SCALE_MIN         = 0.35f;    // x the program's delay lines at knob 0. Safe 0.25..1
const float SIZE_SCALE_MAX         = 1.8f;     // x at full knob. Safe 1..2.2
const float ECHO_MIN_MS      = 60.0f;    // ms echo time at KNOB_5 = 0 (ECHO; MULTI-TAP: the last tap). Safe 20..200
const float ECHO_MAX_MS      = 1200.0f;  // ms at full knob. Safe 300..1300
const float RELAYOUT_SETTLE_MS = 120.0f; // ms SIZE must rest before the lines are re-laid out (echo time never needs it)
const float ECHO_GLIDE_MS    = 120.0f;   // ms. The echo time glides to KNOB_5 like tape (its pitch bends on the way).
                                         //   Safe 20..1000
const float ECHO_MAX_SLEW    = 0.5f;     // samples per sample: the fastest the read moves (0.5 = at most about an
                                         //   octave of bend while the time changes). Safe 0.05..0.9
const float COEF_GLIDE_MS    = 300.0f;   // ms for a chip coefficient to go from 0 to 1 (no steps in the level
                                         //   when DECAY, DRIVE, MOD or freeze change the loop). Safe 10..200
const float MOD_DEPTH_MAX    = 16.0f;    // samples (at 44.1 kHz) of wobble at full KNOB_6. Safe 1..16
const float MOD_RATE_MIN_HZ  = 0.15f;    // Hz at the start of KNOB_6. Safe 0.05..1
const float MOD_RATE_MAX_HZ  = 2.5f;     // Hz at full knob. Safe 0.5..6
const float ER_LEVEL         = 0.5f;     // 0..1 early reflections (ROOM). Safe 0..1
const float ER_TAP[4]        = {0.45f, 0.40f, 0.30f, 0.28f};    // jo_engine's tap levels. Safe 0..0.5 each

// --- Freeze / infinite (FOOTSWITCH_2, FOOTSWITCH_1 + 2) -----------------------
const float HOLD_FEEDBACK    = 0.99976f; // the chip's largest coefficient: ~12 min RT60. Keep <= 0.99976
const float HOLD_DAMP        = 0.03f;    // 0..1 loop high cut while freeze / infinite hold (the program's own
                                         //   damping would darken and fade the held tail). Safe 0..0.2
const float INFINITE_SEND    = 0.5f;     // x linear input while infinite (it piles up). Safe 0.1..1
const float INFINITE_LEVEL_DB = -18.0f;  // dBFS RMS of the wet that infinite settles at: above it the hold
                                         //   feedback eases off, so you can keep playing into it forever. Safe -30..-8
const float INFINITE_PULL    = 0.04f;    // how far the feedback eases off at 6 dB over the level (0.04 = the
                                         //   tail sheds ~6 dB in a few seconds). Safe 0.01..0.1
const float FREEZE_FADE_MS   = 25.0f;    // ms the input fades out/in around a freeze. Safe 5..100

// --- 4 / 5 LO-FI (SWITCH_2) -----------------------------------------------------
const int   LOFI_RAM_BITS    = 12;       // bits kept in the linear sample RAM (the chip's NOFL mode is 16). Safe 8..16
const float LOFI_EXTRA_DAMP  = 0.15f;    // 0..1 added to the loop high cut. Safe 0..0.3
const float LOFI_LOWPASS_HZ  = 9000.0f;  // Hz on the wet, after the half-rate DSP. Safe 4000..11000
const float TAIL_GATE_STEPS  = 4.0f;     // steps of the chip's output (16-bit; LO-FI: its 12-bit RAM) under which a tail
                                         //   fades out instead of ticking or crackling down through the last few.
                                         //   Scaled by each program's level. Safe 2..64
const float TAIL_GATE_RANGE  = 2.5f;     // x: it is fully shut at TAIL_GATE_STEPS / this. Safe 2..8

// --- 7 DC remover ----------------------------------------------------------------
const float DC_TRACK_HZ      = 10.0f;    // Hz. Safe 2..20

// --- 8 Duck (SWITCH_3) -------------------------------------------------------------
const float DUCK_DEPTH       = 0.85f;    // 0..1 how far the wet drops while you play (0.85 = -16 dB). Safe 0.3..0.95
const float DUCK_FULL_LEVEL  = 0.15f;    // input level (0..1) that ducks fully. Safe 0.02..0.5
const float DUCK_ATTACK_MS   = 5.0f;     // ms. Safe 1..50
const float DUCK_RELEASE_MS  = 300.0f;   // ms. How slowly the reverb blooms back. Safe 50..2000

// --- 9 Program crossfade and gate ------------------------------------------------------
const float XFADE_MS         = 300.0f;   // ms. A new program or SIZE starts in a second copy of the chip and
                                         //   crossfades in while the old tail rings out: no dip. Safe 50..1500
const float GATE_OUT_MS      = 15.0f;    // ms fade out before a LO-FI change (the chip's rate changes). Safe 5..50
const float GATE_IN_MS       = 40.0f;    // ms fade in after. Safe 5..200

// --- 10 Mix / 11 Boost + limiter ----------------------------------------------------
const float MIX_GLIDE_MS     = 20.0f;    // ms. Safe 5..100
const float LIMIT_THRESHOLD  = 0.7f;     // output level the limiter holds peaks to (0.7 = -3.1 dBFS). Safe 0.4..0.9
const float LIMIT_ATTACK_MS  = 1.0f;     // ms. How fast it turns down. Safe 0.2..5
const float LIMIT_HOLD_MS    = 20.0f;    // ms a peak is held before letting go (longer than half a low E cycle,
                                         //   so the gain doesn't dip on every peak). Safe 10..50
const float LIMIT_RELEASE_MS = 150.0f;   // ms. How fast it lets go. Safe 30..1000
const float LIMIT_KNEE       = 0.85f;    // a last soft clip (only past the limiter's attack). Safe 0.7..0.95
const float LIMIT_CEILING    = 0.97f;    // the most that gets out (0.97 = -0.26 dBFS). Safe LIMIT_KNEE..1

// --- LED_2 -------------------------------------------------------------------------
const uint32_t BLINK_MS      = 160;      // ms on and off per blink of the program number
const uint32_t FLASH_MS      = 60;       // ms on and off while infinite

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
float LoopClip(float x) { return x / (1.0f + fabsf(x)); }
float KneeClip(float x, float knee, float ceiling) {   // straight below knee, then a tanh bend up to ceiling
  const float a = fabsf(x);
  if (a <= knee) return x;
  const float y = knee + (ceiling - knee) * tanhf((a - knee) / (ceiling - knee));
  return x < 0.0f ? -y : y;
}

// A 12 dB/oct Butterworth high- or low-pass (RBJ cookbook biquad). Written here, not DaisySP's, for a measured
// reason: Svf measured -17 dB at a 16 kHz cutoff and has a cubic drive term; Biquad is low-pass only with 1.5x gain.
struct Butter2 {
  float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f, z1 = 0.0f, z2 = 0.0f;
  void Init(bool highpass, float hz, float rate) {
    const float w = 2.0f * vpd::kPi * hz / rate, c = cosf(w), alpha = sinf(w) * 0.70710678f;   // Q = 1/sqrt(2)
    const float a0 = 1.0f + alpha;
    b1 = (highpass ? -(1.0f + c) : (1.0f - c)) / a0;
    b0 = b2 = (highpass ? (1.0f + c) : (1.0f - c)) * 0.5f / a0;
    a1 = -2.0f * c / a0;
    a2 = (1.0f - alpha) / a0;
    z1 = z2 = 0.0f;
  }
  float Process(float x) {             // transposed direct form II
    const float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

// ---- The programs' memory layouts (generated from dsp/*.scsp by dsp/gen.py) ----
enum LineClass { SIZE_LINE, TIME_LINE, FIXED_LINE };
struct LineDef { uint16_t length; uint8_t cls; };         // a delay line, its length at 44.1 kHz
struct AddrDef { uint8_t line; uint16_t offset; };        // a memory address: a line + an offset in it
struct CoefDef { uint8_t index; int16_t value; };         // a fixed coefficient
enum SharedCoef { IN_GAIN, DAMP, DAMP1, FBD1, FBD, FB, MODDEPTH, WET, ER1, ER2, ER3, ER4 };
const int RING_WORDS = 65536;                            // 128 KB of "sound RAM"
// room: 67 steps, 22 addresses, 8024 words of delay lines (at 44.1 kHz)
const LineDef ROOM_LINES[] = { {1014, SIZE_LINE}, {1116, SIZE_LINE}, {1188, SIZE_LINE}, {1277, SIZE_LINE}, {1356, SIZE_LINE}, {556, SIZE_LINE}, {465, SIZE_LINE}, {579, SIZE_LINE}, {464, SIZE_LINE} };
const AddrDef ROOM_ADDRS[] = { {0, 0}, {0, 353}, {1, 1116}, {2, 1188}, {3, 1277}, {1, 0}, {4, 1356}, {2, 0}, {5, 556}, {3, 0}, {4, 0}, {7, 579}, {8, 464}, {5, 0}, {6, 433}, {6, 0}, {7, 0}, {8, 0}, {0, 397}, {0, 573}, {0, 750}, {0, 1014} };
const CoefDef ROOM_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 1024}, {17, 0} };
// hall: 60 steps, 16 addresses, 7682 words of delay lines (at 44.1 kHz)
const LineDef HALL_LINES[] = { {225, SIZE_LINE}, {341, SIZE_LINE}, {1422, SIZE_LINE}, {1491, SIZE_LINE}, {1557, SIZE_LINE}, {1617, SIZE_LINE}, {556, SIZE_LINE}, {465, SIZE_LINE} };
const AddrDef HALL_ADDRS[] = { {0, 225}, {1, 341}, {0, 0}, {2, 1422}, {1, 0}, {3, 1491}, {4, 1557}, {5, 1617}, {2, 0}, {3, 0}, {4, 0}, {6, 556}, {5, 0}, {6, 0}, {7, 433}, {7, 0} };
const CoefDef HALL_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 1024}, {17, 0} };
// plate: 64 steps, 20 addresses, 9264 words of delay lines (at 44.1 kHz)
const LineDef PLATE_LINES[] = { {210, SIZE_LINE}, {159, SIZE_LINE}, {561, SIZE_LINE}, {415, SIZE_LINE}, {522, SIZE_LINE}, {3300, SIZE_LINE}, {1333, SIZE_LINE}, {2756, SIZE_LINE} };
const AddrDef PLATE_ADDRS[] = { {0, 210}, {1, 159}, {0, 0}, {2, 561}, {1, 0}, {3, 415}, {2, 0}, {7, 2756}, {3, 0}, {4, 490}, {4, 0}, {5, 0}, {5, 3300}, {5, 990}, {5, 2310}, {6, 1333}, {6, 0}, {7, 827}, {7, 1930}, {7, 0} };
const CoefDef PLATE_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 1229}, {17, 0} };
// echo: 19 steps, 2 addresses, 13231 words of delay lines (at 44.1 kHz)
const LineDef ECHO_LINES[] = { {13230, TIME_LINE} };
const AddrDef ECHO_ADDRS[] = { {0, 13206}, {0, 0} };
const CoefDef ECHO_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 0} };
// multitap: 25 steps, 4 addresses, 22051 words of delay lines (at 44.1 kHz)
const LineDef MULTITAP_LINES[] = { {22050, TIME_LINE} };
const AddrDef MULTITAP_ADDRS[] = { {0, 7350}, {0, 14700}, {0, 22026}, {0, 0} };
const CoefDef MULTITAP_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 1843}, {17, 1434}, {18, 2458}, {19, 0} };
// chorusverb: 85 steps, 19 addresses, 8847 words of delay lines (at 44.1 kHz)
const LineDef CHORUSVERB_LINES[] = { {560, FIXED_LINE}, {210, SIZE_LINE}, {159, SIZE_LINE}, {522, SIZE_LINE}, {3300, SIZE_LINE}, {1333, SIZE_LINE}, {2756, SIZE_LINE} };
const AddrDef CHORUSVERB_ADDRS[] = { {0, 0}, {0, 250}, {0, 300}, {6, 2756}, {1, 210}, {2, 159}, {1, 0}, {2, 0}, {3, 490}, {3, 0}, {4, 0}, {4, 3300}, {4, 990}, {4, 2310}, {5, 1333}, {5, 0}, {6, 827}, {6, 1930}, {6, 0} };
const CoefDef CHORUSVERB_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 492}, {17, 1434}, {18, 1229}, {19, 0} };
// echoverb: 61 steps, 14 addresses, 19171 words of delay lines (at 44.1 kHz)
const LineDef ECHOVERB_LINES[] = { {13230, TIME_LINE}, {1116, SIZE_LINE}, {1188, SIZE_LINE}, {1277, SIZE_LINE}, {1356, SIZE_LINE}, {556, SIZE_LINE}, {441, SIZE_LINE} };
const AddrDef ECHOVERB_ADDRS[] = { {0, 13206}, {0, 0}, {1, 1116}, {2, 1188}, {3, 1277}, {4, 1356}, {1, 0}, {2, 0}, {3, 0}, {5, 556}, {4, 0}, {6, 441}, {5, 0}, {6, 0} };
const CoefDef ECHOVERB_CONSTS[] = { {12, 4095}, {13, -4096}, {14, 2048}, {15, -2048}, {16, 1024}, {17, 2458}, {18, 0} };

struct ScspDsp;
typedef void (*ProgramFn)(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3);  // one pass
struct ProgramDef {
  ProgramFn run;          // the program, compiled to C (PROGRAMS: see the end of the MODULES section)
  const LineDef* lines; int line_count;
  const AddrDef* addrs; int addr_count;
  const CoefDef* consts; int const_count;
  bool stereo;            // EFREG 0 + 1 (else EFREG 0 only)
  bool echo;              // KNOB_5 = echo time (the TIME lines)
  float loop_len;         // samples at 44.1 kHz: one trip round the feedback loop (for the decay time)
  float time_basis_ms;    // echo programs: the time the TIME lines are written for
  int mod_line;           // the line whose read the LFO moves
  uint8_t kind;           // REVERB: DECAY = reverb time; ECHO: DECAY = feedback; ECHOVERB: both
  bool swell;             // KNOB_5 = swell time, the send swells in after each new note
};
enum ProgramKind { REVERB, ECHO, ECHOVERB };
#define N(a) (int)(sizeof(a) / sizeof(a[0]))
#define PROG(P, F, st, ec, ll, tb, ml, kd, sw) {F, P##_LINES, N(P##_LINES), P##_ADDRS, N(P##_ADDRS), P##_CONSTS, N(P##_CONSTS), st, ec, ll, tb, ml, kd, sw}
extern const ProgramDef PROGRAMS[8];
const int PROGRAM_COUNT = 8;

// 0 / 11 Clean-up: a 12 dB/oct subsonic high-pass and ultrasonic low-pass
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

// 1 Drive: more into the chip
struct Drive {
  float g = 1.0f, coef = 0.002f;
  void Init() { coef = CoefFromMs(MIX_GLIDE_MS, s_sr); }
  float Process(float x, float target) { vpd::Fonepole(g, target, coef); return x * g; }
};

// 2 Pre-delay (reverbs): a smoothed, interpolated delay before the chip
const size_t PREDELAY_SAMPLES = 15000;                  // 300 ms at 48 kHz (PREDELAY_MAX_MS <= 300)
daisysp::DelayLine<float, PREDELAY_SAMPLES> DSY_SDRAM_BSS predelay_line;
struct PreDelay {
  float samples = 1.0f, coef = 0.001f;
  void Init() { predelay_line.Init(); coef = CoefFromMs(PREDELAY_GLIDE_MS, s_sr); }
  float Process(float x, float target) {
    vpd::Fonepole(samples, target, coef);
    predelay_line.Write(x);
    predelay_line.SetDelay(samples);
    return predelay_line.Read();
  }
};

// 2b Swell (SWELL): after each new note the send dips and swells back in, so the reverb blooms
struct Swell {
  float fast = 0.0f, slow = 0.0f, ramp = 1.0f, g = 1.0f, fa = 0.1f, fr = 0.01f, sl = 0.0001f, gc = 0.01f, floor_ = 0.003f;
  int since = 0, gap = 3840;
  bool armed = true;
  void Init() { fa = CoefFromMs(2.0f, s_sr); fr = CoefFromMs(40.0f, s_sr);
                sl = CoefFromMs(300.0f, s_sr); gc = CoefFromMs(3.0f, s_sr);
                floor_ = DbToGain(-50.0f); gap = (int)(0.08f * s_sr); }
  float Process(float x, float dry, bool on, float samples) {
    const float p = dry * dry;                                // levels (mean square), not the waveform
    vpd::Fonepole(fast, p, p > fast ? fa : fr);
    vpd::Fonepole(slow, p, sl);
    const float ratio2 = SWELL_ONSET * SWELL_ONSET;
    if (since < gap) since++;
    if (armed && since >= gap && fast > floor_ * floor_ && fast > ratio2 * slow) {
      ramp = 0.0f; armed = false; since = 0;                  // a new note: start the swell again
    }
    if (fast < 1.5f * slow) armed = true;                     // settled: ready for the next note
    ramp = fminf(1.0f, ramp + 1.0f / fmaxf(1.0f, samples));
    vpd::Fonepole(g, on ? ramp * ramp : 1.0f, gc);                 // eased in; the dip itself takes ~3 ms
    return x * g;
  }
};

// 3 Feedback loop in: the last wet sample, soft-clipped, back into the send
struct FeedbackLoop {
  float g = 0.0f, coef = 0.001f, in_env = 0.0f, wet_ms = 0.0f, idle = 1.0f, lev = 1.0f;
  float env_coef = 0.001f, tail_coef = 0.0001f, back_coef = 0.01f, ceiling = 0.1f, idle_level = 0.005f;
  Butter2 hp, lp;
  void Init() {
    coef = CoefFromMs(PACK_FADE_MS, s_sr);
    env_coef = CoefFromMs(100.0f, s_sr); tail_coef = CoefFromMs(PACK_TAIL_MS, s_sr);
    back_coef = CoefFromMs(50.0f, s_sr);
    ceiling = DbToGain(PACK_CEILING_DB); idle_level = DbToGain(PACK_IDLE_DB);
    hp.Init(true, PACK_LOW_CUT_HZ, s_sr);
    lp.Init(false, PACK_HIGH_CUT_HZ, s_sr);
  }
  float Process(float send, float dry, float last_wet, float target) {
    vpd::Fonepole(g, target, coef);
    vpd::Fonepole(in_env, fabsf(dry), env_coef);                  // playing? if not, the loop fades away
    vpd::Fonepole(idle, in_env > idle_level ? 1.0f : 0.0f, in_env > idle_level ? back_coef : tail_coef);
    vpd::Fonepole(wet_ms, last_wet * last_wet, env_coef);         // too loud? the loop turns down
    const float r = sqrtf(wet_ms);
    vpd::Fonepole(lev, r > ceiling ? ceiling / r : 1.0f, env_coef);
    return send + g * idle * lev * lp.Process(hp.Process(LoopClip(last_wet)));
  }
};

// 4 Low cut into the chip: 24 dB/oct (two 12 dB/oct high-passes)
struct LowCut {
  Butter2 hp1, hp2;
  void Init() { hp1.Init(true, CHIP_LOW_CUT_HZ, s_sr); hp2.Init(true, CHIP_LOW_CUT_HZ, s_sr); }
  float Process(float x) { return hp2.Process(hp1.Process(x)); }
};

// 4b To Saturn: soft clip under the chip's hard clip, then float -> a 16-bit voice (20-bit MIXS)
struct ToSaturn {
  int32_t Process(float x) {
    float v = floorf(KneeClip(x, SEND_KNEE, SEND_CEILING) * 32768.0f);
    v = v < -32768.0f ? -32768.0f : (v > 32767.0f ? 32767.0f : v);
    return (int32_t)v * 16;
  }
};

// 5 SCSP DSP: the chip's state. Each program is compiled to a function (generated by dsp/gen.py from
//   dsp/*.scsp) that does one pass of its steps per sample, with Mednafen's SS_SCSP_RunDSPStep() semantics
//   (ADRS/FRC/YSEL: MAME). Compiled, a step costs about 1/8 of a step decoded at run time; the output is the same,
//   sample for sample.
struct ScspDsp {
  int16_t coef[64];
  uint16_t madrs[32];
  uint32_t line_base[16], line_len[16];     // where Layout() put each line (the echo time moves reads on them)
  int32_t temp[128], mems[32], efreg[2];
  uint32_t sft;
  int32_t inputs, read_value, mdec, frc, adrs;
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
    sft = 0; inputs = read_value = 0; mdec = 0; frc = adrs = 0; pending = 0; pending_addr = pending_value = 0;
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

// ---- The compiled programs (generated by dsp/gen.py: do not edit by hand) ------
struct Compiled {   // (a struct, so the Arduino IDE does not write prototypes for these above ScspDsp)
static void RunRoom(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10 mwt=pre
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 2: (keep)
  ram[pa] = pv;
  // 3: mrd=pre+353>4
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  // 4: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 5: mrd=c0+1116>0
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[4] = read_value;
  pa = ((uint32_t)d.madrs[2] + md) & (RING_WORDS - 1);
  // 6: ira=mems4 x=in y=one
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 7: twt=t12 mrd=c1+1188>1
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[3] + md) & (RING_WORDS - 1);
  // 8: ira=mems0 x=in y=damp1
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: x=t0' y=damp b=acc mrd=c2+1277>2
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ms[1] = read_value;
  pa = ((uint32_t)d.madrs[4] + md) & (RING_WORDS - 1);
  // 10: twt=t0 ira=mems0 x=in y=fbd1 b=t12
  inputs = ms[0];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 11: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ms[2] = read_value;
  // 12: (keep)
  // 13: mwt=c0 ira=mems1 x=in y=damp1
  inputs = ms[1];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[5] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 14: x=t2' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 15: twt=t2 ira=mems1 x=in y=fbd1 b=t12 mrd=c3+1356>3
  inputs = ms[1];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(2 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[6] + md) & (RING_WORDS - 1);
  // 16: x=t2' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 17: mwt=c1 ira=mems2 x=in y=damp1
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[3] = read_value;
  pa = ((uint32_t)d.madrs[7] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 18: x=t4' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(5 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 19: twt=t4 ira=mems2 x=in y=fbd1 b=t12 mrd=al1+556>9
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(4 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[8] + md) & (RING_WORDS - 1);
  // 20: x=t4' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(5 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 21: mwt=c2 ira=mems3 x=in y=damp1
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[9] = read_value;
  pa = ((uint32_t)d.madrs[9] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 22: x=t6' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(7 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 23: twt=t6 ira=mems3 x=in y=fbd1 b=t12
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(6 + md) & 0x7F] = so;
  // 24: x=t6' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(7 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 25: mwt=c3 ira=mems0 x=in y=comb_gain
  inputs = ms[0];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[10] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 26: ira=mems1 x=in y=comb_gain b=acc
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 27: ira=mems2 x=in y=comb_gain b=acc mrd=ar1+579>11
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[11] + md) & (RING_WORDS - 1);
  // 28: ira=mems3 x=in y=comb_gain b=acc
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 29: twt=t14 mrd=ar2+464>12
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  ms[11] = read_value;
  pa = ((uint32_t)d.madrs[12] + md) & (RING_WORDS - 1);
  // 30: ira=mems9 x=in y=ap_gain b=t14
  inputs = ms[9];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 31: mwt=al1 ira=mems9 x=in y=one b=t14 neg
  inputs = ms[9];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(14 + md) & 0x7F])) & 0x3FFFFFFu;
  ms[12] = read_value;
  pa = ((uint32_t)d.madrs[13] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 32: twt=t16
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  ram[pa] = pv;
  // 33: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 34: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 35: mrd=al2+433>13 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[14] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 36: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 37: mrd=al2+433>14 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[13] = read_value;
  pa = ((uint32_t)d.madrs[14] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 38: ira=mems13 x=in y=one
  inputs = ms[13];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 39: ira=mems13 x=in y=frc b=acc neg
  inputs = ms[13];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[14] = read_value;
  // 40: ira=mems14 x=in y=frc b=acc neg
  inputs = ms[14];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 41: twt=t24 x=t16 y=mone b=acc
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(-4096) * (tp[(16 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  tp[(24 + md) & 0x7F] = so;
  // 42: twt=t18 x=t24 y=ap_gain
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(24 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(18 + md) & 0x7F] = so;
  // 43: x=t16 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(16 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 44: (keep)
  // 45: mwt=al2
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[15] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 46: ira=mems11 x=in y=ap_gain b=t14
  inputs = ms[11];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 47: mwt=ar1 ira=mems11 x=in y=one b=t14 neg
  inputs = ms[11];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(14 + md) & 0x7F])) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[16] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 48: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  ram[pa] = pv;
  // 49: ira=mems12 x=in y=ap_gain b=t20
  inputs = ms[12];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(20 + md) & 0x7F]) & 0x3FFFFFFu;
  // 50: (keep)
  // 51: mwt=ar2 ira=mems12 x=in y=one b=t20 neg
  inputs = ms[12];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(20 + md) & 0x7F])) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[17] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 52: twt=t22
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  ram[pa] = pv;
  // 53: mrd=pre+397>5
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[18] + md) & (RING_WORDS - 1);
  // 54: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 55: mrd=pre+573>6
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[5] = read_value;
  pa = ((uint32_t)d.madrs[19] + md) & (RING_WORDS - 1);
  // 56: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 57: mrd=pre+750>7
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[6] = read_value;
  pa = ((uint32_t)d.madrs[20] + md) & (RING_WORDS - 1);
  // 58: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 59: mrd=pre+1014>8
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[7] = read_value;
  pa = ((uint32_t)d.madrs[21] + md) & (RING_WORDS - 1);
  // 60: x=t18 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(18 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 61: ira=mems5 x=in y=er1 b=acc
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(co[8]) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ms[8] = read_value;
  // 62: ira=mems7 x=in y=er3 b=acc
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(co[10]) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 63: ewt=0 shift=1 x=t22 y=wet
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(22 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  // 64: ira=mems6 x=in y=er2 b=acc
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(co[9]) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 65: ira=mems8 x=in y=er4 b=acc
  inputs = ms[8];
  sft = (uint32_t)((int32_t)(((int64_t)(co[11]) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 66: ewt=1 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[1] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunHall(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10 mrd=d1+225>0
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  // 2: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 3: mrd=d2+341>1
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  // 4: ira=mems0 x=in y=ap_gain b=t10
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(10 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 5: mwt=d1 twt=t40 ira=mems0 x=in y=one
  inputs = ms[0];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(40 + md) & 0x7F] = so;
  ms[1] = read_value;
  pa = ((uint32_t)d.madrs[2] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 6: (keep)
  ram[pa] = pv;
  // 7: x=t40 y=apneg b=acc mrd=h0+1422>2
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(40 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[3] + md) & (RING_WORDS - 1);
  // 8: twt=t12
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: ira=mems1 x=in y=ap_gain b=t12
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  ms[2] = read_value;
  // 10: (keep)
  // 11: mwt=d2 twt=t42 ira=mems1 x=in y=one
  inputs = ms[1];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(42 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[4] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 12: (keep)
  ram[pa] = pv;
  // 13: x=t42 y=apneg b=acc mrd=h1+1491>3
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(42 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[5] + md) & (RING_WORDS - 1);
  // 14: twt=t14
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 15: mrd=h2+1557>4
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[3] = read_value;
  pa = ((uint32_t)d.madrs[6] + md) & (RING_WORDS - 1);
  // 16: ira=mems2 x=in y=damp1
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 17: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ms[4] = read_value;
  // 18: (keep)
  // 19: twt=t0 ira=mems2 x=in y=fbd1 b=t14 mrd=h3+1617>5
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[7] + md) & (RING_WORDS - 1);
  // 20: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 21: mwt=h0 ira=mems3 x=in y=damp1
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[5] = read_value;
  pa = ((uint32_t)d.madrs[8] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 22: x=t2' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 23: twt=t2 ira=mems3 x=in y=fbd1 b=t14
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(2 + md) & 0x7F] = so;
  // 24: x=t2' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 25: mwt=h1 ira=mems4 x=in y=damp1
  inputs = ms[4];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[9] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 26: x=t4' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(5 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 27: twt=t4 ira=mems4 x=in y=fbd1 b=t14
  inputs = ms[4];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(4 + md) & 0x7F] = so;
  // 28: x=t4' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(5 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 29: mwt=h2 ira=mems5 x=in y=damp1
  inputs = ms[5];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[10] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 30: x=t6' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(7 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 31: twt=t6 ira=mems5 x=in y=fbd1 b=t14
  inputs = ms[5];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(6 + md) & 0x7F] = so;
  // 32: (keep)
  // 33: x=t6' y=fbd b=acc mrd=a1+556>6
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(7 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[11] + md) & (RING_WORDS - 1);
  // 34: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 35: mwt=h3 ira=mems2 x=in y=comb_gain
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[6] = read_value;
  pa = ((uint32_t)d.madrs[12] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 36: ira=mems3 x=in y=comb_gain b=acc
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 37: ira=mems4 x=in y=comb_gain b=acc
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 38: ira=mems5 x=in y=comb_gain b=acc
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 39: twt=t16
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  // 40: ira=mems6 x=in y=ap_gain b=t16
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(16 + md) & 0x7F]) & 0x3FFFFFFu;
  // 41: mwt=a1 twt=t44 ira=mems6 x=in y=one
  inputs = ms[6];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(44 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[13] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 42: x=t44 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(44 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 43: twt=t18
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(18 + md) & 0x7F] = so;
  // 44: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 45: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 46: (keep)
  // 47: mrd=ma+433>7 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[14] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 48: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 49: mrd=ma+433>8 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[7] = read_value;
  pa = ((uint32_t)d.madrs[14] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 50: ira=mems7 x=in y=one
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 51: ira=mems7 x=in y=frc b=acc neg
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[8] = read_value;
  // 52: ira=mems8 x=in y=frc b=acc neg
  inputs = ms[8];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 53: twt=t22 x=t18 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(18 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  // 54: x=t22 y=ap_gain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(22 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 55: mwt=ma twt=t46 x=t22 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(22 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(46 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[15] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 56: x=t46 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(46 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 57: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  // 58: x=t20 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(20 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 59: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunPlate(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10 mrd=i1+210>0
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  // 2: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 3: mrd=i2+159>1
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  // 4: ira=mems0 x=in y=ap_gain b=t10
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(10 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 5: mwt=i1 ira=mems0 x=in y=one b=t10 neg
  inputs = ms[0];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(10 + md) & 0x7F])) & 0x3FFFFFFu;
  ms[1] = read_value;
  pa = ((uint32_t)d.madrs[2] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 6: (keep)
  ram[pa] = pv;
  // 7: twt=t12 mrd=i3+561>2
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[3] + md) & (RING_WORDS - 1);
  // 8: ira=mems1 x=in y=ap_gain b=t12
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: mwt=i2 ira=mems1 x=in y=one b=t12 neg
  inputs = ms[1];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(12 + md) & 0x7F])) & 0x3FFFFFFu;
  ms[2] = read_value;
  pa = ((uint32_t)d.madrs[4] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 10: (keep)
  ram[pa] = pv;
  // 11: twt=t14 mrd=i4+415>3
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[5] + md) & (RING_WORDS - 1);
  // 12: ira=mems2 x=in y=ap_gain b=t14
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 13: mwt=i3 ira=mems2 x=in y=one b=t14 neg
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(14 + md) & 0x7F])) & 0x3FFFFFFu;
  ms[3] = read_value;
  pa = ((uint32_t)d.madrs[6] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 14: (keep)
  ram[pa] = pv;
  // 15: twt=t16 mrd=k2+2756>4
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[7] + md) & (RING_WORDS - 1);
  // 16: ira=mems3 x=in y=ap_gain b=t16
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(16 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 17: mwt=i4 ira=mems3 x=in y=one b=t16 neg
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(16 + md) & 0x7F])) & 0x3FFFFFFu;
  ms[4] = read_value;
  pa = ((uint32_t)d.madrs[8] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 18: twt=t18
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(18 + md) & 0x7F] = so;
  ram[pa] = pv;
  // 19: ira=mems4 x=in y=damp1
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 20: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 21: twt=t0 ira=mems4 x=in y=fbd1 b=t18
  inputs = ms[4];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(18 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  // 22: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 23: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  // 24: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 25: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 26: (keep)
  // 27: mrd=mp+490>5 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[9] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 28: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 29: mrd=mp+490>6 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[5] = read_value;
  pa = ((uint32_t)d.madrs[9] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 30: ira=mems5 x=in y=one
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 31: ira=mems5 x=in y=frc b=acc neg
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[6] = read_value;
  // 32: ira=mems6 x=in y=frc b=acc neg
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 33: twt=t24 x=t20 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(20 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(24 + md) & 0x7F] = so;
  // 34: x=t24 y=ap_gain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(24 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 35: mwt=mp twt=t34 x=t24 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(24 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(34 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[10] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 36: x=t34 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(34 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 37: twt=t22
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  // 38: x=t22 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(22 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 39: mwt=k1
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[11] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 40: (keep)
  ram[pa] = pv;
  // 41: mrd=k1+3300>7
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[12] + md) & (RING_WORDS - 1);
  // 42: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 43: mrd=k1+990>8
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[7] = read_value;
  pa = ((uint32_t)d.madrs[13] + md) & (RING_WORDS - 1);
  // 44: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 45: mrd=k1+2310>9
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[8] = read_value;
  pa = ((uint32_t)d.madrs[14] + md) & (RING_WORDS - 1);
  // 46: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 47: ira=mems7 x=in y=damp1 mrd=a2+1333>10
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[9] = read_value;
  pa = ((uint32_t)d.madrs[15] + md) & (RING_WORDS - 1);
  // 48: x=t2' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 49: twt=t2
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(2 + md) & 0x7F] = so;
  ms[10] = read_value;
  // 50: ira=mems10 x=in y=ap_gain b=t2
  inputs = ms[10];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(2 + md) & 0x7F]) & 0x3FFFFFFu;
  // 51: mwt=a2 twt=t32 ira=mems10 x=in y=one
  inputs = ms[10];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(32 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[16] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 52: x=t32 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(32 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 53: twt=t26 mrd=k2+827>11
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(26 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[17] + md) & (RING_WORDS - 1);
  // 54: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 55: x=t26 y=one mrd=k2+1930>12
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(26 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  ms[11] = read_value;
  pa = ((uint32_t)d.madrs[18] + md) & (RING_WORDS - 1);
  // 56: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 57: mwt=k2 ira=mems8 x=in y=tap_gain
  inputs = ms[8];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[12] = read_value;
  pa = ((uint32_t)d.madrs[19] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 58: ira=mems9 x=in y=tap_gain b=acc
  inputs = ms[9];
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 59: ira=mems11 x=in y=tap_gain b=acc neg
  inputs = ms[11];
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 60: ira=mems12 x=in y=tap_gain b=acc
  inputs = ms[12];
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 61: twt=t28
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(28 + md) & 0x7F] = so;
  // 62: x=t28 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(28 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 63: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunEcho(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 3: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 4: (keep)
  // 5: mrd=ec+13206>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[0] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 6: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 7: mrd=ec+13206>1 adreb nxadr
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
  // 12: x=t12 y=fbd1 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (tp[(12 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 13: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 14: (keep)
  // 15: mwt=ec x=t12 y=damp1
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 16: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 17: twt=t0 x=t12 y=wet
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  // 18: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunMultitap(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10 mrd=mt+7350>2
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[0] + md) & (RING_WORDS - 1);
  // 2: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 3: mrd=mt+14700>3
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[2] = read_value;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  // 4: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 5: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[3] = read_value;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 6: (keep)
  // 7: mrd=mt+22026>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[2] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 8: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: mrd=mt+22026>1 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[2] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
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
  // 13: twt=t12 x=t10 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  // 14: x=t12 y=fbd1 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (tp[(12 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 15: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 16: (keep)
  // 17: mwt=mt x=t12 y=damp1
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[3] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 18: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 19: twt=t0 ira=mems2 x=in y=tap1
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(1843) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  // 20: ira=mems3 x=in y=tap2 b=acc
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(1434) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 21: x=t12 y=tap3 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2458) * (tp[(12 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 22: twt=t14
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  // 23: x=t14 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(14 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 24: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunChorusverb(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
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
  // 4: ira=mixs2 x=in y=chdepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs2) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(492) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 5: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 6: (keep)
  // 7: mrd=ch+250>14 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 8: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 9: mrd=ch+250>15 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[14] = read_value;
  pa = ((uint32_t)d.madrs[1] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 10: ira=mems14 x=in y=one
  inputs = ms[14];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 11: ira=mems14 x=in y=frc b=acc neg
  inputs = ms[14];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[15] = read_value;
  // 12: ira=mems15 x=in y=frc b=acc neg
  inputs = ms[15];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 13: twt=t50
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(50 + md) & 0x7F] = so;
  // 14: ira=mixs3 x=in y=chdepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs3) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(492) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 15: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 16: (keep)
  // 17: mrd=ch+300>16 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[2] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 18: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 19: mrd=ch+300>17 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[16] = read_value;
  pa = ((uint32_t)d.madrs[2] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 20: ira=mems16 x=in y=one
  inputs = ms[16];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 21: ira=mems16 x=in y=frc b=acc neg
  inputs = ms[16];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[17] = read_value;
  // 22: ira=mems17 x=in y=frc b=acc neg
  inputs = ms[17];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 23: twt=t52
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(52 + md) & 0x7F] = so;
  // 24: x=t50 y=chmix
  sft = (uint32_t)((int32_t)(((int64_t)(1434) * (tp[(50 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 25: x=t52 y=chmix b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(1434) * (tp[(52 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 26: (keep)
  // 27: twt=t54 x=t10 y=one b=acc mrd=k2+2756>4
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  tp[(54 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[3] + md) & (RING_WORDS - 1);
  // 28: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 29: twt=t56 mrd=i1+210>0
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(56 + md) & 0x7F] = so;
  ms[4] = read_value;
  pa = ((uint32_t)d.madrs[4] + md) & (RING_WORDS - 1);
  // 30: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 31: mrd=i2+159>1
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[0] = read_value;
  pa = ((uint32_t)d.madrs[5] + md) & (RING_WORDS - 1);
  // 32: ira=mems0 x=in y=ap_gain b=t56
  inputs = ms[0];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(56 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 33: mwt=i1 ira=mems0 x=in y=one b=t56 neg
  inputs = ms[0];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(56 + md) & 0x7F])) & 0x3FFFFFFu;
  ms[1] = read_value;
  pa = ((uint32_t)d.madrs[6] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 34: twt=t12
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(12 + md) & 0x7F] = so;
  ram[pa] = pv;
  // 35: ira=mems1 x=in y=ap_gain b=t12
  inputs = ms[1];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(12 + md) & 0x7F]) & 0x3FFFFFFu;
  // 36: (keep)
  // 37: mwt=i2 ira=mems1 x=in y=one b=t12 neg
  inputs = ms[1];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12) + -(tp[(12 + md) & 0x7F])) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[7] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 38: twt=t18
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(18 + md) & 0x7F] = so;
  ram[pa] = pv;
  // 39: ira=mems4 x=in y=damp1
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 40: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 41: twt=t0 ira=mems4 x=in y=fbd1 b=t18
  inputs = ms[4];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(18 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  // 42: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 43: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  // 44: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 45: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 46: (keep)
  // 47: mrd=mp+490>5 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[8] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 48: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 49: mrd=mp+490>6 adreb nxadr
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[5] = read_value;
  pa = ((uint32_t)d.madrs[8] + md + ((uint32_t)adrs & 0xFFFu) + 1) & (RING_WORDS - 1);
  // 50: ira=mems5 x=in y=one
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 51: ira=mems5 x=in y=frc b=acc neg
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  ms[6] = read_value;
  // 52: ira=mems6 x=in y=frc b=acc neg
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(ScspDsp::Sx(13, (uint32_t)frc)) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 53: twt=t24 x=t20 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(20 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(24 + md) & 0x7F] = so;
  // 54: x=t24 y=ap_gain b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (tp[(24 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 55: mwt=mp twt=t34 x=t24 y=one
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(24 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(34 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[9] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 56: x=t34 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(34 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 57: twt=t22
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  // 58: x=t22 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(22 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 59: mwt=k1
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[10] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 60: (keep)
  ram[pa] = pv;
  // 61: mrd=k1+3300>7
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[11] + md) & (RING_WORDS - 1);
  // 62: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 63: mrd=k1+990>8
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[7] = read_value;
  pa = ((uint32_t)d.madrs[12] + md) & (RING_WORDS - 1);
  // 64: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 65: mrd=k1+2310>9
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[8] = read_value;
  pa = ((uint32_t)d.madrs[13] + md) & (RING_WORDS - 1);
  // 66: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 67: ira=mems7 x=in y=damp1 mrd=a2+1333>10
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[9] = read_value;
  pa = ((uint32_t)d.madrs[14] + md) & (RING_WORDS - 1);
  // 68: x=t2' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 69: twt=t2
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(2 + md) & 0x7F] = so;
  ms[10] = read_value;
  // 70: ira=mems10 x=in y=ap_gain b=t2
  inputs = ms[10];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(2 + md) & 0x7F]) & 0x3FFFFFFu;
  // 71: mwt=a2 twt=t32 ira=mems10 x=in y=one
  inputs = ms[10];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(32 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[15] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 72: x=t32 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(32 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 73: twt=t26 mrd=k2+827>11
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(26 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[16] + md) & (RING_WORDS - 1);
  // 74: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 75: x=t26 y=one mrd=k2+1930>12
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(26 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  ms[11] = read_value;
  pa = ((uint32_t)d.madrs[17] + md) & (RING_WORDS - 1);
  // 76: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 77: mwt=k2 ira=mems8 x=in y=tap_gain
  inputs = ms[8];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[12] = read_value;
  pa = ((uint32_t)d.madrs[18] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 78: ira=mems9 x=in y=tap_gain b=acc
  inputs = ms[9];
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 79: ira=mems11 x=in y=tap_gain b=acc neg
  inputs = ms[11];
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12) + -(ScspDsp::Sx(26, sft))) & 0x3FFFFFFu;
  // 80: ira=mems12 x=in y=tap_gain b=acc
  inputs = ms[12];
  sft = (uint32_t)((int32_t)(((int64_t)(1229) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 81: x=t54 y=one b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(54 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 82: twt=t28
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(28 + md) & 0x7F] = so;
  // 83: x=t28 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(28 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 84: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}

static void RunEchoverb(ScspDsp& d, int32_t mixs0, int32_t mixs1, int32_t mixs2, int32_t mixs3) {
  uint32_t sft = d.sft, pa = d.pending_addr;
  int32_t inputs = d.inputs, read_value = d.read_value, frc = d.frc, adrs = d.adrs, so = 0;
  uint16_t pv = d.pending_value;
  const uint32_t md = (uint32_t)d.mdec;
  const bool nofl = d.nofl;
  int32_t* tp = d.temp; int32_t* ms = d.mems; uint16_t* ram = d.ram; const int16_t* co = d.coef;
  (void)so; (void)frc; (void)adrs; (void)mixs1; (void)mixs2; (void)mixs3; (void)co;
  // 0: ira=mixs0 x=in y=in_gain
  inputs = ScspDsp::Sx(20, (uint32_t)mixs0) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[0]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  if (d.pending == 1) read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  else if (d.pending == 2) ram[pa] = pv;
  // 1: twt=t10
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(10 + md) & 0x7F] = so;
  // 2: ira=mixs1 x=in y=moddepth
  inputs = ScspDsp::Sx(20, (uint32_t)mixs1) * 16;
  sft = (uint32_t)((int32_t)(((int64_t)(co[6]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  // 3: shift=3 adrl frcl
  so = ScspDsp::Sx(24, (uint32_t)(ScspDsp::Sx(26, sft)));
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  frc = so & 0xFFF;
  adrs = (so >> 12) & 0xFFF;
  // 4: (keep)
  // 5: mrd=ec+13206>0 adreb
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[0] + md + ((uint32_t)adrs & 0xFFFu)) & (RING_WORDS - 1);
  // 6: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 7: mrd=ec+13206>1 adreb nxadr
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
  // 12: x=t12 y=er1 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[8]) * (tp[(12 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 13: x=t4' y=er2 b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[9]) * (tp[(5 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 14: (keep)
  // 15: mwt=ec x=t12 y=damp1
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[1] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 16: x=t4' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(5 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 17: twt=t4 x=t12 y=ec_send
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(2458) * (tp[(12 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  tp[(4 + md) & 0x7F] = so;
  // 18: (keep)
  // 19: x=t10 y=one b=acc mrd=c0+1116>2
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(10 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[2] + md) & (RING_WORDS - 1);
  // 20: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 21: twt=t14 mrd=c1+1188>3
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(14 + md) & 0x7F] = so;
  ms[2] = read_value;
  pa = ((uint32_t)d.madrs[3] + md) & (RING_WORDS - 1);
  // 22: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 23: mrd=c2+1277>4
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  ms[3] = read_value;
  pa = ((uint32_t)d.madrs[4] + md) & (RING_WORDS - 1);
  // 24: ira=mems2 x=in y=damp1
  inputs = ms[2];
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 25: x=t0' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ms[4] = read_value;
  // 26: (keep)
  // 27: twt=t0 ira=mems2 x=in y=fbd1 b=t14 mrd=c3+1356>5
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(0 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[5] + md) & (RING_WORDS - 1);
  // 28: x=t0' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(1 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 29: mwt=c0 ira=mems3 x=in y=damp1
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[5] = read_value;
  pa = ((uint32_t)d.madrs[6] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 30: x=t2' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 31: twt=t2 ira=mems3 x=in y=fbd1 b=t14
  inputs = ms[3];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(2 + md) & 0x7F] = so;
  // 32: x=t2' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(3 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 33: mwt=c1 ira=mems4 x=in y=damp1
  inputs = ms[4];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[7] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 34: x=t6' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(7 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 35: twt=t6 ira=mems4 x=in y=fbd1 b=t14
  inputs = ms[4];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(6 + md) & 0x7F] = so;
  // 36: x=t6' y=fbd b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(7 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 37: mwt=c2 ira=mems5 x=in y=damp1
  inputs = ms[5];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[2]) * (inputs)) >> 12)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[8] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 38: x=t8' y=damp b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(co[1]) * (tp[(9 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 39: twt=t8 ira=mems5 x=in y=fbd1 b=t14
  inputs = ms[5];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(co[3]) * (inputs)) >> 12) + tp[(14 + md) & 0x7F]) & 0x3FFFFFFu;
  tp[(8 + md) & 0x7F] = so;
  // 40: (keep)
  // 41: x=t8' y=fbd b=acc mrd=a1+556>6
  sft = (uint32_t)((int32_t)(((int64_t)(co[4]) * (tp[(9 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  pa = ((uint32_t)d.madrs[9] + md) & (RING_WORDS - 1);
  // 42: (keep)
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 43: mwt=c3 ira=mems2 x=in y=comb_gain
  inputs = ms[2];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12)) & 0x3FFFFFFu;
  ms[6] = read_value;
  pa = ((uint32_t)d.madrs[10] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 44: ira=mems3 x=in y=comb_gain b=acc
  inputs = ms[3];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 45: ira=mems4 x=in y=comb_gain b=acc
  inputs = ms[4];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 46: ira=mems5 x=in y=comb_gain b=acc
  inputs = ms[5];
  sft = (uint32_t)((int32_t)(((int64_t)(1024) * (inputs)) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 47: twt=t16 mrd=a2+441>7
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(16 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[11] + md) & (RING_WORDS - 1);
  // 48: ira=mems6 x=in y=ap_gain b=t16
  inputs = ms[6];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(16 + md) & 0x7F]) & 0x3FFFFFFu;
  read_value = nofl ? ScspDsp::Sx(16, ram[pa]) * 256 : ScspDsp::FromFloat(ram[pa]);
  // 49: mwt=a1 twt=t40 ira=mems6 x=in y=one
  inputs = ms[6];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(40 + md) & 0x7F] = so;
  ms[7] = read_value;
  pa = ((uint32_t)d.madrs[12] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 50: x=t40 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(40 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 51: twt=t18
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(18 + md) & 0x7F] = so;
  // 52: ira=mems7 x=in y=ap_gain b=t18
  inputs = ms[7];
  sft = (uint32_t)((int32_t)(((int64_t)(2048) * (inputs)) >> 12) + tp[(18 + md) & 0x7F]) & 0x3FFFFFFu;
  // 53: mwt=a2 twt=t42 ira=mems7 x=in y=one
  inputs = ms[7];
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (inputs)) >> 12)) & 0x3FFFFFFu;
  tp[(42 + md) & 0x7F] = so;
  pa = ((uint32_t)d.madrs[13] + md) & (RING_WORDS - 1);
  pv = nofl ? (uint16_t)(((uint32_t)so >> 8) & d.nofl_mask) : ScspDsp::ToFloat(so);
  // 54: x=t42 y=apneg b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(-2048) * (tp[(42 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  ram[pa] = pv;
  // 55: twt=t20
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(20 + md) & 0x7F] = so;
  // 56: x=t20 y=one
  sft = (uint32_t)((int32_t)(((int64_t)(4095) * (tp[(20 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 57: x=t12 y=ec_send b=acc
  sft = (uint32_t)((int32_t)(((int64_t)(2458) * (tp[(12 + md) & 0x7F])) >> 12) + ScspDsp::Sx(26, sft)) & 0x3FFFFFFu;
  // 58: twt=t22
  so = ScspDsp::Sx(26, sft); so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  tp[(22 + md) & 0x7F] = so;
  // 59: x=t22 y=wet
  sft = (uint32_t)((int32_t)(((int64_t)(co[7]) * (tp[(22 + md) & 0x7F])) >> 12)) & 0x3FFFFFFu;
  // 60: ewt=0 shift=1
  so = ScspDsp::Sx(26, sft) * 2; so = so < -0x800000 ? -0x800000 : (so > 0x7FFFFF ? 0x7FFFFF : so);
  sft = (uint32_t)(0) & 0x3FFFFFFu;
  d.efreg[0] = so >> 8;
  d.sft = sft; d.inputs = inputs; d.read_value = read_value; d.frc = frc; d.adrs = adrs;
  d.pending = 0; d.pending_addr = (uint16_t)pa; d.pending_value = pv;
  d.mdec = md == 0 ? RING_WORDS - 1 : (int32_t)md - 1;
}
};

const ProgramDef PROGRAMS[8] = {
  PROG(ROOM, Compiled::RunRoom, true, false, 1234.0f, 0.0f, 6, REVERB, false),      // the 4 combs: 1116..1356
  PROG(HALL, Compiled::RunHall, false, false, 1522.0f, 0.0f, 7, REVERB, false),     // the 4 combs: 1422..1617
  PROG(PLATE, Compiled::RunPlate, false, false, 7879.0f, 0.0f, 4, REVERB, false),   // the tank: 490 + 3300 + 1333 + 2756
  PROG(ECHO, Compiled::RunEcho, false, true, 0.0f, 300.0f, 0, ECHO, false),
  PROG(MULTITAP, Compiled::RunMultitap, false, true, 0.0f, 500.0f, 0, ECHO, false),
  PROG(HALL, Compiled::RunHall, false, false, 1522.0f, 0.0f, 7, REVERB, true),      // SWELL: HALL, swelled in
  PROG(CHORUSVERB, Compiled::RunChorusverb, false, false, 7879.0f, 0.0f, 3, REVERB, false),
  PROG(ECHOVERB, Compiled::RunEchoverb, false, true, 1234.0f, 300.0f, 0, ECHOVERB, false),
};

// 5a Echo time (ECHO / MULTI-TAP / ECHO-VERB): the line stays laid out at its longest; KNOB_5 moves the reads.
//    The Saturn's CPU could rewrite a read address while the DSP ran: here the whole part goes into the read's
//    address and the fraction (with MOD's wobble) into its modulated read (MIXS 1, ADRS/FRC), 1/512 sample steps.
//    The whole part moves in steps of 512 only when the fraction can take the difference: the read never jumps.
struct EchoTime {
  int write = -1, modtap = -1, plain[3] = {-1, -1, -1}, nplain = 0, line = -1;
  float frac[3] = {0, 0, 0}, d = 0.0f, d1 = 0.0f, coef = 0.001f, max_d = 1000.0f;
  int32_t coarse = 0;
  void Setup(const ProgramDef& p, const ScspDsp& dsp, float dsp_rate) {
    write = modtap = line = -1; nplain = 0;
    if (!p.echo) return;
    int maxoff = 0;
    for (int l = 0; l < p.line_count; l++) if (p.lines[l].cls == TIME_LINE) line = l;
    for (int a = 0; a < p.addr_count; a++) {
      if (p.addrs[a].line != line) continue;
      if (p.addrs[a].offset == 0) write = a;
      else if (p.addrs[a].offset > maxoff) { maxoff = p.addrs[a].offset; modtap = a; }
    }
    for (int a = 0; a < p.addr_count && nplain < 3; a++)
      if (p.addrs[a].line == line && a != write && a != modtap) { plain[nplain] = a; frac[nplain++] = (float)p.addrs[a].offset / maxoff; }
    max_d = (float)dsp.line_len[line] - 1030.0f;               // room for the fraction's window (<= 1024)
    coef = CoefFromMs(ECHO_GLIDE_MS * 0.5f, dsp_rate);         // two glides in a row: smooth speed-ups
    coarse = -1;
  }
  int32_t Process(ScspDsp& dsp, float target, float wobble) {   // once per DSP sample: returns MIXS 1
    if (modtap < 0) return 0;
    target = fminf(fmaxf(target, 1100.0f), max_d);
    if (coarse < 0) { d = d1 = target; coarse = (int32_t)d - 512; }   // a fresh layout: start right there
    vpd::Fonepole(d1, target, coef);
    const float step = (d1 - d) * coef;                         // the second glide, its speed capped
    d += fmaxf(-ECHO_MAX_SLEW, fminf(ECHO_MAX_SLEW, step));
    const float total = d + wobble;
    float fine = total - (float)coarse;
    if (fine > 768.0f) { coarse += 512; fine -= 512.0f; }       // move the whole part: the read stays put
    else if (fine < 256.0f) { coarse -= 512; fine += 512.0f; }
    const uint32_t base = dsp.line_base[line];
    dsp.madrs[modtap] = (uint16_t)((base + (uint32_t)coarse) & (RING_WORDS - 1));
    for (int i = 0; i < nplain; i++) dsp.madrs[plain[i]] = (uint16_t)((base + (uint32_t)lrintf(d * frac[i])) & (RING_WORDS - 1));
    return (int32_t)lrintf(fine * 512.0f);                      // ADRS = MIXS >> 9, FRC = the low 9 bits
  }
};

// 5b Chip guard: rides the send down when the chip's output gets near the top of its range
struct ChipGuard {
  float env = 0.0f, g = 1.0f, att = 0.01f, rel = 0.0001f;
  void Init() { att = CoefFromMs(GUARD_ATTACK_MS, s_sr); rel = CoefFromMs(GUARD_RELEASE_MS, s_sr); }
  float Process(float chip_out, float threshold) {          // chip_out: the raw output, 1 = the chip's full scale
    const float p = chip_out * chip_out;                     // the level (RMS), not the waveform: no ripple
    vpd::Fonepole(env, p, p > env ? att : rel);
    const float r = sqrtf(env);
    const float want = r > threshold ? threshold / r : 1.0f;
    vpd::Fonepole(g, want, want < g ? att : rel);
    return g;
  }
};

// 6 From Saturn: EFREG (16-bit) -> one mono float
struct FromSaturn {
  float Process(const int32_t* ef, bool stereo) {
    return stereo ? 0.5f * (float)(ef[0] + ef[1]) * (1.0f / 32768.0f) : (float)ef[0] * (1.0f / 32768.0f);
  }
};

// 7 DC remover
struct DcRemover {
  float dc = 0.0f, coef = 0.001f;
  void Init() { coef = 2.0f * vpd::kPi * DC_TRACK_HZ / s_sr; }
  float Process(float x) { vpd::Fonepole(dc, x, coef); return x - dc; }
};

// 7b Tail gate: fades the wet smoothly to silence once it's down near the chip's last steps
//    (LO-FI: its 12-bit RAM; otherwise the 16-bit output, which the make-up level raises)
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

// 8 Duck: the wet drops with the input's level
struct Duck {
  float env = 0.0f, g = 1.0f, att = 0.01f, rel = 0.0001f, gcoef = 0.002f;
  void Init() { att = CoefFromMs(DUCK_ATTACK_MS, s_sr); rel = CoefFromMs(DUCK_RELEASE_MS, s_sr);
                gcoef = CoefFromMs(DUCK_ATTACK_MS, s_sr); }
  float Process(float wet, float dry, bool on) {
    const float a = fabsf(dry);
    vpd::Fonepole(env, a, a > env ? att : rel);
    const float target = on ? 1.0f - DUCK_DEPTH * fminf(1.0f, env / DUCK_FULL_LEVEL) : 1.0f;
    vpd::Fonepole(g, target, gcoef);
    return wet * g;
  }
};

// 9 Program gate: fades the wet out, lets a change happen at silence, fades back in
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
    const float d = fminf(1.0f, 2.0f * (1.0f - m)), w = fminf(1.0f, 2.0f * m);
    return d * dry + w * wet;
  }
};

// 12 DRIVE boost + limiter (the 16-bit wall): the gain rides down on loud peaks (smoothly: no flat tops),
// a soft clip catches the rest before full scale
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
PreDelay pre_delay;
Swell swell;

LowCut low_cut;
FeedbackLoop feedback_loop;
ToSaturn to_saturn;

FromSaturn from_saturn;
ChipGuard chip_guard;
DcRemover dc_remover;
TailGate tail_gate;
Duck duck;
Gate gate;
Mix mix;
Boost boost;
daisysp::Oscillator lfo;                             // the LFO the chip reads on MIXS 1 (a slot playing a sine)
daisysp::Tone lofi_lp;

// =============================================================================
// CONTROLS: params -> targets (computed in the control step)
// =============================================================================
int16_t coef_target[12];           // the shared coefficients of the running program
float drive_target = 1.0f, boost_target = 1.0f, predelay_target = 1.0f, pack_target = 0.0f;
float lfo_hz = 0.5f, wet_comp_target = 1.0f;
float wet_rms = 0.0f;              // the wet's level (the infinite leveller reads it)
float inf_scale = 1.0f;            // the leveller's turn-down of the SW4 loop and the input
float swell_samples = 4800.0f;     // SWELL: samples the swell takes
int targets_for = -1;              // the program coef_target[] was last worked out for
float echo_target = 14400.0f, echo_wobble = 0.0f;   // echo programs: the read's delay and MOD's wobble
float mod_depth_target = 0.0f;     // reverbs: MOD's depth in samples (MIXS 1 = LFO x depth x 512)
const int16_t ECHO_MIXS_SCALE = 2048;       // 0.5 exactly: ADRS = MIXS 1 >> 9 (see EchoTime)
float layout_size = 1.0f, layout_time = 1.0f;      // what the settled SIZE/TIME want
bool lofi_wanted = false;
int program = START_PROGRAM;
bool freeze = false, infinite = false;
uint32_t s_now = 0;                // sample counter (the sketch used a wall clock here)
uint32_t settle_samples = 5760;   // RELAYOUT_SETTLE_MS at 48 kHz
bool running_lofi = false;
float DspRate(bool lofi) { return lofi ? s_sr * 0.5f : s_sr; }

float DecayMs(float k)     { return DECAY_MIN_MS * powf(DECAY_MAX_MS / DECAY_MIN_MS, k); }
float SizeFactor(float k)  { return SIZE_SCALE_MIN + (SIZE_SCALE_MAX - SIZE_SCALE_MIN) * k; }
float EchoMs(float k)      { return ECHO_MIN_MS + (ECHO_MAX_MS - ECHO_MIN_MS) * k * k; }
float DrivePush(float k)   { return fmaxf(0.0f, (k - DRIVE_CLEAN_UNTIL) / (1.0f - DRIVE_CLEAN_UNTIL)); }  // 0 until clean ends
float DriveDb(float k)     { return DRIVE_PRE_MAX_DB * DrivePush(k); }
float InGain(float k)      { return IN_GAIN_MIN + (IN_GAIN_MAX - IN_GAIN_MIN) * DrivePush(k); }
float PackGain(float k)    { return PACK_MIN + (PACK_MAX - PACK_MIN) * k; }
float ModDepth(float k)    { return MOD_DEPTH_MAX * k * sqrtf(k); }
float ModRate(float k)     { return MOD_RATE_MIN_HZ + (MOD_RATE_MAX_HZ - MOD_RATE_MIN_HZ) * k * k; }
float SwellMs(float k)     { return SWELL_MIN_MS + (SWELL_MAX_MS - SWELL_MIN_MS) * k * k; }
float InfiniteOver(float rms) {           // 0 at or below the level, 1 at 6 dB over, up to 2
  return fminf(2.0f, fmaxf(0.0f, rms / DbToGain(INFINITE_LEVEL_DB) - 1.0f));
}
float PreDelaySamples(float k) { return fmaxf(1.0f, PREDELAY_MAX_MS * 0.001f * s_sr * k); }

void UpdateTargets() {      // control step: params -> coefficients and targets
  program = ParBin(SaturnVerbModule::PROGRAM);
  if (program < 0) program = 0;
  if (program >= PROGRAM_COUNT) program = PROGRAM_COUNT - 1;
  infinite = ParBool(SaturnVerbModule::INFINITE);
  freeze = ParBool(SaturnVerbModule::FREEZE) && !infinite; // as the sketch: Infinite wins, you keep playing into it
  const ProgramDef& p = PROGRAMS[program];
  const float k_decay = Knob(SaturnVerbModule::DECAY), k_size = Knob(SaturnVerbModule::SIZE);
  const float k_drive = Knob(SaturnVerbModule::DRIVE), k_time = Knob(SaturnVerbModule::PREDELAY), k_mod = Knob(SaturnVerbModule::MOD);
  const bool hold = freeze || infinite;
  float fb;
  if (p.kind == ECHO) fb = hold ? HOLD_FEEDBACK : ECHO_FB_MAX * k_decay;
  else fb = hold ? HOLD_FEEDBACK : powf(10.0f, -3.0f * p.loop_len * SizeFactor(k_size) / (44100.0f * DecayMs(k_decay) * 0.001f));
  const float over = infinite ? InfiniteOver(wet_rms) : 0.0f;   // infinite leveller: over the level, the
  fb -= INFINITE_PULL * over;                                     //   feedback eases off, the SW4 loop and the
  inf_scale = 1.0f / (1.0f + 2.0f * over);                        //   input turn down
  float d = hold ? HOLD_DAMP : PROGRAM_DAMP[program] + (lofi_wanted ? LOFI_EXTRA_DAMP : 0.0f);
  d = fminf(d, 0.9f);
  coef_target[IN_GAIN] = ToCoef(InGain(k_drive) * PROGRAM_IN_TRIM[program]);
  coef_target[DAMP] = ToCoef(d);
  coef_target[DAMP1] = ToCoef(1.0f - d);
  coef_target[FBD1] = ToCoef(fb * (1.0f - d));
  coef_target[FBD] = ToCoef(fb * d);
  coef_target[FB] = ToCoef(fb);
  // the wobble in samples at the DSP's rate, kept inside the line's spare room when lines shrink
  const float rate_scale = DspRate(lofi_wanted) / 44100.0f;
  const float line_scale = p.echo ? rate_scale * EchoMs(k_time) / p.time_basis_ms : rate_scale * SizeFactor(k_size);
  const float depth = ModDepth(k_mod) * fminf(1.0f, line_scale);
  coef_target[MODDEPTH] = ECHO_MIXS_SCALE;  // fixed: the depth rides on MIXS 1 instead, in smooth fine steps
  mod_depth_target = depth;
  echo_target = EchoMs(k_time) * 0.001f * DspRate(lofi_wanted);
  echo_wobble = ModDepth(k_mod) * rate_scale;
  coef_target[WET] = ToCoef(0.99976f);
  if (p.kind == ECHOVERB) {                  // ER1/ER2 = the echo's feedback x (1 - damp) and x damp
    const float efb = (hold ? HOLD_FEEDBACK : ECHOVERB_FB * k_decay) - INFINITE_PULL * over;
    coef_target[ER1] = ToCoef(efb * (1.0f - d));
    coef_target[ER2] = ToCoef(efb * d);
    coef_target[ER3] = coef_target[ER4] = 0;
  } else for (int i = 0; i < 4; i++) coef_target[ER1 + i] = ToCoef(ER_LEVEL * ER_TAP[i]);
  lfo_hz = ModRate(k_mod);
  drive_target = DbToGain(DriveDb(k_drive));
  boost_target = DbToGain(DRIVE_POST_MAX_DB * k_drive);
  wet_comp_target = powf(IN_GAIN_MIN / InGain(k_drive) / drive_target, DRIVE_WET_COMP);
  predelay_target = (p.echo || p.swell) ? 1.0f : PreDelaySamples(k_time);
  swell_samples = SwellMs(k_time) * 0.001f * s_sr;
  pack_target = ParBool(SaturnVerbModule::FEEDBACK) ? PackGain(k_size) * inf_scale : 0.0f;
  lofi_wanted = ParBool(SaturnVerbModule::LOFI);
  targets_for = program;
}

// SIZE: re-lay the lines out once the knob rests (a re-layout crossfades to the second engine)
void UpdateLayout() {
  static float last_size = -1.0f, last_time = -1.0f;
  static uint32_t moved_at = 0;
  const ProgramDef& p = PROGRAMS[program];
  const float sz = roundf(SizeFactor(Knob(SaturnVerbModule::SIZE)) * 50.0f) / 50.0f;   // 2 % steps
  const float t = p.echo ? ECHO_MAX_MS / p.time_basis_ms : 1.0f;   // echoes: laid out at their longest, once
  if (fabsf(sz - last_size) > 0.001f || fabsf(t - last_time) > 0.0005f) { last_size = sz; last_time = t; moved_at = s_now; }
  if (s_now - moved_at >= settle_samples) { layout_size = sz; layout_time = t; }
}

// Two copies of the chip: a change starts in the idle one and crossfades in (one 64 K-word ring each)
struct Engine {
  ScspDsp dsp; EchoTime echo; int prog = -1; float size = 1.0f, time = 1.0f; int id = 0;
  // start a program: what the Saturn's SH-2 did (program, coefficients, layout), at the current settings
  void Start(int prog_index, bool lofi) {
    Engine& e = *this;
    const ProgramDef& p = PROGRAMS[prog_index];
    e.dsp.ram = s_scspRam[id];
    e.dsp.nofl = lofi;
    e.dsp.nofl_mask = (uint16_t)(0xFFFFu << (16 - LOFI_RAM_BITS));
    e.dsp.Load(p);                             // also clears the ring
    for (int c = 0; c < 12; c++) e.dsp.coef[c] = coef_target[c];   // at the targets now, not gliding up from 0
    e.dsp.coef[MODDEPTH] = ECHO_MIXS_SCALE;
    const float rate_scale = DspRate(lofi) / 44100.0f;
    e.dsp.Layout(p, rate_scale * layout_size, rate_scale * layout_time, rate_scale);
    e.echo.Setup(p, e.dsp, DspRate(lofi));
    e.prog = prog_index; e.size = layout_size; e.time = layout_time;
  }
};
Engine eng[2];
int act = 0, old_eng = -1;                  // the engine playing (and, while crossfading, the one fading out)
float xf = 1.0f, xf_step = 0.0001f;

// a program or SIZE change: crossfade to a fresh engine; a LO-FI change: gate, then restart (the rate changes)
void ApplyChanges() {       // control step
  if (old_eng >= 0) return;                  // let a crossfade finish first
  if (targets_for != program) return;        // and the control step catch up with a new program's coefficients
  Engine& e = eng[act];
  const bool want_lofi = lofi_wanted;
  bool sized = false;                        // does SIZE move any of this program's lines?
  for (int l = 0; l < PROGRAMS[program].line_count; l++) sized |= PROGRAMS[program].lines[l].cls == SIZE_LINE;
  const bool change = e.prog != program || (sized && fabsf(e.size - layout_size) > 0.001f) ||
                      fabsf(e.time - layout_time) > 0.0005f;
  if (running_lofi != want_lofi) {
    gate.Close();
    if (!gate.Closed()) return;
    running_lofi = want_lofi;
    e.Start(program, running_lofi);
    lfo.Init(DspRate(running_lofi));
    lfo.SetWaveform(daisysp::Oscillator::WAVE_SIN);
    lfo.SetAmp(1.0f);
    gate.Open();
    return;
  }
  gate.Open();
  if (!change) return;
  old_eng = act; act = 1 - act; xf = 0.0f;
  eng[act].Start(program, running_lofi);
}

// =============================================================================
// AUDIO
// =============================================================================
float last_wet = 0.0f, held_wet = 0.0f, lofi_acc = 0.0f, guard_g = 1.0f, wet_ms = 0.0f, rms_coef = 0.0001f;
float chorus_phase = 0.0f, chorus_inc = 0.0f, mod_depth = 0.0f, mod_coef = 0.001f;
bool lofi_phase = false;
float send_g = 1.0f, send_coef = 0.001f, wet_comp = 1.0f;
int coef_step = 1;                          // the most a coefficient moves per block


bool duck_on = false;
float send_target_g = 1.0f;

} // namespace

static const char *s_programNames[8] = {"Room", "Hall", "Plate", "Echo", "MultiTap", "Swell", "ChorusVrb", "EchoVrb"};

static const auto s_metaData = [] {
    std::array<ParameterMetaData, SaturnVerbModule::PARAM_COUNT> params{};

    params[SaturnVerbModule::MIX] = {
        name : "Mix",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 0,
        midiCCMapping : 30,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnVerbModule::DECAY] = {
        name : "Decay",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 1,
        midiCCMapping : 31,
        unit : " ms",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Exp(v, DECAY_MIN_MS, DECAY_MAX_MS); }};
    params[SaturnVerbModule::SIZE] = {
        name : "Size",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.5f},
        knobMapping : 2,
        midiCCMapping : 32,
        unit : " x",
        decimals : 2,
        displayFn : [](float v) { return SizeFactor(v); }};
    params[SaturnVerbModule::DRIVE] = {
        name : "Drive",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 3,
        midiCCMapping : 33,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnVerbModule::PREDELAY] = {
        name : "Predelay",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 4,
        midiCCMapping : 34,
        unit : " ms",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Lin(v, 0.0f, PREDELAY_MAX_MS); }};
    params[SaturnVerbModule::MOD] = {
        name : "Mod",
        valueType : ParameterValueType::Float,
        valueBinCount : 0,
        defaultValue : {.float_value = 0.0f},
        knobMapping : 5,
        midiCCMapping : 35,
        unit : " %",
        decimals : 0,
        displayFn : [](float v) { return ParamDisplay::Percent(v); }};
    params[SaturnVerbModule::PROGRAM] = {
        name : "Program",
        valueType : ParameterValueType::Binned,
        valueBinCount : 8,
        valueBinNames : s_programNames,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 36};
    params[SaturnVerbModule::LOFI] = {
        name : "LoFi",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 37};
    params[SaturnVerbModule::DUCK] = {
        name : "Duck",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 38};
    params[SaturnVerbModule::FEEDBACK] = {
        name : "Feedback",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 39};
    params[SaturnVerbModule::FREEZE] = {
        name : "Freeze",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 40};
    params[SaturnVerbModule::INFINITE] = {
        name : "Infinite",
        valueType : ParameterValueType::Bool,
        valueBinCount : 0,
        defaultValue : {.uint_value = 0},
        knobMapping : -1,
        midiCCMapping : 41};

    return params;
}();

SaturnVerbModule::SaturnVerbModule() : BaseEffectModule() {
    s_self = this;
    m_name = "Saturn Verb";
    m_paramMetaData = s_metaData.data();
    this->InitParams(static_cast<int>(s_metaData.size()));
}

SaturnVerbModule::~SaturnVerbModule() {
}

void SaturnVerbModule::ResetDsp(float sample_rate) {
    s_sr = sample_rate;
    // fresh state, not only fresh coefficients: the structs' Init() set coefficients only (the sketch
    // ran it once in setup()), so envelopes, DC trackers, the limiter and the LFO carried over
    in_clean = CleanUp{};
    out_clean = CleanUp{};
    pre_boost = FixedBoost{};
    post_boost = FixedBoost{};
    soft_gate = SoftGate{};
    drive = Drive{};
    pre_delay = PreDelay{};
    swell = Swell{};
    low_cut = LowCut{};
    feedback_loop = FeedbackLoop{};
    to_saturn = ToSaturn{};
    chip_guard = ChipGuard{};
    dc_remover = DcRemover{};
    tail_gate = TailGate{};
    duck = Duck{};
    gate = Gate{};
    mix = Mix{};
    boost = Boost{};
    in_clean.Init();
    out_clean.Init();
    pre_boost.Init(PRE_BOOST_DB);
    post_boost.Init(POST_BOOST_DB);
    soft_gate.Init();
    drive.Init();
    pre_delay.Init();
    swell.Init();
    low_cut.Init();
    feedback_loop.Init();
    chip_guard.Init();
    dc_remover.Init();
    tail_gate.Init();
    duck.Init();
    gate.Init();
    gate.g = 1.0f;
    gate.closing = false;
    mix.Init();
    mix.m = Knob(MIX);
    boost.Init();
    lofi_lp.Init(sample_rate);
    lofi_lp.SetFreq(LOFI_LOWPASS_HZ);
    send_coef = CoefFromMs(FREEZE_FADE_MS, sample_rate);
    rms_coef = CoefFromMs(200.0f, sample_rate);
    coef_step = (int)ceilf(4096.0f * (float)kCtrlStep / (COEF_GLIDE_MS * 0.001f * sample_rate));
    xf_step = 1.0f / (XFADE_MS * 0.001f * sample_rate);
    mod_coef = CoefFromMs(MIX_GLIDE_MS, sample_rate);
    settle_samples = (uint32_t)(RELAYOUT_SETTLE_MS * 0.001f * sample_rate);
    lofi_wanted = ParBool(LOFI);
    running_lofi = lofi_wanted;
    last_wet = held_wet = lofi_acc = 0.0f;
    guard_g = 1.0f;
    wet_ms = 0.0f;
    chorus_phase = 0.0f;
    mod_depth = 0.0f;
    lofi_phase = false;
    send_g = 1.0f;
    wet_comp = 1.0f;
    wet_rms = 0.0f;
    inf_scale = 1.0f;
    s_now = 0;
    UpdateTargets();
    layout_size = roundf(SizeFactor(Knob(SIZE)) * 50.0f) / 50.0f;
    layout_time = PROGRAMS[program].echo ? ECHO_MAX_MS / PROGRAMS[program].time_basis_ms : 1.0f;
    eng[0].id = 0;
    eng[1].id = 1;
    eng[0].Start(program, running_lofi); // clears engine 0's ring and state
    eng[1].Start(program, running_lofi); // ...and engine 1's
    act = 0;
    old_eng = -1;
    xf = 1.0f;
    lfo.Init(DspRate(running_lofi));
    lfo.SetWaveform(daisysp::Oscillator::WAVE_SIN);
    lfo.SetAmp(1.0f);
    m_ctrl = 0;
}

void SaturnVerbModule::Init(float sample_rate) {
    BaseEffectModule::Init(sample_rate);
    ResetDsp(sample_rate);
    ControlStep();
}

// Once per kCtrlStep samples: params -> targets, the layout settle, program/LO-FI changes, the
// coefficient glide, the LFO rate, the send target. Keyed on a sample counter, not on the call, so
// the block and per-sample paths stay identical.
void SaturnVerbModule::ControlStep() {
    UpdateTargets();
    UpdateLayout();
    ApplyChanges();
    ScspDsp &dsp = eng[act].dsp;
    for (int c = 0; c < 12; c++) { // glide each coefficient toward its target, a few steps per step
        const int d = coef_target[c] - dsp.coef[c];
        dsp.coef[c] = (int16_t)(dsp.coef[c] + (d > coef_step ? coef_step : (d < -coef_step ? -coef_step : d)));
    }
    lfo.SetFreq(lfo_hz);
    duck_on = ParBool(DUCK);
    send_target_g = freeze ? 0.0f : (infinite ? INFINITE_SEND * inf_scale : 1.0f);
    chorus_inc = CHORUS_RATE_HZ / DspRate(running_lofi); // per DSP sample
    soft_gate.Update();
    wet_rms = sqrtf(wet_ms);
}

void SaturnVerbModule::ProcessBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if ((m_ctrl & (kCtrlStep - 1)) == 0) ControlStep();
        m_ctrl++;
        s_now++;

        const float raw = 0.5f * (inL[i] + inR[i]); // mono: average the two input channels
        const float dry = soft_gate.Process(in_clean.Process(pre_boost.Process(raw))); // 0a, 0b, 0c
        float send = drive.Process(dry, drive_target); // 1
        send = pre_delay.Process(send, predelay_target); // 2
        Engine &e = eng[act];
        const ProgramDef &p = PROGRAMS[e.prog];
        send = swell.Process(send, dry, p.swell, swell_samples); // 2b
        send = feedback_loop.Process(send, dry, last_wet, pack_target); // 3
        send = low_cut.Process(send); // 4
        vpd::Fonepole(send_g, send_target_g, send_coef);
        send *= send_g * guard_g * gate.g; // the gate fades the chip's input in too: a fresh ring starts smoothly
        float wet;
        if (!running_lofi || (lofi_phase = !lofi_phase)) { // LO-FI: the DSP runs every other sample
            const float s = running_lofi ? 0.5f * (send + lofi_acc) : send;
            const float l = 0.5f + 0.5f * lfo.Process();
            vpd::Fonepole(mod_depth, mod_depth_target, mod_coef);
            const int32_t lfo_m = (int32_t)lrintf(l * fminf(mod_depth, 1000.0f) * 512.0f); // ADRS = MIXS >> 9
            const int32_t m1 = p.echo ? e.echo.Process(e.dsp, echo_target, echo_wobble * l) : lfo_m; // 5a
            chorus_phase += chorus_inc;
            if (chorus_phase >= 1.0f) chorus_phase -= 1.0f; // CHORUS-VERB's voices
            const float cs = 0.5f + 0.5f * sinf(vpd::kTwoPi * chorus_phase), cc = 0.5f + 0.5f * cosf(vpd::kTwoPi * chorus_phase);
            const int32_t m0 = to_saturn.Process(s); // 4b
            const int32_t m2 = (int32_t)(cs * 524287.0f), m3 = (int32_t)(cc * 524287.0f);
            // 5, 9: while crossfading, the new engine's input fades in quickly and its output in slowly
            const float in_x = old_eng >= 0 ? fminf(1.0f, xf * 4.0f) : 1.0f;
            const float in_g = in_x * in_x * (3.0f - 2.0f * in_x); // an S-curve: no corner where it starts
            p.run(e.dsp, (int32_t)((float)m0 * in_g), m1, m2, m3); // 5
            const float rw = from_saturn.Process(e.dsp.efreg, p.stereo); // 6
            float guard_in = rw; // 5b: the louder engine
            held_wet = rw * PROGRAM_LEVEL[e.prog];
            if (old_eng >= 0) {
                Engine &o = eng[old_eng];
                const ProgramDef &q = PROGRAMS[o.prog];
                const int32_t o1 = q.echo ? o.echo.Process(o.dsp, echo_target, echo_wobble * l) : lfo_m;
                q.run(o.dsp, m0, o1, m2, m3);
                const float ang = xf * (0.5f * vpd::kPi), raw_old = from_saturn.Process(o.dsp.efreg, q.stereo);
                held_wet = held_wet * sinf(ang) + raw_old * PROGRAM_LEVEL[o.prog] * cosf(ang);
                if (fabsf(raw_old) > fabsf(guard_in)) guard_in = raw_old;
            }
            guard_g = chip_guard.Process(guard_in, PROGRAM_GUARD[e.prog]); // (for the next sample)
        } else
            lofi_acc = send;
        if (old_eng >= 0 && (xf += xf_step) >= 1.0f) {
            xf = 1.0f;
            old_eng = -1;
        } // 9 the crossfade
        vpd::Fonepole(wet_comp, wet_comp_target, send_coef);
        wet = (running_lofi ? lofi_lp.Process(held_wet) : held_wet) * wet_comp;
        wet = dc_remover.Process(wet); // 7
        last_wet = wet;
        vpd::Fonepole(wet_ms, wet * wet, rms_coef);
        wet = tail_gate.Process(wet, running_lofi, PROGRAM_LEVEL[e.prog]); // 7b
        wet = duck.Process(wet, dry, duck_on); // 8
        wet = gate.Process(wet); // 9
        float y = mix.Process(dry, wet, Knob(MIX)); // 10
        y = out_clean.Process(post_boost.Process(y)); // 11a, 11b
        y = boost.Process(y, boost_target); // 12
        outL[i] = y;
        outR[i] = y;
    }
}

void SaturnVerbModule::ProcessMono(float in) {
    float l, r;
    ProcessBlock(&in, &in, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void SaturnVerbModule::ProcessStereo(float inL, float inR) {
    float l, r;
    ProcessBlock(&inL, &inR, &l, &r, 1);
    m_audioLeft = l;
    m_audioRight = r;
}

void SaturnVerbModule::ProcessMonoBlock(const float *in, float *outL, float *outR, size_t n) {
    ProcessBlock(in, in, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

void SaturnVerbModule::ProcessStereoBlock(const float *inL, const float *inR, float *outL, float *outR, size_t n) {
    ProcessBlock(inL, inR, outL, outR, n);
    if (n > 0) {
        m_audioLeft = outL[n - 1];
        m_audioRight = outR[n - 1];
    }
}

// Switching the reverb on restarts the chip's program (both rings and all DSP state are cleared by
// Engine::Start). Not while the tail is still ringing out (Trails).
void SaturnVerbModule::SetEnabled(bool isEnabled) {
    const bool wasEnabled = IsEnabled();
    BaseEffectModule::SetEnabled(isEnabled);
    if (isEnabled && !wasEnabled && !IsTrailing()) ResetDsp(GetSampleRate());
}

void SaturnVerbModule::AlternateFootswitchPressed() { vpd::FreezePressed(*this, FREEZE, m_freezeSaved); }

void SaturnVerbModule::AlternateFootswitchReleased() { vpd::FreezeReleased(*this, FREEZE, m_freezeSaved); }
