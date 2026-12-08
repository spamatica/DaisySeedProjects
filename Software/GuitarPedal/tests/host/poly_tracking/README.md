# Polyphonic pitch-tracking bench

Measures how well a chord tracker (the GuitarFM one, `Util/poly_pitch_tracker.h`, or any new one) finds the notes
of guitar chords: how many it finds, how many it invents, and how fast. It runs on a PC with no hardware.

```bash
tests/host/run_poly_tracking.sh                                   # every tracker, every scenario, at -37, -25 and -12 dBFS
tests/host/run_poly_tracking.sh --tracker guitarfm --level -37    # one tracker, one level
tests/host/run_poly_tracking.sh --list                            # trackers and scenarios
tests/host/run_poly_tracking.sh --write-wav DIR --dump DIR        # also write the test audio, and each run's notes per frame
tests/host/run_poly_tracking.sh --wav take.wav --labels take.csv  # a recording with its note list (see below)
tests/host/run_poly_tracking.sh --wav take.wav --labels take.csv --render DIR  # also write what GuitarFM plays (GFM_PATCH=1..6 picks the patch)
tests/host/run_poly_tracking.sh --tracker guitarfm --block-times 5        # also time each 48-sample block (least of 5 runs) and report the slowest
```

## The input

By default the input is a synthetic electric guitar (`guitar_synth.h`). Each note is a sum of slightly inharmonic
partials, shaped by the pluck position and the pickup position. Higher partials decay faster than low ones, and the
pick adds a noise burst. Hum and noise are added on top. Chords are played on a standard-tuned fretboard, one note
per string, so the ground truth is exact. The suite has single notes, open chords, barre chords, power chords and
octaves, dyads, high triads, fast chord changes, let-ring arpeggios, and held notes with vibrato (finger vibrato up to
+40 cents, tremolo arm ±25 cents; the true pitch moves with it, so `cents` shows how well a tracker follows).

The synthetic guitar does not sound like a real one. Use it to compare trackers and to catch regressions, and check
any conclusion on real recordings.

**Level.** `--level` sets the peak of a full open E strum in dBFS. -37 dBFS is what the pedal's input readout shows
for normal playing, so that is the level that matters.

**Recordings.** `--wav` takes PCM or float WAV at any sample rate (it is resampled to 48 kHz; the first channel is
used). `--labels` takes the note list as text, one note per line: `onset_s,offset_s,midi[,string]`. Lines that
start with `#` are ignored. `--gain DB` scales the recording to the pedal's level. GuitarSet's JAMS annotations
(`note_midi`, one annotation per string) convert to this format directly.

## The numbers

The tracker is asked for its notes every 48 samples (1 ms, the pedal's block size).

| Column | Meaning |
|---|---|
| F1, P, R | F1 score, precision and recall over steady frames: at least 150 ms after the last note change. A note counts if it is within half a semitone. |
| pcF1 | The same, but comparing pitch classes (note names) only. A missing octave doubling does not count against it; a wrong note does. |
| F1all | F1 over every frame, attacks and releases included. |
| lat50, lat90 | Time from a note's onset until it is reported and kept (in 70% of the next 30 ms): median and 90th percentile. |
| miss% | Notes never reported while they sounded. |
| +12 +19 +24 -12 other | The false notes in steady frames, by interval to a true note: a harmonic taken for a note (+12, +19, +24), a sub-octave (-12), or anything else. |
| on/nt | Note-ons in the output per true note. 1 is ideal; more means flicker or invented notes. |
| cents | Median pitch error of the matched notes. |

Adding a tracker: implement `Tracker` (`tracker.h`) in a `tracker_<name>.cpp` and register it with `Register`.
The script compiles every `tracker_*.cpp`. For sweeps, `poly_env` reads the configuration of
`Util/poly_pitch_tracker.h` from `POLY_CFG` (`POLY_CFG="periods=3,confirm=3" ... --tracker poly_env`), and the
GuitarFM adapter reads `GFM_SENS_DB` and `GFM_FILTER`.

## Results so far (synthetic suite, 2026-12-08)

All trackers in the ALL row, at the normal level (-37 dBFS) and 25 dB hotter (-12 dBFS).

| Tracker | F1 at -37 / -12 | P at -37 / -12 | median latency | note-ons per note |
|---|---|---|---|---|
| GuitarFM as ported (Sensitivity 0 dB) | 0.03 / 0.79 | 0.78 / 0.99 | 105 / 63 ms | 0.1 / 0.8 |
| GuitarFM, Sensitivity +12 dB, Note Filter on (the new defaults) | 0.77 / 0.79 | 0.998 / 0.99 | 74 / 63 ms | 0.8 / 0.8 |
| `poly` (Util/poly_pitch_tracker.h) | 0.64 / 0.75 | 0.86 / 0.85 | 41 / 45 ms | 2.3 / 3.4 |

GuitarFM's tracker is precise. It misses about a third of the chord notes, almost all of them octaves, twelfths or
double octaves of a lower chord note, because it removes those on purpose. Its pitch-class F1 is about 0.95.

The experimental `poly` tracker reports notes 20–25 ms sooner and finds more of the doubled notes. It still invents
too many notes (precision 0.85) and its notes flicker, so GuitarFM's tracker remains the better one for now.

## A real recording (2026-12-08)

A DI take of seven root-then-strum phrases (G5, Bm, Am, D, G5, Bm, C), then G#2 struck hard twice. The note list
was read off long-window spectra by hand. Scaled so its peaks sit at -37 dBFS:

| Tracker | F1 | P | pcF1 | median latency | note-ons per note |
|---|---|---|---|---|---|
| GuitarFM as ported (Sensitivity 0 dB) | 0.03 | 1.00 | 0.05 | 93 ms | 0.05 |
| GuitarFM, Sensitivity +12 dB | 0.74 | 0.97 | 0.95 | 63 ms | 0.7 |
| `poly` | 0.75 | 0.85 | 0.86 | 47 ms | 4.8 |

12 dB hotter, GuitarFM at +12 dB drops to P 0.89, so turn Sensitivity down for hot pickups. `poly` scores the same
at both levels. GuitarFM's remaining false notes come from two places. Some are chord tails that ring past the
hand-placed offsets. The others are open strings that really sounded while the fingers moved between chords. No
high notes were invented on attacks: Note Filter changed nothing on this take.

## Update: pick detector fixed, accuracy over speed (2026-12-08)

The pick detector of `poly` compared a peak follower with a mean and fired every 40 ms on any steady note (361 picks
for 30 played notes), so the window kept restarting at its minimum. Fixed (an energy ratio, 30 of 30 found). New
notes now start easily only within 200 ms of a pick, later only after 25 analyses in a row; noteRel 0.3.

| Tracker | recording F1 / P | synthetic -37 dBFS F1 / P | median latency (synthetic) | note-ons per note (rec) |
|---|---|---|---|---|
| GuitarFM, Sensitivity +12 dB | 0.74 / 0.97 | 0.77 / 0.998 | 74 ms | 0.7 |
| `poly` | 0.72 / 0.87 | 0.65 / 0.92 | 48 ms | 1.6 |

Giving `poly` more time does not make it more accurate: longer minimum windows (40, 50 ms), more periods (4, 5) and
more confirmations (5, 8) all left precision the same or worse. What limits it is what it decides, not how long it
looks. Its false notes are sub-octaves on the synthetic guitar and mostly mutes and finger noise on the recording.
The notes it misses are octave doublings, the same as GuitarFM.

## Update: vibrato and CPU (2026-12-08)

**CPU.** GuitarFM's note search looked up every partial of every candidate with a scan over all peaks, each round
(cost: peaks cubed). On the pedal that made blocks of 150% during strums. Partials are now looked up once per
analysis, with a binary search: the same notes, and peaks of about 60% on the pedal. `--block-times N` reports the
slowest blocks (on this PC); GuitarFM's Show Debug text shows the same on the pedal.

**Vibrato.** Both trackers lagged a vibrato by about 95 ms, half a cycle, and reproduced only about 70% of its depth:
a window of up to 170 ms averages it. GuitarFM now runs a short analysis after each one while notes sound (6 periods
of the lowest note, from 85 ms after the pick) that only updates the pitch of the sounding notes. Measured with
`vibrato_follow.py` on the `vibrato` scenario (Sensitivity +18 dB, as the soft single notes stay under the gate at
+12):

| | delay | depth |
|---|---|---|
| GuitarFM before | 94-96 ms | 66-92% |
| `poly` | 90 ms | 66-91% |
| GuitarFM now | 34-42 ms | 93-105% |

The note detection is unchanged (recording F1 0.74, P 0.97). A short window does not resolve mains hum from the low
notes, and the analyses come about every half hum period, so the estimates swing on alternate analyses (±10 cents on
the recording): the pitch is the mean of the last two. Pitch now also moves while a note is muted (up to about 60
cents in the last few ms before it is released).

