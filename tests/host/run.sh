#!/bin/sh
# Host tests: the link and coprocessor code (app/uart.c, app/coproc*.c) runs as
# a Linux program on FreeRTOS's POSIX port, with the hardware simulated, and a
# script plays the Flipper on the other end of the UART.
#   tests/host/run.sh [test name...]
set -eu
here="$(cd "$(dirname "$0")" && pwd -P)"
root="$(cd "$here/../.." && pwd -P)"
build="${VGM_SIM_BUILD:-${TMPDIR:-/tmp}/vgm-sim}"

for sub in lib/freertos_kernel lib/nanopb assets/flipperzero-protobuf ; do
    [ -n "$(ls -A "$root/$sub")" ] || git -C "$root" submodule update --init --depth 1 "$sub"
done
if ! { cmake -S "$here/sim" -B "$build" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 &&
       cmake --build "$build" -j 4 ; } > "$build.log" 2>&1 ; then
    cat "$build.log"
    exit 1
fi
exec python3 "$here/test_link.py" "$build/vgm_sim" "$@"
