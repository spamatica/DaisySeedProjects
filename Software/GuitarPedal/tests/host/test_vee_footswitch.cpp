// Tests of the left footswitch and left LED of the VeePedalDude ports:
// - an effect with a Freeze parameter: Freeze is on while the left button is held and goes back to its
//   previous state on release (also when Freeze was already on from the menu);
// - an effect without one: tap tempo (SetTempo) sets Rate to that tempo;
// - the left LED (led_id 1) blinks at the tempo-like rate (count the blinks over a few seconds) while the
//   effect is on, and is off while the effect is bypassed.
#include "VeePedalDude/dying_light_module.h"
#include "VeePedalDude/guitar_fm_module.h"
#include "VeePedalDude/jetstream_module.h"
#include "VeePedalDude/knot_phaser_module.h"
#include "VeePedalDude/mobius_phaser_module.h"
#include "VeePedalDude/phosphor_module.h"
#include "VeePedalDude/saturn_mod_module.h"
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

// blinks (dark -> lit) of the left LED over the given time, with a quiet input
static int CountBlinks(BaseEffectModule &m, float seconds) {
    std::vector<float> in(kBlock, 0.0f), l(kBlock), r(kBlock);
    int blinks = 0;
    bool lit = m.GetBrightnessForLED(1) > 0.5f;
    for (size_t done = 0; done < (size_t)(seconds * kSr); done += kBlock) {
        m.ProcessMonoBlock(in.data(), l.data(), r.data(), kBlock);
        const bool now = m.GetBrightnessForLED(1) > 0.5f;
        blinks += now && !lit;
        lit = now;
    }
    return blinks;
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

// the LED blinks at hz (within one blink over the measured time), and is off while bypassed
static void TestBlink(const char *name, BaseEffectModule &m, float hz) {
    const float seconds = fmaxf(4.0f, 6.0f / hz);
    const int blinks = CountBlinks(m, seconds), want = (int)lroundf(hz * seconds);
    char what[160];
    std::snprintf(what, sizeof what, "%s: the left LED blinks at %.2f Hz (%d blinks in %.1f s, want %d +-1)", name, hz, blinks,
                  seconds, want);
    check(std::abs(blinks - want) <= 1, what);
    m.SetEnabled(false);
    std::snprintf(what, sizeof what, "%s: the left LED is off while bypassed", name);
    check(m.GetBrightnessForLED(1) == 0.0f, what);
    m.SetEnabled(true);
}

template <class M> static void TestTap(const char *name) {
    std::printf("%s: the left footswitch taps the tempo\n", name);
    auto m = Make<M>();
    char what[160];
    std::snprintf(what, sizeof what, "%s uses the left footswitch for tap tempo", name);
    check(m->AlternateFootswitchForTempo(), what);
    m->SetTempo(120);
    TestBlink(name, *m, 2.0f); // 120 BPM: Rate at 2 Hz, the LED follows it
    m->SetTempo(75);
    TestBlink(name, *m, 1.25f);
}

int main() {
    TestFreeze<KnotPhaserModule>("Knot Phaser", KnotPhaserModule::FREEZE);
    TestFreeze<JetstreamModule>("Jetstream", JetstreamModule::FREEZE);
    TestFreeze<PhosphorModule>("Phosphor", PhosphorModule::FREEZE);
    TestFreeze<DyingLightModule>("Dying Light", DyingLightModule::FREEZE);

    TestTap<MobiusPhaserModule>("Mobius Phaser");
    TestTap<VoidChoirModule>("Void Choir");
    TestTap<GuitarFmModule>("Guitar FM");
    TestTap<SaturnModModule>("Saturn Mod");

    std::printf("Rate-driven LEDs on the Freeze effects\n");
    {
        auto m = Make<KnotPhaserModule>();
        m->SetParameterAsMagnitude(KnotPhaserModule::RATE, 0.5f); // 0.05 * 160^0.5 Hz
        TestBlink("Knot Phaser", *m, 0.05f * sqrtf(160.0f));
    }
    {
        auto m = Make<DyingLightModule>();
        m->SetParameterAsMagnitude(DyingLightModule::RATE, 1.0f); // 5 Hz
        TestBlink("Dying Light", *m, 5.0f);
    }
    {
        auto m = Make<JetstreamModule>();
        m->SetTempo(90); // Jetstream still follows a tempo from SetTempo (MIDI / global tempo)
        TestBlink("Jetstream", *m, 1.5f);
    }
    {
        auto m = Make<PhosphorModule>();
        m->SetParameterAsMagnitude(PhosphorModule::SWEEP, 0.0f); // Sweep off: the LED is steady on
        CountBlinks(*m, 0.5f);
        check(CountBlinks(*m, 4.0f) == 0 && m->GetBrightnessForLED(1) == 1.0f, "Phosphor: Sweep off, the left LED is steady on");
    }

    if (fails) {
        std::printf("%d VEE FOOTSWITCH TESTS FAILED\n", fails);
        return 1;
    }
    std::printf("ALL VEE FOOTSWITCH TESTS PASSED\n");
    return 0;
}
