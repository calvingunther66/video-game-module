# Sourced by run.sh here and in tests/bus: gets rp2040js and the boot ROM. Wants
# $here and $out, and leaves $out/bootrom.bin.
emulator=$(cd "$here" && while [ ! -d tests ] ; do cd .. ; done && pwd)/tests/bench/rp2040
mkdir -p "$out"

[ -d "$emulator/node_modules" ] || (cd "$emulator" && npm ci --silent --no-audit --no-fund)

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
