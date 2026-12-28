#!/bin/sh
# Runs the Bench in rp2040js, an emulator of the RP2040: first the capture core
# by itself at every kind of rate, then the whole firmware over its USB port.
#   tests/bench/rp2040/run.sh firmware.elf...
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${BENCH_BUILD:-${TMPDIR:-/tmp}/vgm-bench-rp2040}
. "$here/setup.sh"

cmake -S "$here" -B "$out/core" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 > "$out/build.log" 2>&1 &&
    cmake --build "$out/core" >> "$out/build.log" 2>&1 || { cat "$out/build.log" ; exit 1 ; }
arm-none-eabi-objcopy -O binary "$out/core/bench_rp2040.elf" "$out/core.bin"
node "$here/run.mjs" "$out/core.bin" "$out/bootrom.bin"

for elf in "$@" ; do
    echo "$elf:"
    arm-none-eabi-objcopy -O binary "$elf" "$out/firmware.bin"
    node "$here/firmware.mjs" "$out/firmware.bin" "$out/bootrom.bin"
done
