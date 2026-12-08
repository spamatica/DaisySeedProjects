// poly_pitch_tracker.h
//
// Polyphonic pitch tracker for guitar chords (up to six notes) from a normal mono pickup signal.
//
// Status: experimental, used only by the bench (tests/host/run_poly_tracking.sh); it was tried in Guitar FM and its
// CPU peaks were too high there. On tests/host/run_poly_tracking.sh it is level independent and
// reports notes 20-25 ms sooner than the GuitarFM tracker, but it is less precise (87% of its notes right on a real
// recording against GuitarFM's 97%); giving it more time does not change that (see the bench README).
//
// Worth reusing in other trackers, a monophonic one included (the chord search itself is not: one note at a time is
// cheaper and better found in the time domain, e.g. YIN): the front end in Push(), that is the gate on the measured
// noise floor (works at any input level), the pick detector (energy of the differentiated signal, 3 ms against 60 ms:
// one event per pick, not one per period of a steady note), the mute detector (a sharp drop of a fast envelope), and
// the window that grows from the last pick and is analysed as soon as it holds `periods` periods of a pitch.
//
// The signal is band-limited and decimated to 12 kHz. Every 4 ms the last stretch since the most recent pick (at most
// 2048 samples, 170 ms) is windowed and transformed; the peaks of the spectrum are found and notes are taken one at a
// time by harmonic summation (the candidate whose partials, inharmonicity allowed for, add up to the most), each note
// removing its share of the partials before the next is looked for (Klapuri's estimate-and-cancel).
//
// What it does differently from the GuitarFM tracker it grew out of (measure with tests/host/run_poly_tracking.sh):
//  * Level independent: the gate, the pick detector and the peak threshold follow the measured noise floor and the
//    spectrum's own maximum, so it works at the pedal's normal input level (about -37 dBFS peaks) and when hot.
//  * A pitch is allowed as soon as the window holds kPeriods of its periods, so high notes are reported after about
//    20 ms instead of waiting for the low strings' resolution; a candidate whose half or third is an unexplained peak
//    too low to resolve yet is deferred (it is probably a partial of a low note that is still building up).
//  * Spectral smoothness: a taken note removes only the smooth part of each partial (the partial limited to the mean
//    of its neighbours), so a note an octave or a twelfth above another one keeps what it adds and can be found.
//  * A sharp drop in level (a mute) restarts the window like a pick, so released notes go quickly.
//
// Cost: one 2048-point real FFT and a peak/candidate search every 4 ms. Memory: about 30 KB (ring, FFT buffers).
// Single-threaded; Process() runs the analysis inline when it is due (for the pedal it can be staged later).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__arm__) && !defined(POLY_TRACKER_SHYFFT)
#include "STFT/cmsis_fft.h"
#else
#include "STFT/shy_fft.h"
#endif

namespace bkshepherd {

class PolyPitchTracker {
  public:
    static constexpr int kMaxNotes = 6;
    static constexpr int kDec = 4; // 48 kHz -> 12 kHz
    static constexpr int kLog2N = 11, kN = 1 << kLog2N;
    static constexpr int kMaxPeaks = 64;
    static constexpr int kMaxHarm = 10;     // partials in the salience
    static constexpr int kMaxAllHarm = 64;  // partials cancelled (up to topHz)

    struct Config {
        float hopMs = 4.0f;          // analysis interval
        float minWinMs = 20.0f;      // shortest window analysed after a pick
        float periods = 3.0f;        // a pitch needs this many periods in the window
        float fMin = 75.0f, fMax = 1400.0f;
        float topHz = 4000.0f;       // highest partial looked at
        float peakRelDb = -40.0f;    // peaks below the spectrum's maximum by more than this are ignored
        float harmTol = 0.025f;      // partial search tolerance, relative
        float inharm = 6e-5f;        // inharmonicity assumed for the partial positions
        float noteRel = 0.30f;       // a new note needs this fraction of the strongest note's salience
        float keepRel = 0.10f;       // a sounding note is kept down to this fraction
        bool smooth = true;          // spectral-smoothness subtraction (false: a taken note removes its partials)
        bool deferLow = true;        // defer candidates that may be partials of an unresolved low note
        int confirm = 3;             // analyses a new note must be seen in before it is reported
        int release = 10;            // analyses a note may be missed before it goes (40 ms: shorter made the notes flicker)
        float gateOpenDb = 12.0f;    // the gate opens this far above the noise floor ...
        float gateCloseDb = 6.0f;    // ... and closes below this
        float muteDropDb = 15.0f;    // a level drop this large within ~25 ms counts as a mute
        float onsetRatio = 2.0f;     // pick detector: rise of the differentiated signal's RMS (3 ms against 60 ms)
        float onsetHoldMs = 40.0f;
        float fundHz = 150.0f;       // candidates above this need a fundamental ...
        float fundRel = 0.0f;        // ... of at least this fraction of their strongest partial (compressed; 0 = off: it cost more than it gained)
        bool background = true;      // learn the background spectrum (hum, buzz) while the gate is closed
        float bgMarginDb = 6.0f;     // peaks must stand this far above it
        float birthMs = 200.0f;      // new notes start easily this soon after a pick (0 = any time) ...
        int lateConfirm = 25;        // ... later only when seen in this many analyses in a row (0 = never)
        float harmMin = 0.0f;        // the notes found must explain this share of the peaks' energy, else it is noise (0 = off: no measurable effect)
    };

    void Init(float sampleRate) { Init(sampleRate, Config()); }

    void Init(float sampleRate, const Config &c) {
        cfg_ = c;
        sr_ = sampleRate;
        fs_ = sampleRate / (float)kDec;
        // 4th-order Butterworth low pass at 2.6 kHz (anti-alias for the decimation), two biquads
        lp_[0].SetLowpass(2600.0f, 0.5412f, sampleRate);
        lp_[1].SetLowpass(2600.0f, 1.3066f, sampleRate);
        hpA_ = std::exp(-2.0f * (float)M_PI * 60.0f / sampleRate);
        hp1x_ = hp1y_ = hp2x_ = hp2y_ = 0.0f;
        dec_ = 0;
        std::memset(ring_, 0, sizeof(ring_));
        wpos_ = 0;
        count_ = 0;
        eventAt_ = 0;
        lastAnalysis_ = 0;
        hop_ = (uint32_t)(c.hopMs * 0.001f * fs_ + 0.5f);
        minWin_ = (int)(c.minWinMs * 0.001f * fs_);
        // level followers at 12 kHz
        env_ = floor_ = 1e-3f; // start at -60 dBFS: the envelope decays to the real noise and the floor follows it down
        envAtt_ = Coef(0.5f), envRel_ = Coef(60.0f), envFastRel_ = Coef(12.0f);
        envFast_ = 1e-3f;
        floorRise_ = std::pow(10.0f, 3.0f / 20.0f / fs_); // the floor creeps up by 3 dB/s
        gate_ = false;
        gateHold_ = 0;
        dPrev_ = 0.0f, dFast_ = 0.0f, dSlow_ = 0.0f;
        dFastAtt_ = Coef(3.0f), dFastRel_ = 0.0f, dSlowC_ = Coef(60.0f);
        onsetHold_ = 0;
        onsetHoldLen_ = (int)(c.onsetHoldMs * 0.001f * fs_);
        for (float &e : envHist_) e = 0.0f;
        envHistPos_ = 0;
        for (int k = 0; k < kN; k++) hann_[k] = 0.5f - 0.5f * std::cos(2.0f * (float)M_PI * (float)k / (float)(kN - 1));
        fft_.Init();
        for (int h = 0; h <= kMaxAllHarm; h++) hfac_[h] = (float)h * std::sqrt(1.0f + c.inharm * (float)(h * h));
        for (int h = 1; h <= kMaxHarm; h++) hw_[h] = 1.0f / (1.0f + 0.1f * (float)(h - 1));
        stage_ = 0;
        bgInit_ = false;
        bgMargin_ = Db(c.bgMarginDb);
        lastBg_ = gateClosedAt_ = 0;
        Clear();
    }

    // 48 kHz mono input.
    void Process(const float *in, size_t n) {
        for (size_t i = 0; i < n; i++) {
            // hum high pass (two one-poles at 60 Hz), anti-alias low pass, every 4th sample
            const float x = in[i];
            const float h1 = hpA_ * (hp1y_ + x - hp1x_);
            hp1x_ = x, hp1y_ = h1;
            const float h2 = hpA_ * (hp2y_ + h1 - hp2x_);
            hp2x_ = h1, hp2y_ = h2;
            const float y = lp_[1].Process(lp_[0].Process(h2));
            if (++dec_ < kDec) continue;
            dec_ = 0;
            Push(y);
        }
    }

    // The notes currently reported: frequencies (Hz) and weights (0..1, salience relative to the strongest note).
    int Notes(float *hz, float *weight, int max) const {
        int k = 0;
        for (int v = 0; v < kMaxNotes && k < max; v++)
            if (note_[v].on) {
                hz[k] = note_[v].f;
                if (weight) weight[k] = note_[v].w;
                k++;
            }
        return k;
    }
    bool Gate() const { return gate_; }
    // Count of picks seen so far (compare with an earlier value to see a new pick).
    uint32_t Picks() const { return picks_; }
    // Count of finished analyses (the notes only change when it does).
    uint32_t Analyses() const { return analyses_; }

  private:
    struct Biquad {
        float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        void SetLowpass(float fc, float q, float fs) {
            const float w = 2.0f * (float)M_PI * fc / fs, cw = std::cos(w), al = std::sin(w) / (2.0f * q), a0 = 1.0f + al;
            b0 = (1.0f - cw) * 0.5f / a0, b1 = (1.0f - cw) / a0, b2 = b0, a1 = -2.0f * cw / a0, a2 = (1.0f - al) / a0;
            z1 = z2 = 0.0f;
        }
        float Process(float x) { // transposed direct form II
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    struct NoteSlot {
        bool on = false;
        float f = 0, w = 0;
        int miss = 0;
    };
    struct Pending {
        float f = 0;
        int n = 0;
        bool seen = false;
    };

    float Coef(float ms) const { return 1.0f - std::exp(-1.0f / (ms * 0.001f * fs_)); }

    void Clear() {
        for (auto &n : note_) n = NoteSlot();
        for (auto &p : pend_) p = Pending();
    }

    void Push(float y) {
        ring_[wpos_] = y;
        wpos_ = (wpos_ + 1) & (kN - 1);
        count_++;
        // level, noise floor, gate
        const float a = std::fabs(y);
        env_ += (a > env_ ? envAtt_ : envRel_) * (a - env_);
        envFast_ += (a > envFast_ ? envAtt_ : envFastRel_) * (a - envFast_);
        if (env_ < floor_) floor_ = env_ > 1e-6f ? env_ : 1e-6f;
        else floor_ *= floorRise_;
        const float open = floor_ * Db(cfg_.gateOpenDb), close = floor_ * Db(cfg_.gateCloseDb);
        bool event = false;
        if (!gate_) {
            if (env_ > open && env_ > 3e-5f) {
                gate_ = true;
                gateHold_ = 0;
                event = true;
            }
        } else if (env_ < close || env_ < 2e-5f) {
            if (++gateHold_ > (int)(0.02f * fs_)) gate_ = false;
        } else gateHold_ = 0;
        // pick detector: the energy of the differentiated signal (the pick's click is broadband) over the last ~3 ms
        // against its mean over the last ~60 ms. Both are means of the same quantity, so a steady note gives a ratio of 1
        // (comparing a peak follower with a mean, as before, fired on every steady note).
        const float d = y - dPrev_;
        dPrev_ = y;
        dFast_ += dFastAtt_ * (d * d - dFast_);
        dSlow_ += dSlowC_ * (d * d - dSlow_);
        if (onsetHold_ > 0) onsetHold_--;
        else if (gate_ && dFast_ > cfg_.onsetRatio * cfg_.onsetRatio * dSlow_) event = true;
        if (event) {
            eventAt_ = count_;
            pickAt_ = count_;
            onsetHold_ = onsetHoldLen_;
            picks_++;
        }
        if (!gate_) {
            stage_ = 0;
            if (AnyOn()) Clear();
            // learn the background (hum, buzz) once per window while nothing is played
            if (cfg_.background && count_ - lastBg_ >= (uint32_t)kN && count_ - gateClosedAt_ >= (uint32_t)kN) {
                lastBg_ = count_;
                LearnBackground();
            }
            return;
        }
        gateClosedAt_ = count_;
        if (stage_ > 0 && count_ - stageAt_ >= (uint32_t)kStageGap) {
            stageAt_ = count_;
            if (stage_ == 1) {
                StagePeaks();
                stage_ = 2;
            } else {
                StageNotes();
                stage_ = 0;
            }
            return;
        }
        if (stage_ == 0 && count_ - lastAnalysis_ >= hop_) {
            lastAnalysis_ = count_;
            // a sharp drop in level restarts the window like a pick (a mute)
            envHist_[envHistPos_] = envFast_;
            envHistPos_ = (envHistPos_ + 1) % kEnvHist;
            const float old = envHist_[envHistPos_]; // the oldest, about kEnvHist hops ago
            if (old > 0.0f && envFast_ < old * Db(-cfg_.muteDropDb) && count_ - eventAt_ > (uint32_t)(kEnvHist * hop_)) eventAt_ = count_ - (uint32_t)minWin_;
            if (StageTransform()) {
                stage_ = 1;
                stageAt_ = count_;
            }
        }
    }
    static float Db(float db) { return std::pow(10.0f, db / 20.0f); }
    bool AnyOn() const {
        for (auto &n : note_)
            if (n.on) return true;
        return false;
    }

    // nearest peak to f within the tolerance, or -1 (peaks sorted by frequency)
    int Find(float f) const {
        float tol = f * cfg_.harmTol;
        if (tol < binHz_) tol = binHz_;
        // first peak >= f - tol: from the table of the first peak in each bin, then a short scan
        const float lo_f = f - tol;
        int bin = (int)(lo_f * invBinHz_);
        if (bin < 0) bin = 0;
        if (bin > kTop_ + 1) return -1;
        int lo = firstPeak_[bin];
        while (lo < np_ && pf_[lo] < lo_f) lo++;
        int best = -1;
        float bd = tol;
        for (int i = lo; i < np_ && pf_[i] <= f + tol; i++) {
            const float d = std::fabs(pf_[i] - f);
            if (d <= bd) bd = d, best = i;
        }
        return best;
    }
    float Partial(float f0, int h) const { return f0 * hfac_[h]; } // h * sqrt(1 + B h^2), from a table

    // Harmonic sum of candidate f0 over the residual peaks. Fills idx[] with the matched peak of each partial.
    // The peak of each partial of candidate c (-1: none), looked up once per analysis: only the residuals change
    // between the rounds of estimate-and-cancel.
    void LocatePartials(int c) {
        const float f0 = cand_[c];
        int nh = 0;
        for (int h = 1; h <= kMaxHarm; h++) {
            const float fh = Partial(f0, h);
            if (fh > cfg_.topHz) break;
            candIdx_[c][h - 1] = (int16_t)Find(fh);
            nh = h;
        }
        candNh_[c] = (uint8_t)nh;
    }

    // Harmonic sum of candidate c over the residual peaks; raw: the sum before the checks below (an upper bound of the
    // salience from now on, as the residuals only shrink).
    float Salience(int c, float &raw) const {
        const float f0 = cand_[c];
        const int16_t *idx = candIdx_[c];
        float s = 0.0f, odd = 0.0f, mx = 0.0f, h1 = 0.0f;
        int lowHits = 0;
        for (int h = 1; h <= candNh_[c]; h++) {
            const int ix = idx[h - 1];
            if (ix < 0) continue;
            const float r = res_[ix];
            if (r <= 0.0f) continue;
            s += r * hw_[h];
            if (h & 1) odd = std::fmax(odd, r);
            if (h == 1) h1 = r;
            mx = std::fmax(mx, r);
            if (h <= 4) lowHits++;
        }
        raw = s;
        // needs two of its first four partials, and real odd partials (else it is a sub-octave of a real note)
        if (lowHits < 2 || odd < 0.2f * mx) return 0.0f;
        // above the low strings a guitar note has a clear fundamental: without one it is a virtual root of other notes
        if (f0 > cfg_.fundHz && h1 < cfg_.fundRel * mx) return 0.0f;
        return s;
    }

    // magnitude spectrum of the last L samples into mag_[0..kTop+1]; returns kTop
    int Spectrum(int L) {
        const float step = (float)(kN - 1) / (float)(L > 1 ? L - 1 : 1);
        const int start = (int)((wpos_ - (uint32_t)L) & (kN - 1));
        for (int i = 0; i < L; i++) buf_[i] = ring_[(start + i) & (kN - 1)] * hann_[(int)((float)i * step + 0.5f)];
        for (int i = L; i < kN; i++) buf_[i] = 0.0f;
        fft_.Direct(buf_, spec_);
        binHz_ = fs_ / (float)kN;
        const int kTop = (int)(cfg_.topHz / binHz_) + 1;
        const float norm = 4.0f / (float)L;
        for (int k = 0; k <= kTop + 1 && k < kN / 2; k++) {
            const float re = spec_[k], im = k ? spec_[kN / 2 + k] : 0.0f;
            mag_[k] = std::sqrt(re * re + im * im) * norm;
        }
        return kTop;
    }

    void LearnBackground() {
        const int kTop = Spectrum(kN);
        for (int k = 0; k <= kTop + 1; k++) {
            // follows the level up slowly and down quickly, smeared over +-2 bins (the window of a short analysis is wider)
            float m = 0.0f;
            for (int j = k - 2; j <= k + 2; j++)
                if (j >= 0 && j <= kTop + 1) m = std::fmax(m, mag_[j]);
            bg_[k] = bgInit_ ? (m > bg_[k] ? bg_[k] + 0.25f * (m - bg_[k]) : m) : m;
        }
        bgInit_ = true;
    }

    // The analysis runs in three stages, kStageGap samples apart (1 ms: one audio block of the pedal each), so no
    // block carries all of it: the transform, then the peaks and candidates, then the notes.
    bool StageTransform() {
        const uint32_t since = count_ - eventAt_;
        if ((int)since < minWin_) return false;
        L_ = since > (uint32_t)kN ? kN : (int)since;
        kTop_ = Spectrum(L_); // the last L samples, Hann stretched over L, zero padded to N
        return true;
    }

    void StagePeaks() {
        const int L = L_, kTop = kTop_;
        float mx = 0.0f;
        for (int k = 3; k <= kTop + 1; k++)
            if (mag_[k] > mx) mx = mag_[k];
        // peaks above the threshold, interpolated on the log magnitude
        const float thr = std::fmax(mx * Db(cfg_.peakRelDb), 1e-7f);
        np_ = 0;
        const int kLo = (int)(0.8f * cfg_.fMin / binHz_);
        for (int k = kLo > 1 ? kLo : 1; k < kTop; k++) {
            const float m = mag_[k];
            if (m < thr || m <= mag_[k - 1] || m < mag_[k + 1]) continue;
            if (bgInit_ && m < bg_[k] * bgMargin_) continue; // hum, buzz
            const float al = std::log(mag_[k - 1] + 1e-12f), be = std::log(m), ga = std::log(mag_[k + 1] + 1e-12f);
            const float den = al - 2.0f * be + ga;
            float p = den != 0.0f ? 0.5f * (al - ga) / den : 0.0f;
            p = p > 0.5f ? 0.5f : (p < -0.5f ? -0.5f : p);
            if (np_ == kMaxPeaks) { // full: replace the weakest if this one is stronger
                int wk = 0;
                for (int i = 1; i < np_; i++)
                    if (pa_[i] < pa_[wk]) wk = i;
                if (pa_[wk] >= m) continue;
                for (int i = wk; i < np_ - 1; i++) pf_[i] = pf_[i + 1], pa_[i] = pa_[i + 1];
                np_--;
            }
            pf_[np_] = ((float)k + p) * binHz_;
            pa_[np_] = m;
            np_++;
        }
        for (int i = 0; i < np_; i++) res_[i] = std::sqrt(pa_[i]); // compressed, so weak strings count
        // firstPeak_[b]: the first peak at or above the start of bin b (for Find)
        invBinHz_ = 1.0f / binHz_;
        for (int b = 0, i = 0; b <= kTop + 1; b++) {
            const float edge = (float)b * binHz_;
            while (i < np_ && pf_[i] < edge) i++;
            firstPeak_[b] = (uint8_t)i;
        }
        // lowest pitch the window resolves
        const float fRes = cfg_.periods * fs_ / (float)L;
        // candidates: each peak as partial 1, 2 or 3
        // (sorted, then those within 1% of the one kept before them dropped: comparing all pairs cost too much)
        int nc = 0;
        for (int i = 0; i < np_; i++)
            for (int d = 1; d <= 3; d++) {
                const float f0 = pf_[i] / (float)d;
                if (f0 < cfg_.fMin || f0 > cfg_.fMax) continue; // below fRes too: see the estimate-and-cancel loop
                cand_[nc++] = f0;
            }
        std::sort(cand_, cand_ + nc);
        int kept = 0;
        for (int c = 0; c < nc; c++)
            if (kept == 0 || cand_[c] - cand_[kept - 1] >= 0.01f * cand_[c]) cand_[kept++] = cand_[c];
        nc_ = nc = kept;
        fRes_ = fRes;
        for (int c = 0; c < nc; c++) LocatePartials(c);
    }

    void StageNotes() {
        const int nc = nc_;
        const float fRes = fRes_;
        // estimate and cancel (expl_[i]: peak i is a partial of a taken note, for the harmonicity check)
        for (int i = 0; i < np_; i++) expl_[i] = false;
        int nn = 0;
        float first = 0.0f;
        float nf[kMaxNotes], ns[kMaxNotes];
        bool hid[kMaxNotes];
        bool taken[kMaxCand] = {};
        int bestIdx[kMaxHarm];
        // Lazy greedy: sal[c] is the candidate's salience while fresh[c] (computed since the last cancel); ub[c], its raw
        // sum when last computed, bounds it from above from then on (the residuals only shrink). The candidate with the
        // highest of these is the best one once its value is fresh, so after a cancel only the leading candidates are
        // computed again, not all of them. Same choice as computing all every round.
        float sal[kMaxCand], ub[kMaxCand];
        bool fresh[kMaxCand];
        for (int c = 0; c < nc; c++) sal[c] = Salience(c, ub[c]), fresh[c] = true;
        for (int iter = 0; nn < kMaxNotes && iter < kMaxIter; iter++) { // bounded: the pedal's audio block must stay short
            int best = -1, bestNh = 0;
            float bs = 0.0f;
            for (;;) {
                int top = -1;
                float tk = 0.0f;
                for (int c = 0; c < nc; c++) {
                    if (taken[c]) continue;
                    const float k = fresh[c] ? sal[c] : ub[c];
                    if (k > tk) tk = k, top = c;
                }
                if (top < 0) break;
                if (fresh[top]) {
                    best = top, bs = tk;
                    break;
                }
                sal[top] = Salience(top, ub[top]);
                fresh[top] = true;
            }
            if (best < 0) break;
            bestNh = candNh_[best];
            for (int h = 0; h < bestNh; h++) bestIdx[h] = candIdx_[best][h];
            taken[best] = true;
            if (nn == 0) first = bs;
            if (bs < cfg_.keepRel * first) break;
            const float f0 = cand_[best];
            // too close to a note already taken (the same note via another candidate)
            bool near = false;
            for (int n = 0; n < nn && !near; n++) near = std::fabs(std::log2(f0 / nf[n])) < 0.5f / 12.0f;
            if (near) continue;
            // a partial of a low note that the window cannot resolve yet? defer
            if (cfg_.deferLow && bestIdx[0] >= 0) {
                bool defer = false;
                for (int d = 2; d <= 3 && !defer; d++) {
                    const float fs = f0 / (float)d;
                    if (fs >= fRes || fs < 0.8f * cfg_.fMin) continue;
                    const int ix = Find(fs);
                    defer = ix >= 0 && res_[ix] > 0.3f * res_[bestIdx[0]];
                }
                if (defer) continue;
            }
            const bool strong = bs >= cfg_.noteRel * first;
            if (!strong && !Held(f0)) continue; // weak: only keeps a note already sounding
            // pitch from the first partials, inharmonicity removed
            float fa = 0.0f, fw = 0.0f;
            for (int h = 1; h <= 4 && h <= bestNh; h++) {
                const int ix = bestIdx[h - 1];
                if (ix < 0) continue;
                fa += pa_[ix] * pf_[ix] / hfac_[h];
                fw += pa_[ix];
            }
            nf[nn] = fw > 0.0f ? fa / fw : f0;
            ns[nn] = bs;
            // A note below what the window resolves still takes (and cancels) its partials, so they do not turn into
            // notes of their own, but it is only reported once the window is long enough to be sure of its pitch.
            hid[nn] = f0 < fRes;
            nn++;
            // cancel: remove the note's share of each of its partials up to topHz (not only those in the salience,
            // or its upper partials would make up harmonic series of their own)
            int pix[kMaxAllHarm];
            float r[kMaxAllHarm];
            int nAll = 0;
            for (int h = 1; h <= kMaxAllHarm; h++) {
                const float fh = Partial(nf[nn - 1], h);
                if (fh > cfg_.topHz) break;
                pix[nAll] = Find(fh);
                r[nAll] = pix[nAll] >= 0 ? res_[pix[nAll]] : 0.0f;
                nAll++;
            }
            for (int h = 0; h < nAll; h++) {
                const int ix = pix[h];
                if (ix < 0) continue;
                expl_[ix] = true;
                float take = r[h];
                if (cfg_.smooth && h > 0) {
                    const float nb = (r[h - 1] + r[h] + (h + 1 < nAll ? r[h + 1] : r[h])) / 3.0f;
                    if (nb < take) take = nb;
                }
                res_[ix] -= take;
                if (res_[ix] < 0.0f) res_[ix] = 0.0f;
            }
            for (int c = 0; c < nc; c++) fresh[c] = false;
        }
        // harmonicity: noise (string squeak, a mute, finger noise) has peaks everywhere, and the notes taken from it
        // explain little of their energy; then report no new notes from this analysis
        float eTot = 0.0f, eExp = 0.0f;
        for (int i = 0; i < np_; i++) {
            eTot += pa_[i] * pa_[i];
            if (expl_[i]) eExp += pa_[i] * pa_[i];
        }
        const bool noise = eTot > 0.0f && eExp < cfg_.harmMin * eTot;
        Track(nf, ns, hid, noise ? 0 : nn, fRes, nn);
        analyses_++;
    }

    bool Held(float f) const {
        for (auto &n : note_)
            if (n.on && std::fabs(std::log2(f / n.f)) < 0.6f / 12.0f) return true;
        return false;
    }

    // Detections -> reported notes: confirm new ones, keep or release the sounding ones.
    // nn: the notes that may start or keep notes; nAll >= nn: also those that may only keep notes going
    void Track(const float *nf, const float *ns, const bool *hid, int nn, float fRes, int nAll) {
        const bool early = cfg_.birthMs <= 0.0f || (float)(count_ - pickAt_) < cfg_.birthMs * 0.001f * fs_;
        const bool births = early || cfg_.lateConfirm > 0;
        const int need = early ? cfg_.confirm : cfg_.lateConfirm;
        bool used[kMaxNotes] = {};
        const float s0 = nAll > 0 ? ns[0] : 1.0f;
        for (auto &v : note_) {
            if (!v.on) continue;
            int hit = -1;
            float bd = 0.6f / 12.0f;
            for (int n = 0; n < nAll; n++) {
                if (used[n]) continue;
                const float d = std::fabs(std::log2(nf[n] / v.f));
                if (d < bd) bd = d, hit = n;
            }
            if (hit >= 0) {
                used[hit] = true;
                v.f = nf[hit];
                v.w = std::fmin(1.0f, ns[hit] / s0);
                v.miss = 0;
            } else if (++v.miss > (v.f >= fRes ? cfg_.release : 2 * cfg_.release)) v.on = false; // low notes get longer in short windows
        }
        for (auto &p : pend_) p.seen = false;
        for (int n = 0; n < (births ? nn : 0); n++) {
            if (used[n] || hid[n]) continue;
            int slot = -1, empty = -1;
            for (int q = 0; q < kMaxNotes; q++) {
                if (pend_[q].n == 0) {
                    if (empty < 0) empty = q;
                    continue;
                }
                if (!pend_[q].seen && std::fabs(std::log2(nf[n] / pend_[q].f)) < 0.6f / 12.0f) {
                    slot = q;
                    break;
                }
            }
            if (slot < 0) {
                if (empty < 0) continue;
                slot = empty;
            }
            Pending &p = pend_[slot];
            p.f = nf[n];
            p.seen = true;
            if (++p.n >= need) {
                p.n = 0;
                const float w = std::fmin(1.0f, ns[n] / s0);
                int free = -1;
                for (int q = 0; q < kMaxNotes && free < 0; q++)
                    if (!note_[q].on) free = q;
                if (free < 0) { // all taken: replace the note missed most, or the weakest one if it is weaker than this
                    float worst = 1e9f;
                    for (int q = 0; q < kMaxNotes; q++) {
                        const float score = note_[q].w - (float)note_[q].miss;
                        if (score < worst) worst = score, free = q;
                    }
                    if (note_[free].miss == 0 && note_[free].w >= w) free = -1;
                }
                if (free >= 0) note_[free] = NoteSlot{true, nf[n], w, 0};
            }
        }
        for (auto &p : pend_)
            if (!p.seen) p.n = 0;
    }

    static constexpr int kMaxCand = kMaxPeaks * 3;
    static constexpr int kEnvHist = 6;

    Config cfg_;
    float sr_ = 48000.0f, fs_ = 12000.0f, binHz_ = 12000.0f / kN;
    Biquad lp_[2];
    float hpA_ = 0, hp1x_ = 0, hp1y_ = 0, hp2x_ = 0, hp2y_ = 0;
    int dec_ = 0;
    float ring_[kN];
    uint32_t wpos_ = 0, count_ = 0, eventAt_ = 0, lastAnalysis_ = 0, hop_ = 48, picks_ = 0;
    int minWin_ = 240;
    float env_ = 0, floor_ = 1e-4f, envAtt_ = 0, envRel_ = 0, floorRise_ = 1, envFast_ = 0, envFastRel_ = 0;
    bool gate_ = false;
    int gateHold_ = 0;
    float dPrev_ = 0, dFast_ = 0, dSlow_ = 0, dFastAtt_ = 0, dFastRel_ = 0, dSlowC_ = 0;
    int onsetHold_ = 0, onsetHoldLen_ = 0;
    float envHist_[kEnvHist];
    int envHistPos_ = 0;
    float hann_[kN];
    float bg_[kN / 2 + 2];
    bool bgInit_ = false;
    float bgMargin_ = 2.0f;
    uint32_t lastBg_ = 0, gateClosedAt_ = 0, pickAt_ = 0;
    float buf_[kN], spec_[kN], mag_[kN / 2 + 2];
#if defined(__arm__) && !defined(POLY_TRACKER_SHYFFT)
    soundmath::CmsisRealFft<kN> fft_;
#else
    ShyFFT<float, kN, RotationPhasor> fft_;
#endif
    int np_ = 0;
    float pf_[kMaxPeaks], pa_[kMaxPeaks], res_[kMaxPeaks];
    bool expl_[kMaxPeaks];
    float hfac_[kMaxAllHarm + 1];
    float hw_[kMaxHarm + 1];
    uint8_t firstPeak_[kN / 2 + 2];
    float invBinHz_ = kN / 12000.0f;
    int16_t candIdx_[kMaxPeaks * 3][kMaxHarm];
    uint8_t candNh_[kMaxPeaks * 3];
    int stage_ = 0, L_ = kN, kTop_ = 0, nc_ = 0;
    uint32_t stageAt_ = 0, analyses_ = 0;
    float fRes_ = 0.0f;
    static constexpr int kStageGap = 12; // 1 ms at 12 kHz
    static constexpr int kMaxIter = 16;
    float cand_[kMaxCand];
    NoteSlot note_[kMaxNotes];
    Pending pend_[kMaxNotes];
};

} // namespace bkshepherd
