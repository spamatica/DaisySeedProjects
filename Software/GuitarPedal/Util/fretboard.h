// fretboard.h
//
// Could these notes be sounding together on a guitar? Used by the polyphonic pitch trackers to throw out notes no
// hand could have played with the others (a partial of the pick attack taken for a note two octaves up, say).
//
// A set of notes is playable when every note can be put on its own string (standard tuning), with all fretted notes
// within `span` frets of each other; open strings are free. Up to six notes; more is never playable.
#pragma once
#include <cmath>

namespace bkshepherd {

namespace fretboard_detail {
constexpr int kStrings = 6;
constexpr int kOpen[kStrings] = {40, 45, 50, 55, 59, 64}; // E2 A2 D3 G3 B3 E4

// Assign notes[i..n) to free strings with frets 0 or in [lo, lo + span].
inline bool Assign(const int *notes, int n, int i, bool *used, int lo, int span, int maxFret) {
    if (i == n) return true;
    for (int s = 0; s < kStrings; s++) {
        if (used[s]) continue;
        const int f = notes[i] - kOpen[s];
        if (f < 0 || f > maxFret) continue;
        if (f != 0 && (f < lo || f > lo + span)) continue;
        used[s] = true;
        if (Assign(notes, n, i + 1, used, lo, span, maxFret)) return true;
        used[s] = false;
    }
    return false;
}
} // namespace fretboard_detail

// midi: note numbers (fractional ones are rounded). span 4 = a hand over five frets (e.g. frets 1 to 5).
inline bool FretboardPlayable(const float *midi, int n, int span = 4, int maxFret = 22) {
    using namespace fretboard_detail;
    if (n <= 1) return n == 1 ? (std::lround(midi[0]) >= kOpen[0] && std::lround(midi[0]) <= kOpen[kStrings - 1] + maxFret) : true;
    if (n > kStrings) return false;
    int notes[kStrings];
    for (int i = 0; i < n; i++) notes[i] = (int)std::lround(midi[i]);
    for (int lo = 1; lo + span <= maxFret + span; lo++) { // hand position: lowest fretted fret
        bool used[kStrings] = {};
        if (Assign(notes, n, 0, used, lo, span, maxFret)) return true;
    }
    return false;
}

inline float HzToMidi(float hz) { return 69.0f + 12.0f * std::log2(hz / 440.0f); }

} // namespace bkshepherd
