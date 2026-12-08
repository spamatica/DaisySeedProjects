// Polyphonic pitch-tracking bench: runs trackers over synthetic guitar scenarios (or a WAV file with a note list)
// and scores them. See tests/host/poly_tracking/README.md.
//
//   bench [--tracker a,b] [--scenario a,b] [--level -37,-25] [--dump DIR] [--write-wav DIR]
//   bench --wav FILE --labels CSV [--gain DB] [--tracker a,b] [--dump DIR] [--render DIR]
#include "guitar_synth.h"
#include "scoring.h"
#include "tracker.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

using namespace polybench;

std::vector<TrackerEntry> &polybench::Registry() {
    static std::vector<TrackerEntry> r;
    return r;
}

namespace {
constexpr float kSr = 48000.0f;
constexpr size_t kFrame = 48; // the pedal's block size: one tracker query per block

std::vector<std::string> Split(const std::string &s) {
    std::vector<std::string> v;
    std::stringstream ss(s);
    std::string x;
    while (std::getline(ss, x, ','))
        if (!x.empty()) v.push_back(x);
    return v;
}

bool Wanted(const std::vector<std::string> &list, const std::string &name) {
    if (list.empty()) return true;
    for (auto &x : list)
        if (x == name) return true;
    return false;
}

// ---- WAV in/out (PCM 16/24/32 or float 32, any channel count: the first channel is used) ----
uint32_t U32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t U16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }

bool ReadWav(const std::string &path, std::vector<float> &out, double &sr) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) || std::memcmp(d.data() + 8, "WAVE", 4)) return false;
    int fmt = 0, ch = 0, bits = 0;
    size_t p = 12;
    while (p + 8 <= d.size()) {
        const uint32_t len = U32(&d[p + 4]);
        if (!std::memcmp(&d[p], "fmt ", 4)) {
            fmt = U16(&d[p + 8]);
            ch = U16(&d[p + 10]);
            sr = U32(&d[p + 12]);
            bits = U16(&d[p + 22]);
            if (fmt == 0xFFFE) fmt = U16(&d[p + 32]); // WAVE_FORMAT_EXTENSIBLE: the sub-format
        } else if (!std::memcmp(&d[p], "data", 4)) {
            const size_t bps = (size_t)bits / 8, frame = bps * (size_t)ch;
            const size_t n = std::min((size_t)len, d.size() - p - 8) / frame;
            out.resize(n);
            for (size_t i = 0; i < n; i++) {
                const unsigned char *s = &d[p + 8 + i * frame];
                float v = 0;
                if (fmt == 3 && bits == 32) std::memcpy(&v, s, 4);
                else if (bits == 16) v = (int16_t)U16(s) / 32768.0f;
                else if (bits == 24) v = (float)((int32_t)((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24) >> 8) / 8388608.0f;
                else if (bits == 32) v = (float)(int32_t)U32(s) / 2147483648.0f;
                out[i] = v;
            }
            return true;
        }
        p += 8 + len + (len & 1);
    }
    return false;
}

void WriteWav(const std::string &path, const std::vector<float> &v, int sr) {
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t x) { f.write((const char *)&x, 4); };
    auto w16 = [&](uint16_t x) { f.write((const char *)&x, 2); };
    f.write("RIFF", 4);
    w32(36 + (uint32_t)v.size() * 4);
    f.write("WAVEfmt ", 8);
    w32(16), w16(3), w16(1), w32(sr), w32(sr * 4), w16(4), w16(32);
    f.write("data", 4);
    w32((uint32_t)v.size() * 4);
    f.write((const char *)v.data(), (std::streamsize)(v.size() * 4));
}

// Linear-interpolation resampling to 48 kHz (fine for upsampling 44.1 kHz recordings).
std::vector<float> Resample(const std::vector<float> &in, double sr) {
    if (std::fabs(sr - kSr) < 1.0) return in;
    const size_t n = (size_t)((double)in.size() * kSr / sr);
    std::vector<float> out(n);
    for (size_t i = 0; i < n; i++) {
        const double x = (double)i * sr / kSr;
        const size_t k = (size_t)x;
        const double fr = x - (double)k;
        out[i] = (float)(k + 1 < in.size() ? in[k] * (1.0 - fr) + in[k + 1] * fr : in[std::min(k, in.size() - 1)]);
    }
    return out;
}

// Note list: one note per line, "onset_s,offset_s,midi[,string]"; '#' starts a comment.
bool ReadLabels(const std::string &path, std::vector<Note> &notes) {
    std::ifstream f(path);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        auto c = Split(line);
        if (c.size() < 3) continue;
        notes.push_back(Note{std::stod(c[0]), std::stod(c[1]), std::stod(c[2]), c.size() > 3 ? std::stoi(c[3]) : 0, 1.0});
    }
    return true;
}

struct RunResult {
    Score score;
    double nsPerSample;
    std::vector<double> blockUs; // --block-times: each block's time, the least over the runs
};

int g_blockRuns = 0; // --block-times N: time each 48-sample block over N runs (the least of each, so the machine's
                     // own hiccups drop out) and report the slowest blocks: what makes the pedal's CPU peaks

// mean, 99.9th percentile and maximum of the block times
void PrintBlockTimes(std::vector<double> v) {
    if (v.empty()) return;
    std::sort(v.begin(), v.end());
    double m = 0;
    for (double x : v) m += x;
    std::printf("%-10s block time on this PC: mean %.2f us, p99.9 %.2f us, max %.2f us (%zu blocks)\n", "", m / (double)v.size(),
                v[std::min(v.size() - 1, (size_t)((double)v.size() * 0.999))], v.back(), v.size());
}

RunResult Run(const TrackerEntry &te, const std::vector<float> &audio, const std::vector<Note> &notes, const std::string &dump,
              const std::string &render = "") {
    auto tr = te.make();
    tr->Init(kSr);
    std::vector<Frame> frames;
    frames.reserve(audio.size() / kFrame + 1);
    float hz[16];
    double ns = 0;
    std::vector<float> rendered;
    bool hasOutput = !render.empty();
    for (size_t p = 0; p + kFrame <= audio.size(); p += kFrame) {
        const auto t0 = std::chrono::steady_clock::now();
        tr->Process(audio.data() + p, kFrame);
        ns += (double)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        if (hasOutput) {
            float o[kFrame];
            hasOutput = tr->Output(o, kFrame);
            rendered.insert(rendered.end(), o, o + kFrame);
        }
        const int k = tr->Notes(hz, 16);
        frames.push_back(Frame{(double)(p + kFrame) / kSr, std::vector<float>(hz, hz + k)});
    }
    if (hasOutput) WriteWav(render, rendered, (int)kSr);
    std::vector<double> blockUs;
    for (int r = 0; r < g_blockRuns; r++) {
        auto t2 = te.make();
        t2->Init(kSr);
        size_t b = 0;
        for (size_t p = 0; p + kFrame <= audio.size(); p += kFrame, b++) {
            const auto t0 = std::chrono::steady_clock::now();
            t2->Process(audio.data() + p, kFrame);
            const double us = (double)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count() * 1e-3;
            if (r == 0) blockUs.push_back(us);
            else blockUs[b] = std::min(blockUs[b], us);
            t2->Notes(hz, 16);
        }
    }
    if (!dump.empty()) {
        std::ofstream f(dump);
        f << "# t_s; true notes (midi); tracked notes (midi)\n";
        for (const Frame &fr : frames) {
            f << fr.t << ";";
            for (const Note &n : notes)
                if (n.on <= fr.t && fr.t < n.off) f << " " << n.MidiAt(fr.t);
            f << ";";
            for (float h : fr.hz) f << " " << HzMidi(h);
            f << "\n";
        }
    }
    return RunResult{ScoreRun(notes, frames), ns / (double)audio.size(), blockUs};
}

void Usage() {
    std::printf("usage: bench [--tracker a,b] [--scenario a,b] [--level -37,-25,-12] [--dump DIR] [--write-wav DIR]\n"
                "       bench --wav FILE --labels CSV [--gain DB] [--tracker a,b] [--dump DIR] [--render DIR]\n"
                "       (both: --block-times N  time each block, least of N runs, and report the slowest)\n"
                "       bench --list\n");
}
} // namespace

int main(int argc, char **argv) {
    std::vector<std::string> trackers, scenarios;
    std::vector<double> levels = {-37, -25, -12};
    std::string dumpDir, wavDir, wavIn, labelsIn, renderDir;
    double gainDb = 0;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                Usage();
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--tracker") trackers = Split(next());
        else if (a == "--scenario") scenarios = Split(next());
        else if (a == "--level") {
            levels.clear();
            for (auto &x : Split(next())) levels.push_back(std::stod(x));
        } else if (a == "--dump") dumpDir = next();
        else if (a == "--write-wav") wavDir = next();
        else if (a == "--wav") wavIn = next();
        else if (a == "--labels") labelsIn = next();
        else if (a == "--gain") gainDb = std::stod(next());
        else if (a == "--render") renderDir = next();
        else if (a == "--block-times") g_blockRuns = std::stoi(next());
        else if (a == "--list") {
            std::printf("trackers:\n");
            for (auto &t : Registry()) std::printf("  %-12s %s\n", t.name.c_str(), t.description.c_str());
            std::printf("scenarios:\n");
            for (auto &s : Suite()) std::printf("  %-10s %s\n", s.name.c_str(), s.description.c_str());
            return 0;
        } else {
            Usage();
            return 2;
        }
    }
    std::printf("%s", ""); // keep printf linked first for consistent output buffering
    // ---- a recording with a note list ----
    if (!wavIn.empty()) {
        std::vector<float> audio;
        double sr = 0;
        std::vector<Note> notes;
        if (!ReadWav(wavIn, audio, sr)) {
            std::fprintf(stderr, "cannot read %s (PCM 16/24/32 or float WAV)\n", wavIn.c_str());
            return 1;
        }
        if (labelsIn.empty() || !ReadLabels(labelsIn, notes)) {
            std::fprintf(stderr, "--wav needs --labels with onset,offset,midi lines\n");
            return 1;
        }
        audio = Resample(audio, sr);
        const float g = (float)std::pow(10.0, gainDb / 20.0);
        float pk = 0;
        for (float &x : audio) {
            x *= g;
            pk = std::max(pk, std::fabs(x));
        }
        std::printf("%s: %.1f s, %zu notes, peak %.1f dBFS after %+.1f dB gain\n\n", wavIn.c_str(), audio.size() / kSr, notes.size(),
                    20.0 * std::log10(pk + 1e-12), gainDb);
        PrintHeader();
        for (auto &te : Registry()) {
            if (!Wanted(trackers, te.name)) continue;
            const auto r = Run(te, audio, notes, dumpDir.empty() ? "" : dumpDir + "/" + te.name + "_wav.csv",
                               renderDir.empty() ? "" : renderDir + "/" + te.name + "_out.wav");
            PrintRow(te.name.c_str(), "wav", r.score);
            std::printf("%-10s cost on this PC: %.1f ns/sample\n", "", r.nsPerSample);
            PrintBlockTimes(r.blockUs);
        }
        return 0;
    }
    // ---- the synthetic suite ----
    RenderOptions ro;
    const auto suite = Suite();
    for (double lv : levels) {
        std::printf("\n=== input level: open E strum peaks at %.0f dBFS (the pedal's level readout shows about -37 for normal playing)\n", lv);
        PrintHeader();
        for (auto &te : Registry()) {
            if (!Wanted(trackers, te.name)) continue;
            Score total;
            double ns = 0, samples = 0;
            std::vector<double> blocks;
            for (size_t si = 0; si < suite.size(); si++) {
                const Scenario &sc = suite[si];
                if (!Wanted(scenarios, sc.name)) continue;
                const auto audio = Render(sc, std::pow(10.0, lv / 20.0), ro, 1000 + (uint32_t)si);
                if (!wavDir.empty()) WriteWav(wavDir + "/" + sc.name + "_" + std::to_string((int)lv) + ".wav", audio, (int)kSr);
                const std::string dump = dumpDir.empty() ? "" : dumpDir + "/" + te.name + "_" + sc.name + "_" + std::to_string((int)lv) + ".csv";
                const auto r = Run(te, audio, sc.notes, dump);
                PrintRow(te.name.c_str(), sc.name.c_str(), r.score);
                total.Add(r.score);
                ns += r.nsPerSample * (double)audio.size();
                blocks.insert(blocks.end(), r.blockUs.begin(), r.blockUs.end());
                samples += (double)audio.size();
            }
            PrintRow(te.name.c_str(), "ALL", total);
            std::printf("%-10s cost on this PC: %.1f ns/sample\n", "", ns / samples);
            PrintBlockTimes(blocks);
            std::printf("\n");
        }
    }
    return 0;
}
