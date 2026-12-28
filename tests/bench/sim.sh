#!/bin/sh
# Builds and starts sim_vgm: a VGM Bench on a pseudo-terminal.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bench="$here/../../app/bench"
out=${1:-$(mktemp -d)}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -O2 -g -Wall -Wextra -I"$bench" -I"$here" \
    "$here/sim_vgm.c" "$here/demo_signal.c" "$here/fake_hw.c" "$here/fake_screen.c" \
    "$bench/bench_window.c" "$bench/bench_runs.c" "$bench/bench_scan.c" \
    "$bench/bench_engine.c" "$bench/bench_sigrok.c" "$bench/bench_synth.c" "$bench/bench_pattern.c" \
    "$bench/bench_scope.c" "$bench/bench_job.c" "$bench/bench_live.c" \
    -lm -o "$out/sim_vgm"
exec "$out/sim_vgm"
