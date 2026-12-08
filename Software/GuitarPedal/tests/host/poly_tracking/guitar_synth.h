// Synthetic electric guitar for the polyphonic pitch-tracking bench.
//
// Each plucked note is a sum of inharmonic partials (f_h = h f0 sqrt(1 + B h^2)) shaped like a real electric
// guitar: the pluck position and the pickup position each put a comb on the partials (so on the low strings the
// 2nd harmonic is often louder than the fundamental, as on a real pickup), the highs decay faster than the lows,
// and the pick adds a short noise burst. Scenarios are played on a standard-tuned fretboard (one note per string:
// replucking a string ends its previous note), so the ground truth is exact: which note sounds from when to when.
//
// This is not meant to sound like a great guitar, only to have the properties that make guitar chords hard to
// track: strong 2nd/3rd harmonics, missing-ish fundamentals, shared partials between chord notes, inharmonicity,
// intonation spread, strummed onsets and hum.
#pragma once
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace polybench {

constexpr int kStrings = 6;
constexpr int kOpenMidi[kStrings] = {40, 45, 50, 55, 59, 64}; // E2 A2 D3 G3 B3 E4
// inharmonicity coefficient per string (wound strings low, plain strings higher)
constexpr double kInharm[kStrings] = {4e-5, 4e-5, 5e-5, 8e-5, 1.0e-4, 1.2e-4};
constexpr int X = -1; // string not played

inline double MidiHz(double m) { return 440.0 * std::pow(2.0, (m - 69.0) / 12.0); }
inline double HzMidi(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }

struct Note {
    double on, off; // seconds; the note fades out over a few ms after off
    double midi;    // includes the intonation detune (cents / 100)
    int string;
    double amp;     // pick strength, 0..1
    // vibrato (0 = none): from vibDelay s after the onset, the pitch moves by up to vibCents at vibHz; up only (a
    // finger vibrato pushes the string sideways, which only raises the pitch) or up and down (a tremolo arm)
    double vibCents = 0.0, vibHz = 5.5, vibDelay = 0.3;
    bool vibUpDown = false;
    // pitch offset in semitones at time t (seconds, absolute)
    double VibAt(double t) const {
        if (vibCents == 0.0 || t < on + vibDelay) return 0.0;
        const double x = 2.0 * M_PI * vibHz * (t - on - vibDelay);
        return 0.01 * vibCents * (vibUpDown ? std::sin(x) : 0.5 - 0.5 * std::cos(x));
    }
    double MidiAt(double t) const { return midi + VibAt(t); }
};

struct Scenario {
    std::string name, description;
    std::vector<Note> notes;
    double length = 0; // seconds of audio to render
};

// Plays a scenario note by note: a time cursor, one note per string.
class Builder {
  public:
    Builder(std::string name, std::string description, uint32_t seed) : rng_(seed) {
        sc_.name = std::move(name);
        sc_.description = std::move(description);
        for (int s = 0; s < kStrings; s++) ringing_[s] = -1;
    }
    // Strum a chord (frets low E .. high E, X = not played) and hold it for `hold` seconds. Strings that are not
    // played are muted at the strum. `strum` is the time from the first to the last string (down strum, low to high).
    Builder &Chord(const int (&frets)[kStrings], double hold, double strum = 0.015, bool up = false) {
        int n = 0;
        for (int s = 0; s < kStrings; s++)
            if (frets[s] >= 0) n++;
        MuteAll(t_);
        int k = 0;
        for (int i = 0; i < kStrings; i++) {
            const int s = up ? kStrings - 1 - i : i;
            if (frets[s] < 0) continue;
            const double jitter = std::uniform_real_distribution<double>(-0.002, 0.002)(rng_);
            double on = t_ + (n > 1 ? strum * (double)k / (double)(n - 1) : 0.0) + (k > 0 ? jitter : 0.0);
            if (on < t_) on = t_;
            Pluck(s, frets[s], on, Velocity());
            k++;
        }
        t_ += hold;
        return *this;
    }
    // Pick one string; it rings until the string is picked again or everything is muted (let ring).
    Builder &Pick(int string, int fret, double dt) {
        Pluck(string, fret, t_, Velocity());
        t_ += dt;
        return *this;
    }
    // A single note with vibrato (see Note), muted after `hold`.
    Builder &Vibrato(int string, int fret, double hold, double cents, double hz, bool upDown, double gap = 0.15) {
        MuteAll(t_);
        Pluck(string, fret, t_, Velocity());
        Note &n = sc_.notes.back();
        n.vibCents = cents, n.vibHz = hz, n.vibUpDown = upDown;
        t_ += hold;
        MuteAll(t_);
        t_ += gap;
        return *this;
    }
    // A single note that is muted after `hold`.
    Builder &Single(int string, int fret, double hold, double gap = 0.15) {
        MuteAll(t_);
        Pluck(string, fret, t_, Velocity());
        t_ += hold;
        MuteAll(t_);
        t_ += gap;
        return *this;
    }
    Builder &Mute(double gap = 0.0) {
        MuteAll(t_);
        t_ += gap;
        return *this;
    }
    Builder &Rest(double s) {
        t_ += s;
        return *this;
    }
    Scenario Done(double tail = 0.4) {
        MuteAll(t_);
        sc_.length = t_ + tail;
        return sc_;
    }

  private:
    double Velocity() { return std::uniform_real_distribution<double>(0.6, 1.0)(rng_); }
    void Pluck(int s, int fret, double on, double amp) {
        if (ringing_[s] >= 0) sc_.notes[ringing_[s]].off = on;
        const double cents = std::uniform_real_distribution<double>(-6.0, 6.0)(rng_);
        sc_.notes.push_back(Note{on, 1e9, (double)(kOpenMidi[s] + fret) + cents / 100.0, s, amp});
        ringing_[s] = (int)sc_.notes.size() - 1;
    }
    void MuteAll(double t) {
        for (int s = 0; s < kStrings; s++) {
            if (ringing_[s] >= 0 && sc_.notes[ringing_[s]].off > t) sc_.notes[ringing_[s]].off = t;
            ringing_[s] = -1;
        }
    }
    Scenario sc_;
    std::mt19937 rng_;
    double t_ = 0.3;
    int ringing_[kStrings];
};

struct RenderOptions {
    double sampleRate = 48000.0;
    double pickup = 0.20;      // pickup position as a fraction of the scale length from the bridge (0.1 bridge, 0.25 neck)
    double humAmp = 0.0003;    // 50 Hz hum (absolute, after the level scaling): about -70 dBFS
    double noiseAmp = 0.00005; // white noise floor: about -86 dBFS
};

// Renders one note into out (added). Partials as decaying sine oscillators (complex rotation, double precision).
inline void RenderNote(const Note &n, std::vector<float> &out, const RenderOptions &o, std::mt19937 &rng) {
    const double sr = o.sampleRate;
    const double f0 = MidiHz(n.midi);
    const double B = kInharm[n.string];
    const double pluckPos = std::uniform_real_distribution<double>(0.10, 0.20)(rng);
    const double b1 = 0.5 + 0.12 * n.string; // decay rate (1/s) at DC: the low strings ring longer
    const double b3 = 3e-7;                  // decay rate grows with f^2
    const size_t start = (size_t)(n.on * sr);
    const double fadeTau = 0.008;
    const size_t offIdx = n.off > 1e8 ? out.size() : (size_t)(n.off * sr);
    const size_t end = std::min(out.size(), offIdx + (size_t)(fadeTau * 10.0 * sr));
    if (start >= end) return;
    const size_t len = end - start;
    std::vector<double> buf(len, 0.0);
    std::uniform_real_distribution<double> uni(0.0, 1.0);
    for (int h = 1; h <= 80; h++) {
        const double fh = h * f0 * std::sqrt(1.0 + B * h * h);
        if (fh > 6000.0 || fh > 0.45 * sr) break;
        double a = std::fabs(std::sin(M_PI * h * pluckPos)) / h; // plucked string, velocity pickup
        a *= std::sin(M_PI * h * o.pickup);                       // pickup position comb (signed)
        a /= std::sqrt(1.0 + (fh / 4000.0) * (fh / 4000.0));       // pick and pickup roll-off
        a *= 0.8 + 0.4 * uni(rng);                                 // a little irregularity
        const double rate = b1 + b3 * fh * fh;
        const double decay = std::exp(-rate / sr);
        const double w = 2.0 * M_PI * fh / sr;
        const double cw = std::cos(w), sw = std::sin(w);
        const double ph = 2.0 * M_PI * uni(rng);
        double c = std::cos(ph), s = std::sin(ph), g = a;
        if (n.vibCents != 0.0) { // the pitch moves: integrate the phase sample by sample
            double p = ph;
            for (size_t i = 0; i < len; i++) {
                buf[i] += g * std::sin(p);
                p += w * std::pow(2.0, n.VibAt(n.on + (double)i / sr) / 12.0);
                g *= decay;
                if (g < 1e-7) break;
            }
            continue;
        }
        for (size_t i = 0; i < len; i++) {
            buf[i] += g * s;
            const double t = c * cw - s * sw;
            s = s * cw + c * sw;
            c = t;
            g *= decay;
            if (g < 1e-7) break;
        }
    }
    // pick noise: 4 ms of low-passed noise
    {
        std::normal_distribution<double> gn(0.0, 1.0);
        double lp = 0.0;
        const double alp = 1.0 - std::exp(-2.0 * M_PI * 3000.0 / sr);
        const size_t nl = std::min(len, (size_t)(0.004 * sr));
        for (size_t i = 0; i < nl; i++) {
            lp += alp * (gn(rng) - lp);
            buf[i] += 0.15 * lp * std::exp(-(double)i / (0.001 * sr));
        }
    }
    // 0.5 ms attack ramp, fade after off, pick strength
    const size_t att = (size_t)(0.0005 * sr);
    for (size_t i = 0; i < len; i++) {
        double g = n.amp;
        if (i < att) g *= (double)i / (double)att;
        const size_t idx = start + i;
        if (idx >= offIdx) g *= std::exp(-(double)(idx - offIdx) / (fadeTau * sr));
        out[idx] += (float)(g * buf[i]);
    }
}

inline std::vector<float> RenderRaw(const Scenario &sc, const RenderOptions &o, uint32_t seed) {
    std::vector<float> out((size_t)(sc.length * o.sampleRate), 0.0f);
    std::mt19937 rng(seed);
    for (const Note &n : sc.notes) RenderNote(n, out, o, rng);
    return out;
}

// The scale that puts a full open E major strum (velocity 1) at the given peak. Used for every scenario, so the
// relative loudness of single notes and chords is natural.
inline double ReferenceScale(double peak, const RenderOptions &o) {
    Scenario ref;
    const int frets[kStrings] = {0, 2, 2, 1, 0, 0};
    for (int s = 0; s < kStrings; s++)
        ref.notes.push_back(Note{0.01 + 0.003 * s, 1e9, (double)(kOpenMidi[s] + frets[s]), s, 1.0});
    ref.length = 0.5;
    std::vector<float> v = RenderRaw(ref, o, 12345);
    float mx = 0.0f;
    for (float x : v) mx = std::max(mx, std::fabs(x));
    return peak / (double)mx;
}

inline std::vector<float> Render(const Scenario &sc, double peak, const RenderOptions &o, uint32_t seed) {
    std::vector<float> out = RenderRaw(sc, o, seed);
    const double k = ReferenceScale(peak, o);
    std::mt19937 rng(seed ^ 0x9e3779b9u);
    std::normal_distribution<double> gn(0.0, 1.0);
    for (size_t i = 0; i < out.size(); i++) {
        const double t = (double)i / o.sampleRate;
        const double hum = o.humAmp * (std::sin(2.0 * M_PI * 50.0 * t) + 0.5 * std::sin(2.0 * M_PI * 150.0 * t + 0.3));
        out[i] = (float)(out[i] * k + hum + o.noiseAmp * gn(rng));
    }
    return out;
}

// ---- the scenario suite ----------------------------------------------------------------------------------------

inline std::vector<Scenario> Suite() {
    std::vector<Scenario> v;
    {
        Builder b("single", "single notes over the neck: each string at frets 0, 3, 5, 7, 12 (E2..E5)", 1);
        const int frets[] = {0, 3, 5, 7, 12};
        for (int s = 0; s < kStrings; s++)
            for (int f : frets) b.Single(s, f, 0.8);
        v.push_back(b.Done());
    }
    {
        Builder b("open", "open chords strummed and held: E A D G C Am Em Dm E7 A7", 2);
        const int ch[][kStrings] = {{0, 2, 2, 1, 0, 0}, {X, 0, 2, 2, 2, 0}, {X, X, 0, 2, 3, 2}, {3, 2, 0, 0, 0, 3},  {X, 3, 2, 0, 1, 0},
                                    {X, 0, 2, 2, 1, 0}, {0, 2, 2, 0, 0, 0}, {X, X, 0, 2, 3, 1}, {0, 2, 0, 1, 0, 0}, {X, 0, 2, 0, 2, 0}};
        for (auto &c : ch) b.Chord(c, 1.5, 0.02);
        v.push_back(b.Done());
    }
    {
        Builder b("barre", "barre chords: F, Bm, A (5th fret), Cm (8th), G (3rd), C (A-string shape)", 3);
        const int ch[][kStrings] = {{1, 3, 3, 2, 1, 1}, {X, 2, 4, 4, 3, 2}, {5, 7, 7, 6, 5, 5}, {8, 10, 10, 8, 8, 8}, {3, 5, 5, 4, 3, 3}, {X, 3, 5, 5, 5, 3}};
        for (auto &c : ch) b.Chord(c, 1.5, 0.02);
        v.push_back(b.Done());
    }
    {
        Builder b("power", "power chords and octaves (root, fifth, octave): the octave-error trap", 4);
        const int ch[][kStrings] = {{0, 2, 2, X, X, X}, {X, 0, 2, 2, X, X}, {3, 5, 5, X, X, X}, {5, 7, X, X, X, X},
                                    {0, X, 2, X, X, X}, {X, 3, X, 5, X, X}, {X, X, 7, X, 8, X}, {8, 10, 10, X, X, X}};
        for (auto &c : ch) b.Chord(c, 1.0, 0.01);
        v.push_back(b.Done());
    }
    {
        Builder b("dyads", "two-note shapes: thirds, sixths and fifths across the neck", 5);
        const int ch[][kStrings] = {{X, X, X, 2, 3, X}, {X, X, 2, 2, X, X}, {X, 3, X, 2, X, X}, {X, X, X, X, 5, 4},
                                    {X, X, 7, X, 7, X}, {X, X, X, 9, X, 8}, {5, X, 4, X, X, X}, {X, 7, X, 6, X, X}};
        for (auto &c : ch) b.Chord(c, 1.0, 0.005);
        v.push_back(b.Done());
    }
    {
        Builder b("high", "triads on the top strings, frets 5..12", 6);
        const int ch[][kStrings] = {{X, X, X, 7, 8, 7}, {X, X, X, 9, 10, 9}, {X, X, X, 5, 5, 5}, {X, X, X, 12, 12, 12},
                                    {X, X, 7, 9, 8, X}, {X, X, 10, 9, 10, X}};
        for (auto &c : ch) b.Chord(c, 1.0, 0.01);
        v.push_back(b.Done());
    }
    {
        Builder b("fast", "chord changes every 250 ms (G C D Em, four times), short strums", 7);
        const int ch[][kStrings] = {{3, 2, 0, 0, 0, 3}, {X, 3, 2, 0, 1, 0}, {X, X, 0, 2, 3, 2}, {0, 2, 2, 0, 0, 0}};
        for (int r = 0; r < 4; r++)
            for (auto &c : ch) b.Chord(c, 0.25, 0.012, r % 2 == 1);
        v.push_back(b.Done());
    }
    {
        Builder b("arpeggio", "let-ring arpeggios: notes picked one by one, the chord builds up (Am, C, Em)", 8);
        const int am[][2] = {{1, 0}, {2, 2}, {3, 2}, {4, 1}, {5, 0}, {4, 1}, {3, 2}, {2, 2}};
        const int c[][2] = {{1, 3}, {2, 2}, {3, 0}, {4, 1}, {5, 0}, {4, 1}, {3, 0}, {2, 2}};
        const int em[][2] = {{0, 0}, {1, 2}, {2, 2}, {3, 0}, {4, 0}, {5, 0}, {4, 0}, {3, 0}};
        for (auto &p : am) b.Pick(p[0], p[1], 0.2);
        b.Mute(0.1);
        for (auto &p : c) b.Pick(p[0], p[1], 0.2);
        b.Mute(0.1);
        for (auto &p : em) b.Pick(p[0], p[1], 0.2);
        v.push_back(b.Done(0.8));
    }
    {
        Builder b("vibrato", "held notes with vibrato: finger (up to +40 cents) and tremolo arm (+-25 cents), 4-6 Hz", 9);
        const int notes[][2] = {{0, 5}, {1, 7}, {2, 7}, {3, 7}, {4, 8}, {5, 12}};
        for (int i = 0; i < 6; i++) b.Vibrato(notes[i][0], notes[i][1], 1.6, 40.0, 5.5, false);
        for (int i = 0; i < 6; i++) b.Vibrato(notes[i][0], notes[i][1], 1.6, 25.0, i % 2 ? 4.0 : 6.0, true);
        v.push_back(b.Done(0.4));
    }
    return v;
}

} // namespace polybench
