#!/usr/bin/env bash
# Polyphonic pitch-tracking bench: builds tests/host/poly_tracking and runs it. Arguments are passed to the bench
# (see tests/host/poly_tracking/README.md), e.g.
#   tests/host/run_poly_tracking.sh --tracker guitarfm --level -37
#   tests/host/run_poly_tracking.sh --wav take.wav --labels take.csv
set -euo pipefail
cd "$(dirname "$0")/../.."          # Software/GuitarPedal
T=tests/host
B=${BUILD_DIR:-/tmp/gp_host_tests}
mkdir -p "$B"
CXX=${CXX:-g++}
LGPL=dependencies/DaisySP/DaisySP-LGPL/Source
DSP=dependencies/DaisySP/Source
FLAGS="-std=c++20 -O2 -Wno-subobject-linkage -I$T/stub -I. -IEffect-Modules -IUtil -I$T/poly_tracking -I$DSP -I$DSP/Utility -I$LGPL -include daisysp-lgpl.h"
SRC="$T/poly_tracking/bench.cpp $T/poly_tracking/tracker_*.cpp Effect-Modules/base_effect_module.cpp Util/audio_utilities.cpp Util/heap_guard.cpp \
 $DSP/Filters/svf.cpp $DSP/Synthesis/oscillator.cpp"
# shellcheck disable=SC2086
$CXX $FLAGS $SRC -o "$B/poly_bench"
exec "$B/poly_bench" "$@"
