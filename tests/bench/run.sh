#!/bin/sh
# Builds and runs the host tests of app/bench with the sanitizers on.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
bench="$here/../../app/bench"
out=${1:-$(mktemp -d)}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -I"$bench" -I"$here" \
    "$here/test_bench.c" "$here/fake_hw.c" "$here/fake_screen.c" \
    "$bench/bench_window.c" "$bench/bench_runs.c" "$bench/bench_scan.c" \
    "$bench/bench_engine.c" "$bench/bench_sigrok.c" "$bench/bench_synth.c" "$bench/bench_pattern.c" \
    "$bench/bench_scope.c" "$bench/bench_job.c" "$bench/bench_live.c" \
    -lm -o "$out/test_bench"
"$out/test_bench"
