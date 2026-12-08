// Scoring for the polyphonic pitch-tracking bench.
//
// The tracker is asked for its current notes once per frame (48 samples = 1 ms). Each frame, its notes are
// matched one to one with the notes that truly sound (within half a semitone). From that:
//  * steady precision / recall / F1: over the frames at least kSettle after the last note change (chord held);
//  * latency of each true note: from its onset to the first frame it is found and then kept for most of the
//    next 30 ms; a note never found while it sounds is a miss;
//  * false notes by interval to the nearest true note: +12 / +19 / +24 (the tracker took a harmonic for a note),
//    -12 (a sub-octave) and other;
//  * note-ons per true note: how often a new pitch appears in the output, per true note (1.0 is ideal, more is
//    flicker or spurious notes);
//  * pitch error in cents over the matched steady frames;
//  * pitch-class F1 (steady frames): the chord's note names regardless of octave, so a missed octave doubling
//    (E2 + E3 reported as E2 only) does not count against it, a wrong note does.
#pragma once
#include "guitar_synth.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <vector>

namespace polybench {

constexpr double kSettle = 0.150;   // s after a note change before a frame counts as steady
constexpr double kMatchSemi = 0.5;  // a tracked note matches a true note within this many semitones
constexpr int kKeepFrames = 30;     // a detection must be kept in most of the next 30 frames to count for latency

struct Frame {
    double t;                // time at the end of the frame
    std::vector<float> hz;   // tracker output
};

struct Score {
    // steady frames
    long tp = 0, fp = 0, fn = 0;
    long fpOctUp = 0, fpTwelfth = 0, fpTwoOct = 0, fpOctDown = 0, fpOther = 0;
    std::vector<double> cents;
    long pcTp = 0, pcFp = 0, pcFn = 0;
    // all frames
    long tpAll = 0, fpAll = 0, fnAll = 0;
    // notes
    int notes = 0, missed = 0;
    std::vector<double> latency;
    long outputOnsets = 0;

    double P() const { return tp + fp ? (double)tp / (double)(tp + fp) : 1.0; }
    double R() const { return tp + fn ? (double)tp / (double)(tp + fn) : 1.0; }
    double F1() const { return P() + R() > 0 ? 2.0 * P() * R() / (P() + R()) : 0.0; }
    double PcF1() const {
        const double p = pcTp + pcFp ? (double)pcTp / (double)(pcTp + pcFp) : 1.0;
        const double r = pcTp + pcFn ? (double)pcTp / (double)(pcTp + pcFn) : 1.0;
        return p + r > 0 ? 2.0 * p * r / (p + r) : 0.0;
    }
    double F1All() const {
        const double p = tpAll + fpAll ? (double)tpAll / (double)(tpAll + fpAll) : 1.0;
        const double r = tpAll + fnAll ? (double)tpAll / (double)(tpAll + fnAll) : 1.0;
        return p + r > 0 ? 2.0 * p * r / (p + r) : 0.0;
    }
    static double Pct(std::vector<double> v, double q) {
        if (v.empty()) return NAN;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, (size_t)(q * (double)(v.size() - 1) + 0.5))];
    }
    void Add(const Score &o) {
        tp += o.tp, fp += o.fp, fn += o.fn;
        fpOctUp += o.fpOctUp, fpTwelfth += o.fpTwelfth, fpTwoOct += o.fpTwoOct, fpOctDown += o.fpOctDown, fpOther += o.fpOther;
        cents.insert(cents.end(), o.cents.begin(), o.cents.end());
        pcTp += o.pcTp, pcFp += o.pcFp, pcFn += o.pcFn;
        tpAll += o.tpAll, fpAll += o.fpAll, fnAll += o.fnAll;
        notes += o.notes, missed += o.missed;
        latency.insert(latency.end(), o.latency.begin(), o.latency.end());
        outputOnsets += o.outputOnsets;
    }
};

// Greedy one-to-one matching by distance. Returns pairs (truth index, output index).
inline std::vector<std::pair<int, int>> Match(const std::vector<double> &truth, const std::vector<double> &out) {
    struct C {
        double d;
        int t, o;
    };
    std::vector<C> c;
    for (int i = 0; i < (int)truth.size(); i++)
        for (int j = 0; j < (int)out.size(); j++) {
            const double d = std::fabs(truth[i] - out[j]);
            if (d <= kMatchSemi) c.push_back({d, i, j});
        }
    std::sort(c.begin(), c.end(), [](const C &a, const C &b) { return a.d < b.d; });
    std::vector<bool> ut(truth.size()), uo(out.size());
    std::vector<std::pair<int, int>> m;
    for (const C &x : c)
        if (!ut[x.t] && !uo[x.o]) {
            ut[x.t] = uo[x.o] = true;
            m.push_back({x.t, x.o});
        }
    return m;
}

inline Score ScoreRun(const std::vector<Note> &notes, const std::vector<Frame> &frames) {
    Score s;
    // note change times (onsets and offsets)
    std::vector<double> changes;
    for (const Note &n : notes) {
        changes.push_back(n.on);
        if (n.off < 1e8) changes.push_back(n.off);
    }
    std::sort(changes.begin(), changes.end());
    // per note: frames where it was matched
    std::vector<std::vector<char>> hit(notes.size(), std::vector<char>(frames.size(), 0));
    std::set<int> prevOut;
    for (size_t f = 0; f < frames.size(); f++) {
        const double t = frames[f].t;
        std::vector<int> act;
        std::vector<double> truth, out;
        for (int i = 0; i < (int)notes.size(); i++)
            if (notes[i].on <= t && t < notes[i].off) {
                act.push_back(i);
                truth.push_back(notes[i].MidiAt(t));
            }
        std::set<int> curOut;
        for (float h : frames[f].hz)
            if (h > 0.0f) {
                out.push_back(HzMidi(h));
                curOut.insert((int)std::lround(HzMidi(h)));
            }
        for (int m : curOut)
            if (!prevOut.count(m)) s.outputOnsets++;
        prevOut = curOut;
        const auto m = Match(truth, out);
        for (auto &p : m) hit[act[p.first]][f] = 1;
        s.tpAll += (long)m.size();
        s.fpAll += (long)(out.size() - m.size());
        s.fnAll += (long)(truth.size() - m.size());
        // steady?
        auto it = std::upper_bound(changes.begin(), changes.end(), t);
        const double last = (it == changes.begin()) ? -1e9 : *(it - 1);
        if (t - last < kSettle) continue;
        s.tp += (long)m.size();
        s.fn += (long)(truth.size() - m.size());
        {
            std::set<int> tpc, opc;
            for (double x : truth) tpc.insert(((int)std::lround(x)) % 12);
            for (double x : out) opc.insert((((int)std::lround(x)) % 12 + 12) % 12);
            for (int c : opc) (tpc.count(c) ? s.pcTp : s.pcFp)++;
            for (int c : tpc)
                if (!opc.count(c)) s.pcFn++;
        }
        std::vector<bool> used(out.size(), false);
        for (auto &p : m) {
            used[p.second] = true;
            s.cents.push_back(100.0 * std::fabs(out[p.second] - truth[p.first]));
        }
        for (size_t j = 0; j < out.size(); j++) {
            if (used[j]) continue;
            s.fp++;
            if (truth.empty()) {
                s.fpOther++;
                continue;
            }
            // a harmonic of some true note (+12 / +19 / +24) first, then a sub-octave of one, else other
            bool o12 = false, o19 = false, o24 = false, d12 = false;
            for (double tm : truth) {
                const int d = (int)std::lround(out[j] - tm);
                o12 |= d == 12, o19 |= d == 19, o24 |= d == 24, d12 |= d == -12;
            }
            if (o12) s.fpOctUp++;
            else if (o19) s.fpTwelfth++;
            else if (o24) s.fpTwoOct++;
            else if (d12) s.fpOctDown++;
            else s.fpOther++;
        }
    }
    // latency per note
    for (size_t i = 0; i < notes.size(); i++) {
        const Note &n = notes[i];
        s.notes++;
        bool found = false;
        for (size_t f = 0; f < frames.size() && !found; f++) {
            if (frames[f].t < n.on || frames[f].t >= n.off) continue;
            if (!hit[i][f]) continue;
            int kept = 0, span = 0;
            for (size_t g = f; g < frames.size() && g < f + kKeepFrames && frames[g].t < n.off; g++, span++) kept += hit[i][g];
            if (kept * 10 >= span * 7) {
                s.latency.push_back(frames[f].t - n.on);
                found = true;
            }
        }
        if (!found) s.missed++;
    }
    return s;
}

inline void PrintHeader() {
    std::printf("%-10s %-9s %6s %6s %6s %6s %6s | %7s %7s %6s | %5s %5s %5s %5s %5s | %6s %6s\n", "tracker", "scenario", "F1", "P", "R", "pcF1", "F1all",
                "lat50", "lat90", "miss%", "+12", "+19", "+24", "-12", "other", "on/nt", "cents");
}

inline void PrintRow(const char *tracker, const char *scen, const Score &s) {
    const long fp = s.fp ? s.fp : 1;
    std::printf("%-10s %-9s %6.3f %6.3f %6.3f %6.3f %6.3f | %5.0fms %5.0fms %5.1f%% | %4.0f%% %4.0f%% %4.0f%% %4.0f%% %4.0f%% | %6.2f %6.1f\n", tracker, scen, s.F1(),
                s.P(), s.R(), s.PcF1(), s.F1All(), 1000.0 * Score::Pct(s.latency, 0.5), 1000.0 * Score::Pct(s.latency, 0.9),
                s.notes ? 100.0 * s.missed / s.notes : 0.0, 100.0 * s.fpOctUp / fp, 100.0 * s.fpTwelfth / fp, 100.0 * s.fpTwoOct / fp,
                100.0 * s.fpOctDown / fp, 100.0 * s.fpOther / fp, s.notes ? (double)s.outputOnsets / s.notes : 0.0, Score::Pct(s.cents, 0.5));
}

} // namespace polybench
