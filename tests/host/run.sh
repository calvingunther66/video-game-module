#!/bin/sh
# Host tests: the link, coprocessor and desktop code (app/uart.c, app/coproc*.c,
# app/desktop/) runs as a Linux program on FreeRTOS's POSIX port, with the
# hardware simulated, and a script plays the Flipper on the other end of the
# UART and the computer on the display port.
#   tests/host/run.sh [link|desktop [test name...]]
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
if [ $# -gt 0 ] ; then
    suite="$1"
    shift
    exec python3 "$here/test_$suite.py" "$build/vgm_sim" "$@"
fi
failed=0
for suite in link desktop ; do
    echo "== $suite"
    python3 "$here/test_$suite.py" "$build/vgm_sim" || failed=1
done
exit "$failed"
