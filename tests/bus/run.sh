#!/bin/sh
# Runs the bus expander in rp2040js, an emulator of the RP2040.
#   tests/bus/run.sh [test name]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${BUS_BUILD:-${TMPDIR:-/tmp}/vgm-bus-rp2040}
. "$here/../bench/rp2040/setup.sh"

cmake -S "$here" -B "$out/bus" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5 > "$out/build.log" 2>&1 &&
    cmake --build "$out/bus" >> "$out/build.log" 2>&1 || { cat "$out/build.log" ; exit 1 ; }
arm-none-eabi-objcopy -O binary "$out/bus/bus_rp2040.elf" "$out/bus.bin"
exec node "$here/run.mjs" "$out/bus.bin" "$out/bootrom.bin" "$@"
