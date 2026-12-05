# Handover: ports of VeePedalDude's CompletedFX

This document describes the twelve effects ported from
[CompletedFX](https://github.com/VeePedalDude/CompletedFX) by VeePedalDude (MIT license, credited in
every module header and in `effects.json`) into this fork of the DaisySeedProjects GuitarPedal
firmware. Everything lives on branch **`VeePedalDudePorts`**; each effect is its own commit.

## Commit map (branch VeePedalDudePorts, on top of main)

| Commit | Effect(s) | Files |
|---|---|---|
| `a4a9544` | CemeteryDelay | `cemetery_delay_module.{h,cpp}` + host test `tests/host/test_cemetery_delay.cpp` |
| `86ad4bb` | KnotPhaser, Jetstream | `knot_phaser_module.*`, `jetstream_module.*`, shared `vpd_common.h` |
| `d429d78` | MobiusPhaser | `mobius_phaser_module.*` |
| `49f81fb` | VoidChoir | `void_choir_module.*` |
| `b818ddf` | Phosphor | `phosphor_module.*` |
| `d464342` | Sepulcher | `sepulcher_module.*` (pimpl) |
| `95986fe` | DyingLight | `dying_light_module.*` (pimpl, staged FFT) |
| `4a885d2` | CemeteryVerb | `cemetery_verb_module.*` (pimpl, SDRAM lines) |
| `ebcdace` | GuitarFM | `guitar_fm_module.*` (pimpl, staged pitch tracker) |
| `704aab6` | SaturnMod | `saturn_mod_module.*` (SCSP core + 9 compiled programs verbatim) |
| `9fe7b44` | SaturnVerb | `saturn_verb_module.*` (SCSP core + 8 compiled programs verbatim); trims default set |
| `4bc7888` | docs | this file, `docs/EFFECTS.md`, `ReleaseNote_v1.0.0.md`, measured `effects-resource-usage.json` |

## Source layout

```
Software/GuitarPedal/
  Effect-Modules/VeePedalDude/
    vpd_common.h                 shared DSP helpers (namespace bkshepherd::vpd)
    <name>_module.h / .cpp       one pair per effect, class <Name>Module : BaseEffectModule
  effects.json                   one entry per port (id, origin, class, header, sources, note)
  effects.config                 default enabled set (see "Memory budget" below)
  tests/host/test_cemetery_delay.cpp   host equivalence test (only port with one)
  docs/EFFECTS.md                user-facing entry per port
  ReleaseNote_v1.0.0.md          release-note bullet
```

An `effects.json` entry looks like:

```json
{
 "id": "vee_dying_light",
 "origin": "CompletedFX DyingLight by VeePedalDude, MIT, https://github.com/VeePedalDude/CompletedFX",
 "class": "DyingLightModule",
 "header": "VeePedalDude/dying_light_module.h",
 "sources": ["Effect-Modules/VeePedalDude/dying_light_module.cpp"],
 "note": "Port of CompletedFX DyingLight (MIT): ...; single-instance only"
}
```

`./pedal_setup enable <id>` adds it to `effects.config` and regenerates `generated/`; `make` builds it
in. Validate the JSON after editing by hand (`python3 -c "import json; json.load(open('effects.json'))"`).

## Porting conventions (the recipe used for all twelve)

Follow these when touching or adding a port:

- **Module shape**: subclass of `BaseEffectModule`; `enum Param`; a file-static
  `std::array<ParameterMetaData, PARAM_COUNT> s_metaData` built in a lambda with designated
  initializers (`name/valueType/valueBinCount/defaultValue/knobMapping/midiCCMapping/unit/decimals/
  displayFn`); constructor sets `m_name`, `m_paramMetaData`, calls `InitParams`. Big modules
  (vee_sepulcher, vee_dying_light, vee_cemetery_verb, vee_guitar_fm) use pimpl: `struct Impl; std::unique_ptr<Impl> m;`
  with all DSP structs in an anonymous namespace in the .cpp. The Saturn pair instead keeps the
  sketch's globals as file-scope statics plus a `s_self` pointer to read parameters from.
- **Audio path**: one `ProcessBlock(inL, inR, outL, outR, n)`; `ProcessMono/ProcessStereo` call it
  with n=1 and cache `m_audioLeft/Right`; `ProcessMonoBlock/ProcessStereoBlock` call it directly.
  Mono = average of the two inputs, same signal on both outputs.
- **Control updates are keyed on a sample counter, every `kCtrlStep = 16` samples**
  (`if ((ctrl & 15) == 0) ControlStep();`), never on the call — so block and per-sample processing
  are bit-identical. Heavy non-audio work (FFTs, tracker analysis) is spread one stage per control
  step (see per-effect notes).
- **Parameters**: the six Terrarium knobs A1–A6 map to params 0–5 with `knobMapping` 0–5; toggle
  switches / scroll switches become Bool or Binned menu params with `knobMapping: -1`. MIDI CCs
  start at 30 per effect — CC mapping is per *active* effect (`GetMappedParameterIDForMidiCC`), so
  ports reuse 30+ freely. Binned values are stored 0-based; `GetParameterAsBinnedValue` returns
  1..count, `SetParameterAsBinnedValue` takes 1..count.
- **Left footswitch (FS2, the alternate footswitch), uniform rule**: an effect with a Freeze parameter
  sets Freeze while the button is held (`vpd::FreezePressed`/`FreezeReleased` on Pressed/Released,
  `AlternateFootswitchForTempo() = false`); an effect without one leaves the framework default, so FS2
  taps the tempo and `SetTempo` maps it to Rate (`vpd::RateParamFromHz`). Sepulcher has neither (Sim
  Rate is a speed factor), so it keeps its slingshot while held. The framework handles FS1 bypass and
  sends Released to the effect that got Pressed, even if it was bypassed or changed meanwhile.
- **Left LED (led_id 1)**: an effect with a time or rate parameter blinks it at that tempo
  (`vpd::TempoBlink`: `SetHz`/`SetBeat` + `Advance(kCtrlStep)` in `ControlStep`, `Led()` in
  `GetBrightnessForLED`). Phosphor blinks at Sweep (steady with Sweep off); Saturn Mod at the LFO, the
  rotary's horn, steady for the ring mod; Guitar FM at its LFO lane. Covered by
  `tests/host/test_vee_footswitch.cpp`.
- **Memory**: big buffers are `float DSY_SDRAM_BSS s_x[N];` file statics (vee_cemetery_delay 2×131072,
  vee_cemetery_verb lines ~1.5 MB + histories, saturn pair 2×65536 uint16 rings, vee_guitar_fm delay 24000).
  "Single-instance only" is noted in the `effects.json` note. Small state lives in the module.
- **SetEnabled(true)**: unless `IsTrailing()`, reset all small filter states and clear delay lines —
  synchronously for small buffers, chunked over samples with reads muted for the big SDRAM buffers
  (vee_cemetery_delay, vee_cemetery_verb pattern: `m_clearing`/`m_clearPos` + `kClearPerSample`).
  `GetMaxTrailSeconds()` returns the longest tail the framework should keep ringing.
- **Watch out for CMSIS macro collisions**: an enum value named `FLASH` breaks the build
  (`stm32h750xx.h` defines `FLASH`); renamed to `FLASH_SYNC` in vee_dying_light.

## Per-effect notes

| Effect (menu name) | id | Params (knobs 1–6 first) | FS2 | Left LED | Special implementation notes |
|---|---|---|---|---|---|
| Cemetery Dly | `vee_cemetery_delay` | Mix, Time, Repeats, Busy, Grain, Smear + Grain On, Pitch(6), Routing(4), Ouija, Freeze, Infinite | Freeze (while held) | Time | own `cemetery::` DSP namespace (committed first, not refactored onto vpd_common) |
| Knot Phaser | `vee_knot_phaser` | Rate, Depth, Spread, Drive, Res, Level + Crush, Stutter, Oct Up, Oct Down, Freeze | Freeze (while held) | Rate | torus-knot LFO |
| Jetstream | `vee_jetstream` | Manual, Width, Rate, Regen, Color, Mix + Negative, ThruZero, Envelope, Shape, Freeze | Freeze (while held) | Rate / tempo | uses `daisysp::DelayLine` + `ReadHermite` |
| Mobius Phaser | `vee_mobius_phaser` | Rate, Span, Width, Feedback, Mix, Drive + Mobius, Cut, Fall, Stages | tap tempo | Rate | |
| Void Choir | `vee_void_choir` | Base, Depth, Mix, Rate, Drive, Duty + Crush, Sub, Link A/B, Rotor, Swell | tap tempo | Rate | 12 stepped-LFO voices |
| Phosphor | `vee_phosphor` | Window, Refresh, Taps, Feedback, Sweep, Mix + Oct Up/Down, Inverse, Roam, Freeze | Freeze (while held) | Sweep | scope-snapshot comb taps |
| Sepulcher | `vee_sepulcher` | Gravity, Sim Rate, Wet, Shimmer, Feedback, Eccentric + Collision, Well, Reverse, Chaos Lock, Preset(3) | slingshot (while held) | on/off | pimpl; SDRAM shimmer halo 32768 |
| Dying Light | `vee_dying_light` | Rate, Coupling, Spread, Manual, Resonance, Depth + Phase, Wide, Flash, Pitch Lock, Freeze | Freeze (while held) | Rate | pimpl; own 1024-pt real FFT spread over 48-sample steps (4 stages) keyed on the sample counter; 16 Kuramoto/Flash fireflies |
| CemeteryVrb | `vee_cemetery_verb` | Mix, Decay, Size, Tone, Early, Predelay + Cloud, Shimmer, Ouija, Pitch(6), Freeze, Infinite | Freeze (while held) | on/off | pimpl; 128 IR taps per sample, 3×8-line FDNs in SDRAM, chunked clear on enable |
| Guitar FM | `vee_guitar_fm` | Depth, Guitar, Touch, Rate, Contour, Synth + Vibrato, Delay, Clean, Patch(6), LFO Depth, Arp, Harmony | tap tempo (LFO range) | Rate (LFO) | pimpl; the sketch's `loop()` FFT tracker is spread one stage per control step (window → 11 FFT stages → peaks → voice hand-out); `daisysp::Svf` guitar lane; SDRAM slap delay |
| Saturn Mod | `vee_saturn_mod` | Rate, Depth, Feedback, Drive, Tone, Mix + Program(9), LoFi, Wave(7), Dynamic | tap tempo | Rate | SCSP emulator + 9 compiled microprograms copied verbatim; 2 engine copies crossfade; rings in SDRAM; `millis()`-based layout settle replaced by a sample counter |
| Saturn Verb | `vee_saturn_verb` | Mix, Decay, Size, Drive, Predelay, Mod + Program(8), LoFi, Duck, Feedback, Freeze, Infinite | Freeze (while held) | on/off | same SCSP core, 8 reverb/echo programs; `daisysp::DelayLine` pre-delay in SDRAM; Engine::Start clears both rings |

## Build, test, verify

```bash
# toolchain (the Makefile reads Software/GuitarPedal/.gcc_path, git-ignored)
export PATH="$HOME/bin/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-eabi/bin:$PATH"
cd Software/GuitarPedal
./pedal_setup enable <id>          # add an effect to the build (edits effects.config, regenerates generated/)
make -j$(nproc)                    # -> build/guitarpedal.bin
./pedal_setup lint                 # name-length warnings for the display
./pedal_setup report               # memory budget per region (object-file estimates; the link is the truth)
./pedal_setup measure              # refresh effects-resource-usage.json from the object files
bash tests/host/run_tests.sh       # host equivalence tests; takes >5 min, run in two halves:
                                   #   head -168 + tail -4  and  head -34 + sed -n '168,303p' + tail -4,
                                   #   with the `cd` line replaced by the absolute GuitarPedal path
# host syntax check of one module:
g++ -std=c++20 -fsyntax-only -DUSE_DAISYSP_LGPL -I tests/host/stub -I . -I Effect-Modules \
    -I dependencies/DaisySP/Source -I dependencies/DaisySP/DaisySP-LGPL/Source \
    Effect-Modules/VeePedalDude/<name>_module.cpp
```

Current build: 15 effects enabled (12 ports + delay, reverb, reverb_delay); link uses SRAM code
488,496 / 491,520 B (99.4%), DTCM 67%, SDRAM 25% — it fits, but with only ~3 KB of code headroom.
`./pedal_setup report` still prints "does not fit" because it sums conservative object-file figures
(508 K); the linker output is authoritative and it links.

## Memory budget / default selection tradeoff

All twelve ports together need ~230 KB of code. To fit them in the 480 KB SRAM code region, the
default `effects.config` drops **dirty_verb, spring_reverb, tape_delay, dual_echo** (commit
`9fe7b44`). They remain in `effects.json`; re-enable with `./pedal_setup enable dirty_verb ...` and
disable ports (or other stock effects) to make room. The stock `configs/reverb_delay.config` preset
uses several of the dropped effects, so that preset no longer fits alongside all ports.

## Verified vs not verified

- Verified: firmware links and produces `build/guitarpedal.bin` with all 12 ports enabled; every
  module compiles warning-free for the target and passes a host g++ syntax check; the host test
  suite passes in full (both halves), including the CemeteryDelay block-vs-per-sample equivalence
  test; `./pedal_setup lint` shows only pre-existing name-length notes.
- NOT verified: on-pedal behaviour and CPU load. `./pedal_setup calibrate` needs the hardware.
  The heavy modules to watch there are vee_saturn_verb/vee_saturn_mod (SCSP programs, one step per sample),
  vee_cemetery_verb (128 taps/sample from SDRAM), vee_dying_light (FFT) and vee_guitar_fm (6 voices × 2
  oversampled FM ticks + tracker). The sketches were written for the same chip at -O3, and the
  staged implementations keep individual audio calls short, but real per-effect CPU% is unmeasured.

## Gotchas for future work

- Edit `effects.json` with a script and re-validate with `json.load`; keep the `origin` line (MIT
  attribution) on every port.
- Never name an enum/identifier `FLASH` (CMSIS macro).
- Host syntax checks need `-DUSE_DAISYSP_LGPL` (daisysp::Tone) and the DaisySP include paths.
- The host test script `cd`s relative to its own path — copy it into `tests/host/` and fix the `cd`
  line before running halves; run long halves detached (`setsid nohup ... &`) so a tool timeout
  doesn't kill them.
- Submodule noise in `git status` (`dependencies/libDaisy` modified, `dependencies/gcem` untracked)
  comes from the shallow pinned fetches used to build the libraries — pre-existing, do not commit.
- Only vee_cemetery_delay has a host equivalence test; the footswitch/LED behaviour of the others is in
  `test_vee_footswitch.cpp`, the rest is covered by build + syntax checks. Adding `tests/host/test_<name>.cpp` entries (pattern: `test_cemetery_delay.cpp` +
  registration in `run_tests.sh`) would raise confidence further.
