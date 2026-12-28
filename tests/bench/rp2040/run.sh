#!/bin/sh
# Runs the Bench in rp2040js, an emulator of the RP2040: first the capture core
# by itself at every kind of rate, then the whole firmware over its USB port.
#   tests/bench/rp2040/run.sh firmware.elf...
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${BENCH_BUILD:-${TMPDIR:-/tmp}/vgm-bench-rp2040}
mkdir -p "$out"

[ -d "$here/node_modules" ] || (cd "$here" && npm ci --silent --no-audit --no-fund)

# The chip's boot ROM: the firmware calls functions in it. rp2040js has it in
# its sources, but not in its package.
if [ ! -f "$out/bootrom.bin" ] ; then
    curl -sSfL -o "$out/bootrom.ts" \
        https://raw.githubusercontent.com/wokwi/rp2040js/v1.4.4/demo/bootrom.ts
    echo "99f8a1f813ce3aa9415884de3fb6c5b962d3c6fa0394b05413ad3c7b3c39ec62  $out/bootrom.ts" |
        sha256sum -c --quiet
    python3 - "$out/bootrom.ts" "$out/bootrom.bin" <<'EOF'
import re, struct, sys
words = [int(w, 16) for w in re.findall(r"0x([0-9a-fA-F]+)", open(sys.argv[1]).read())]
assert len(words) == 4096, len(words)
open(sys.argv[2], "wb").write(struct.pack("<4096I", *words))
EOF
fi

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
