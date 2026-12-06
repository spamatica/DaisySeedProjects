// Tests of the left footswitch and left LED of the VeePedalDude ports:
// - the reverbs (Freeze parameter): Freeze is on while the left button is held and goes back to its
//   previous state on release (also when Freeze was already on from the menu);
// - the modulation effects: tap tempo (SetTempo) sets their rate (Phosphor: Sweep) to that tempo;
// - the left LED (led_id 1) follows the modulation: its brightness swells between dim (20%) and full at the
//   modulation rate (count the swells over a few seconds) while the effect is on, and is off while bypassed.
#include "VeePedalDude/cemetery_verb_module.h"
#include "VeePedalDude/dying_light_module.h"
#include "VeePedalDude/guitar_fm_module.h"
#include "VeePedalDude/jetstream_module.h"
#include "VeePedalDude/knot_phaser_module.h"
#include "VeePedalDude/mobius_phaser_module.h"
#include "VeePedalDude/phosphor_module.h"
#include "VeePedalDude/saturn_mod_module.h"
#include "VeePedalDude/saturn_verb_module.h"
#include "VeePedalDude/void_choir_module.h"
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>
using namespace bkshepherd;

static int fails = 0;
static void check(bool ok, const char *what) {
    fails += !ok;
    std::printf("  %-100s %s\n", what, ok ? "OK" : "FAILED");
}

static constexpr float kSr = 48000.0f;
static constexpr size_t kBlock = 48;

// swells of the left LED over the given time (it rises above 0.8 after having been below 0.4), with a
// quiet input; lo/hi: the dimmest and brightest it got
struct Swells {
    int n = 0;
    float lo = 2.0f, hi = -1.0f;
};
static Swells CountSwells(BaseEffectModule &m, float seconds) {
    std::vector<float> in(kBlock, 0.0f), l(kBlock), r(kBlock);
    Swells s;
    bool armed = m.GetBrightnessForLED(1) < 0.4f;
    for (size_t done = 0; done < (size_t)(seconds * kSr); done += kBlock) {
        m.ProcessMonoBlock(in.data(), l.data(), r.data(), kBlock);
        const float b = m.GetBrightnessForLED(1);
        s.lo = fminf(s.lo, b);
        s.hi = fmaxf(s.hi, b);
        if (armed && b > 0.8f) {
            s.n++;
            armed = false;
        } else if (b < 0.4f) armed = true;
    }
    return s;
}

template <class M> static std::unique_ptr<M> Make() {
    auto m = std::make_unique<M>();
    m->Init(kSr);
    m->SetEnabled(true);
    return m;
}

template <class M> static void TestFreeze(const char *name, int freeze) {
    std::printf("%s: Freeze while the left button is held\n", name);
    auto m = Make<M>();
    char what[160];
    std::snprintf(what, sizeof what, "%s does not use the left footswitch for tap tempo", name);
    check(!m->AlternateFootswitchForTempo(), what);
    check(!m->GetParameterAsBool(freeze), "Freeze off by default");
    m->AlternateFootswitchPressed();
    check(m->GetParameterAsBool(freeze), "pressing the left button sets Freeze");
    m->AlternateFootswitchReleased();
    check(!m->GetParameterAsBool(freeze), "releasing it clears Freeze again");
    m->SetParameterAsBool(freeze, true);
    m->AlternateFootswitchPressed();
    m->AlternateFootswitchReleased();
    check(m->GetParameterAsBool(freeze), "Freeze set in the menu stays on after a press and release");
}

// the LED swells at hz (within one swell over the measured time) between 20% and full, and is off while
// bypassed
static void TestBlink(const char *name, BaseEffectModule &m, float hz) {
    const float seconds = fmaxf(4.0f, 6.0f / hz);
    const Swells s = CountSwells(m, seconds);
    const int want = (int)lroundf(hz * seconds);
    char what[160];
    std::snprintf(what, sizeof what, "%s: the left LED swells at %.2f Hz (%d in %.1f s, want %d +-1)", name, hz, s.n, seconds, want);
    check(std::abs(s.n - want) <= 1, what);
    std::snprintf(what, sizeof what, "%s: ... between dim and full (%.2f .. %.2f)", name, s.lo, s.hi);
    check(s.lo >= 0.199f && s.lo < 0.3f && s.hi > 0.95f && s.hi <= 1.0f, what);
    m.SetEnabled(false);
    std::snprintf(what, sizeof what, "%s: the left LED is off while bypassed", name);
    check(m.GetBrightnessForLED(1) == 0.0f, what);
    m.SetEnabled(true);
}

template <class M> static void TestTap(const char *name, void (*setup)(M &) = nullptr) {
    std::printf("%s: the left footswitch taps the tempo\n", name);
    auto m = Make<M>();
    if (setup) setup(*m);
    char what[160];
    std::snprintf(what, sizeof what, "%s uses the left footswitch for tap tempo", name);
    check(m->AlternateFootswitchForTempo(), what);
    m->SetTempo(120);
    TestBlink(name, *m, 2.0f); // 120 BPM: Rate at 2 Hz, the LED follows it
    m->SetTempo(75);
    TestBlink(name, *m, 1.25f);
}

int main() {
    // the reverbs keep Freeze on the left footswitch (Cemetery Delay: test_cemetery_delay)
    TestFreeze<CemeteryVerbModule>("CemeteryVrb", CemeteryVerbModule::FREEZE);
    TestFreeze<SaturnVerbModule>("Saturn Verb", SaturnVerbModule::FREEZE);

    // the modulation effects tap the tempo into their rate (Freeze, where they have one, is a menu parameter)
    TestTap<KnotPhaserModule>("Knot Phaser");
    TestTap<JetstreamModule>("Jetstream");
    TestTap<PhosphorModule>("Phosphor"); // into Sweep
    TestTap<DyingLightModule>("Dying Light", [](DyingLightModule &m) { // locked swarm, so the LED swells at Rate
        m.SetParameterAsMagnitude(DyingLightModule::COUPLING, 1.0f);
        m.SetParameterAsMagnitude(DyingLightModule::SPREAD, 0.0f);
        m.SetTempo(120);
        CountSwells(m, 4.0f); // the swarm starts scattered: let it lock first
    });
    TestTap<MobiusPhaserModule>("Mobius Phaser");
    TestTap<VoidChoirModule>("Void Choir");
    TestTap<GuitarFmModule>("Guitar FM");
    TestTap<SaturnModModule>("Saturn Mod");

    std::printf("LEDs at a Rate set in the menu\n");
    {
        auto m = Make<KnotPhaserModule>();
        m->SetParameterAsMagnitude(KnotPhaserModule::RATE, 0.5f); // 0.05 * 160^0.5 Hz
        TestBlink("Knot Phaser", *m, 0.05f * sqrtf(160.0f));
    }
    {
        // the swarm's average position: with full coupling and no spread the fireflies lock, and the LED
        // swells at Rate (1 Hz here: 0.03 * (5 / 0.03)^k)
        auto m = Make<DyingLightModule>();
        m->SetParameterAsMagnitude(DyingLightModule::COUPLING, 1.0f);
        m->SetParameterAsMagnitude(DyingLightModule::SPREAD, 0.0f);
        m->SetParameterAsMagnitude(DyingLightModule::RATE, logf(1.0f / 0.03f) / logf(5.0f / 0.03f));
        CountSwells(*m, 4.0f); // let the swarm lock
        TestBlink("Dying Light", *m, 1.0f);
    }
    {
        auto m = Make<JetstreamModule>();
        m->SetTempo(90); // Jetstream still follows a tempo from SetTempo (MIDI / global tempo)
        TestBlink("Jetstream", *m, 1.5f);
    }
    {
        auto m = Make<PhosphorModule>();
        m->SetParameterAsMagnitude(PhosphorModule::SWEEP, 0.0f); // Sweep off: the LED is steady on
        CountSwells(*m, 0.5f); // let the smoothed Sweep reach off
        const Swells s = CountSwells(*m, 4.0f);
        check(s.n == 0 && s.lo == 1.0f, "Phosphor: Sweep off, the left LED is steady on");
    }
    {
        auto m = Make<PhosphorModule>();
        m->SetParameterAsMagnitude(PhosphorModule::SWEEP, 1.0f); // 2 Hz
        TestBlink("Phosphor", *m, 2.0f);
    }

    if (fails) {
        std::printf("%d VEE FOOTSWITCH TESTS FAILED\n", fails);
        return 1;
    }
    std::printf("ALL VEE FOOTSWITCH TESTS PASSED\n");
    return 0;
}
