#!/usr/bin/env python3
"""The VGM Bench app of the real Flipware, in FlipperEmu, with the real jobs,
engine and big screen of the simulated module. The pins carry the signals of
tests/bench/demo_signal.h; what the app shows is read back from the files it
saves and from the module's screen.

    tests/host/flipware_bench.py VGM_SIM FLIPPEREMU_DIR flipper-z-f7-update-*.tgz [PICTURES_DIR]

Takes about a minute. Exit status 0 = pass."""
import os
import re
import sys
import tempfile
from pathlib import Path

pictures = Path(sys.argv.pop(4)) if len(sys.argv) > 4 else None
from flipware import Lab, attempt, check, failed, firmware, streams  # noqa: E402

FOLDER = "/ext/apps_data/vgm_bench/captures"
lab = Lab(f"bench-{os.getpid()}", firmware, 120)
desk = None
taken = 0


def press(*keys, hold=False, then=0.4):
    lab.fe("press", *(("--hold", 370) if hold else ()), *keys)
    desk.pump(then)


def shot(name):
    global taken
    if pictures:
        taken += 1
        pictures.mkdir(parents=True, exist_ok=True)
        lab.fe("shot", pictures / f"{taken:02}-{name}.png")


def files():
    return sorted(re.findall(r"\d+_\d+\.vcd", lab.listing(FOLDER)))


def capture(first):
    """Captures and saves from the setup screen; {GPIO: [(seconds, level)]}.
    Leaves the waveform's menu at Save."""
    before = files()
    press("ok", then=3)
    shot("wave")
    press("ok", *(["down"] * 3 if first else []), "ok", then=1.5)
    names = [name for name in files() if name not in before]
    assert len(names) == 1, f"no new file: {before}, {files()}"
    press("ok")
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder, "c.vcd")
        lab.fe("pull", f"{FOLDER}/{names[0]}", path)
        text = path.read_text()
    scale = re.search(r"\$timescale (\d+)(\w+)", text)
    unit = int(scale[1]) * {"us": 1e-6, "ns": 1e-9, "ps": 1e-12}[scale[2]]
    pins = {m[1]: int(re.sub(r"\D", "", m[2])) for m in re.finditer(r"\$var wire 1 (\S) (\S+)", text)}
    edges = {pin: [] for pin in pins.values()}
    for line in text.split("$enddefinitions $end")[1].splitlines():
        words = line.split()
        for word in words[1:]:
            edges[pins[word[1]]].append((int(words[0][1:]) * unit, int(word[0])))
    return edges


def level(edges, time):
    return next((value for at, value in reversed(edges) if at <= time), 1)


def uart(edges, baud=115200):
    """The bytes after the first pause"""
    out, free = b"", 0
    for i, (time, value) in enumerate(edges):
        pause = i and time - edges[i - 1][0] > 12 / baud
        if value or time < free or not (out or pause):
            continue
        bits = [level(edges, time + (n + 1.5) / baud) for n in range(9)]
        if time + 10 / baud < edges[-1][0] and bits[8]:
            out += bytes([sum(bit << n for n, bit in enumerate(bits[:8]))])
        free = time + 9.4 / baud
    return out


def rate(edges):
    rises = [time for time, value in edges[1:] if value]
    return (len(rises) - 1) / (rises[-1] - rises[0])


def reads_the_pins():
    out = lab.cli("vgm la 1000000 100000")
    assert "100000 samples at 1000000 Hz" in out, out
    assert re.search(r"GPIO 23: (199|200|201) edges, high (49|50)%, 1000 Hz", out), out
    assert re.search(r"GPIO 16: \d{3,} edges", out), out


def captures_the_demo():
    edges = capture(True)
    assert b"Flipware Bench" in uart(edges[16]), uart(edges[16])
    assert abs(rate(edges[23]) - 1000) < 5, rate(edges[23])


def reads_its_own_output():
    press("back", "back", "back", "down", "down", "ok")  # the generator's menu
    press("ok", "down", "down", "right", "up", "up", "ok", then=1)  # 5 kHz on GPIO 23
    press("ok", "back", "down", "ok", "ok", then=1)  # "Hello" on GPIO 16
    shot("generator")
    press("ok", "back", "back", "up", "up", "ok")
    edges = capture(False)
    assert b"HelloHello" in uart(edges[16]), uart(edges[16])
    assert abs(rate(edges[23]) - 5000) < 20, rate(edges[23])


def shows_the_scope():
    press("back", "back", "back", "down", "ok", then=2)
    shot("scope")
    press("back")


def shows_the_big_screen():
    press("down", "down", "ok", then=1)
    shot("remote")
    desk.see("VGM Bench", "GPIO 16", "GPIO 23", "100 us/div", seconds=5)
    press("right", "right", "right")
    desk.see("1 ms/div", "5.00 kHz 50%", seconds=5)
    press("ok")
    desk.see("GPIO 16 rising", "triggered", seconds=5)
    press("ok", hold=True)
    desk.see("hold", seconds=5)
    press("back")
    desk.see("Files  /ext", seconds=5)


def leaves():
    press("back", then=1)
    assert "No application" in lab.app(), lab.app()
    out = lab.cli("vgm la 1000000 100000")
    assert re.search(r"GPIO 23: \d+ edges, high (49|50)%, 1000 Hz", out), out  # the demo's again


def main():
    global desk
    try:
        if not lab.start(first=True) or lab.fe("wait")[0] != 0:
            check("Flipware starts", False, lab.uart_text()[-1500:])
            return
        desk = lab.connect()
        check("the link is up", streams(desk, lambda: lab.fe("press", "ok")))
        desk.pump(2)
        attempt("`vgm la` reads the module's pins", reads_the_pins)
        lab.fe("app", "/ext/apps/GPIO/vgm_bench.fap")
        desk.pump(1)
        press("ok", "ok")
        if not attempt("a capture has the UART's text and 1 kHz", captures_the_demo):
            shot("failed")
            return
        attempt("... and what the generator sends", reads_its_own_output)
        attempt("the scope runs", shows_the_scope)
        attempt("the pins on the big screen, with the Flipper as remote", shows_the_big_screen)
        attempt("the app closes and lets go of the pins", leaves)
        log = lab.uart_text(every=True)
        crash = re.search(r"(?i)furi_check|crash|assert|hard ?fault", log)
        check("no crash", not crash, crash and log[crash.start() - 300 : crash.end() + 300])
    finally:
        if desk:
            desk.close()
        lab.stop()
    if not failed:
        import shutil

        shutil.rmtree(lab.dir, ignore_errors=True)


if __name__ == "__main__":
    main()
    print(f"{len(failed)} failed" if failed else "all passed")
    sys.exit(1 if failed else 0)
