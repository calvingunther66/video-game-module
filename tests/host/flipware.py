#!/usr/bin/env python3
"""The simulated module with the real Flipware, which runs in FlipperEmu:
the link, the RPC and the apps at the other end are the real ones.

    tests/host/flipware.py VGM_SIM FLIPPEREMU_DIR flipper-z-f7-update-*.tgz

VGM_SIM is what tests/host/run.sh builds; FlipperEmu needs its QEMU built.
Takes about a minute. Exit status 0 = pass."""
import os
import re
import socket
import sys
import tempfile
import time
from pathlib import Path

from test_desktop import BACKSPACE, CONFIG, DOWN, ENTER, ESC, RIGHT, TAB, UP, Desk

program, emulator, firmware = sys.argv[1:4]
sys.path.insert(0, str(Path(emulator, "scripts")))
from files_check import Bench  # noqa: E402
from lock_check import set_pin  # noqa: E402

failed = []
REMOTE = "Filetype: IR signals file\nVersion: 1\n#\nname: Power\ntype: parsed\nprotocol: NEC\naddress: 04 00 00 00\ncommand: 08 00 00 00\n"


def check(what, ok, more=""):
    print(("ok    " if ok else "FAIL  ") + what, "" if ok else more, flush=True)
    if not ok:
        failed.append(what)


def wait(ready, seconds=10.0, step=0.3):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if ready():
            return True
        time.sleep(step)
    return bool(ready())


class Lab(Bench):
    def connect(self):
        link = socket.socket(socket.AF_UNIX)
        link.connect(str(self.dir / "usart.sock"))
        return Desk(program, link=link)

    def cli(self, command):
        return self.fe("cli", command)[1]

    def listing(self, path):
        return self.fe("ls", path)[1]

    def app(self):
        return self.cli("loader info")


def streams(desk, press=None, seconds=30):
    """Until the Flipper's screen comes; press: its button, for the splash screen"""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if press:
            press()
        try:
            return desk.module.expect("frame", 3)
        except AssertionError:
            continue
    return None


def attempt(what, steps):
    """steps() as a check of its own; an assertion that fails is told"""
    try:
        steps()
    except AssertionError as problem:
        check(what, False, str(problem)[:3000])
        return False
    check(what, True)
    return True


def main():
    lab = Lab(f"dsk-{os.getpid()}", firmware, 120)
    desk = None
    try:
        if not lab.start(first=True) or lab.fe("wait")[0] != 0:
            check("Flipware starts", False, lab.uart_text()[-1500:])
            return
        check("Flipware starts", True)
        with tempfile.TemporaryDirectory() as folder:
            many = Path(folder, "many")
            many.mkdir()
            for i in range(150):
                (many / f"file_{i:03d}.txt").write_text("x" * i)
            (many / "Remote.ir").write_text(REMOTE)
            (many / "Other.ir").write_text(REMOTE)
            lab.stop()  # a stopped one's card is written directly
            lab.fe("push", many, "/ext/")
        lab.start()
        lab.fe("wait")

        desk = lab.connect()
        check("the screen stream starts after OK", streams(desk, lambda: lab.fe("press", "ok")))

        def shows_the_card():
            desk.see("Files  /ext", " free", "Linked", "badusb", seconds=15)
            desk.see("%", seconds=15)
            clock = [t for t in desk.texts() if re.fullmatch(r"\d\d:\d\d", t)]
            assert clock, desk.texts()

        if not attempt("the card, battery and clock are shown", shows_the_card):
            return

        def goes_through_a_long_folder():
            desk.files()
            desk.type("many")
            desk.at("many")
            desk.key(ENTER)
            desk.see("Files  /ext/many", "file_000.txt", seconds=15)
            seen = set()
            desk.type(" ")
            for _ in range(14):
                desk.until(lambda: "..." not in desk.texts(), "rows stay empty", 20)
                seen |= {t for t in desk.texts() if t.startswith("file_")}
                desk.key(RIGHT)
            assert len(seen) == 150, f"{len(seen)} of 150 files"
            desk.type(" ")

        attempt("a folder of 152 files is shown whole", goes_through_a_long_folder)

        def find(name):
            desk.pump(1.1)
            desk.type(name)
            desk.at(name)

        def renames():
            find("file_010.txt")
            desk.key(ENTER, long=True)
            desk.pick("Rename...")
            desk.key(ENTER, *[BACKSPACE] * 12)
            desk.type("Other.ir")
            desk.key(ENTER)
            desk.see("that name is taken", seconds=10)
            desk.key(*[BACKSPACE] * 8)
            desk.type("Renamed here.txt")
            desk.key(ENTER)
            desk.see("Renamed to Renamed here.txt", seconds=10)
            files = lab.listing("/ext/many")
            assert "Renamed here.txt" in files and "file_010" not in files, files
            assert "Other.ir" in files, files

        attempt("rename, and no other file is replaced", renames)

        def deletes():
            find("file_011.txt")
            desk.key(ENTER, long=True)
            desk.pick("Delete...")
            desk.key(ENTER, DOWN, ENTER)
            desk.see("Deleted file_011.txt", seconds=10)
            files = lab.listing("/ext/many")
            assert "file_011" not in files and "file_012" in files, files

        attempt("delete", deletes)

        def makes_a_folder():
            desk.key(ENTER, long=True)
            desk.pick("New folder...")
            desk.key(ENTER)
            desk.type("A folder")
            desk.key(ENTER)
            desk.see("Made A folder", seconds=10)
            assert "A folder" in lab.listing("/ext/many")

        attempt("new folder", makes_a_folder)

        def opens_a_file():
            find("Remote.ir")
            desk.key(ENTER)
            assert wait(lambda: "Infrared" in lab.app()), lab.app()
            desk.see("Arrows Enter Esc")

        def types_on_the_flipper():
            time.sleep(2)
            # the remote: past its button and "+" to Edit, there up to Rename
            for key in (DOWN, DOWN, ENTER, UP, UP, ENTER):
                desk.key(key)
                time.sleep(0.6)
            time.sleep(1)
            desk.key(*[BACKSPACE] * 8)
            desk.type("Typed Name of 22 chars")
            desk.key(ENTER)
            assert wait(lambda: "Typed Name of 22 chars.ir" in lab.listing("/ext/many")), (
                lab.fe("shot", "--text")[1] + lab.listing("/ext/many"))

        if attempt("a file opens in its app", opens_a_file):
            attempt("typing goes into a text field of that app", types_on_the_flipper)

        def says_that_an_app_runs():
            desk.key(TAB, TAB)
            desk.pick("NFC")
            desk.key(ENTER)
            desk.see("Close the app on the Flipper first", seconds=10)

        attempt("a second app is refused in plain words", says_that_an_app_runs)

        def closes_it():
            for _ in range(8):
                if "Infrared" not in lab.app():
                    return
                desk.key(ESC)
                time.sleep(0.7)
            raise AssertionError(lab.app())

        attempt("Esc closes the app", closes_it)

        def keeps_settings():
            desk.key(TAB, TAB)
            desk.pick("Settings")
            desk.key(ENTER)
            desk.see("Start with")
            desk.key(DOWN, RIGHT, ESC)
            desk.see(" AM" if time.localtime().tm_hour < 12 else "M", seconds=10)
            assert wait(lambda: "Clock_12h: yes" in lab.cli(f"storage read {CONFIG}")), (
                lab.cli(f"storage read {CONFIG}"))

        attempt("settings are saved on the card", keeps_settings)
        check("the firmware is fine", "crash" not in lab.uart_text().lower(), lab.uart_text()[-1500:])
        desk.close()

        # ---- with a PIN, and a colour
        lab.stop()
        set_pin(lab.dir / "nvram.bin")
        lab.start()
        desk = lab.connect()

        def shows_only_the_screen():
            assert streams(desk), "no screen stream"
            desk.see("Locked: enter the PIN on the Flipper", seconds=15)
            desk.key(TAB, TAB, ENTER)
            time.sleep(2)
            assert desk.texts() == ["Locked: enter the PIN on the Flipper"], desk.texts()

        def comes_back():
            lab.fe("press", "up")
            time.sleep(1)
            lab.fe("press", "up", "down", "right", "left", "ok")
            desk.see("Files  /ext", " free", seconds=20)
            desk.see("M")  # the 12 hour clock, from the card

        if attempt("locked with a PIN: the Flipper's screen and nothing else", shows_only_the_screen):
            attempt("the PIN brings the desktop back", comes_back)
    finally:
        if desk:
            try:
                desk.close()
            except (AssertionError, OSError) as problem:
                check("the module ends well", False, str(problem)[:500])
        lab.stop()
    if not failed:
        import shutil

        shutil.rmtree(lab.dir, ignore_errors=True)


if __name__ == "__main__":
    main()
    print(f"{len(failed)} failed" if failed else "all passed")
    sys.exit(1 if failed else 0)
