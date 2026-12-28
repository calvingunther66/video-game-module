#!/usr/bin/env python3
"""Tests of the desktop: the simulated module between a Flipper with an SD
card and a computer that shows the desktop.

    test_desktop.py PROGRAM [test name...]"""
import select
import struct
import time

import flipper as fz
from flipper import Flipper, Module, field, varint
from test_link import BENCH, main

UP, DOWN, LEFT, RIGHT, ENTER, ESC, TAB, BACKSPACE, SHIFT_TAB = range(1, 10)
SHOWN_KEY = {0: "up", 1: "down", 2: "right", 3: "left", 4: "ok", 5: "back"}
ACCENT, ON_ACCENT = 8, 10  # DT_C_*
CONFIG = "/ext/apps_data/vgm_desktop/desktop.cfg"


class Card(Flipper):
    """A Flipper with files. files: path -> bytes, None for a folder"""

    def __init__(self, module, files=(), locked=False, **how):
        self.files = {"/ext": None, **dict(files)}
        self.locked = locked
        self.subscribed = False
        self.card = True
        self.busy = False
        self.started, self.pressed, self.typed, self.lists = [], [], "", []
        self.colours = b""
        super().__init__(module, **how)

    def send_screen(self, first_byte=0, orientation=0):
        picture = field(1, bytes([first_byte]) + bytes(1023)) + field(2, orientation)
        self.write_rpc(field(fz.FRAME, picture + self.colours))

    def reply(self, command, content=None, status=0, more=False):
        head = field(1, command) + (field(2, status) if status else b"")
        self.write_rpc(head + (b"\x18\1" if more else b"") + (content or field(fz.EMPTY, b"")))

    def children(self, path):
        return [p for p in self.files if p.rpartition("/")[0] == path]

    def lock(self, locked, pin=True):
        self.locked = locked and pin
        self.write_rpc(field(fz.LOCK_STATUS, field(1, int(locked))))

    def answer_more(self, command, message):
        kind = next(k for k in message if k > 3)
        body = fz.fields(message[kind])
        first = body.get(1, b"")
        path = first.decode(errors="replace") if isinstance(first, bytes) else ""
        always = (fz.PING, fz.IS_LOCKED, fz.LOCK_SUBSCRIBE, fz.STREAM_START)
        if kind == fz.IS_LOCKED:
            self.reply(command, status=0 if self.locked else fz.ERROR_ANY)
        elif self.locked and kind not in always:
            self.reply(command, status=fz.ERROR_ANY)
        elif kind == fz.LOCK_SUBSCRIBE:
            self.subscribed = True
            self.reply(command)
        elif kind == fz.INPUT:
            if body.get(2, 0) in (2, 3):  # short, long
                name = SHOWN_KEY[body.get(1, 0)]
                self.pressed.append(name.upper() if body[2] == 3 else name)
            self.reply(command)
        elif kind == fz.ASCII:
            self.typed += chr(body[1])
            self.reply(command)
        elif kind == fz.DATETIME:
            clock = field(1, 14) + field(2, 5)
            self.reply(command, field(fz.DATETIME_ANSWER, field(1, clock)))
        elif kind == fz.POWER:
            pairs = {"format_major": "2", "charge_level": "76", "charge_state": "charging"}
            for i, (key, value) in enumerate(pairs.items()):
                answer = field(1, key.encode()) + field(2, value.encode())
                self.reply(command, field(fz.POWER_ANSWER, answer), more=i < len(pairs) - 1)
        elif kind == fz.APP_START:
            self.started.append((path, body.get(2, b"").decode()))
            self.reply(command, status=fz.ERROR_BUSY if self.busy else 0)
        elif kind == fz.INFO:
            space = field(1, 32 << 30) + field(2, 5 << 30)
            self.reply(command, self.card and field(fz.INFO_ANSWER, space), 0 if self.card else 5)
        elif not self.card:
            self.reply(command, status=5)
        elif kind == fz.LIST:
            self.list(command, path)
        elif kind == fz.STAT:
            found = path.lower() in (p.lower() for p in self.files)
            self.reply(command, status=0 if found else fz.ERROR_NOT_EXIST)
        elif kind == fz.READ:
            data = self.files.get(path)
            if data is None:
                self.reply(command, status=fz.ERROR_NOT_EXIST)
            else:
                self.reply(command, field(fz.READ_ANSWER, field(1, field(4, data))))
        elif kind == fz.WRITE:
            assert path.rpartition("/")[0] in self.files, "written to a folder that isn't there"
            self.files[path] = fz.fields(body[2])[4]
            self.reply(command)
        elif kind == fz.MKDIR:
            assert path.rpartition("/")[0] in self.files
            exists = path in self.files
            self.files.setdefault(path)
            self.reply(command, status=fz.ERROR_EXIST if exists else 0)
        elif kind == fz.RENAME:
            new = body[2].decode()
            for p in [p for p in self.files if p == path or p.startswith(path + "/")]:
                self.files[new + p[len(path) :]] = self.files.pop(p)
            self.reply(command)
        elif kind == fz.DELETE:
            if self.children(path) and not body.get(2):
                self.reply(command, status=fz.ERROR_NOT_EMPTY)
            else:
                for p in [p for p in self.files if p == path or p.startswith(path + "/")]:
                    del self.files[p]
                self.reply(command)
        else:
            return False
        return True

    def list(self, command, path):
        self.lists.append(path)
        if path not in self.files:
            self.reply(command, status=fz.ERROR_NOT_EXIST)
            return
        entries = b""
        names = self.children(path)
        for i, name in enumerate(names):
            data = self.files[name]
            kind = field(1, 1) if data is None else b""
            size = field(3, len(data)) if data else b""
            entries += field(1, kind + field(2, name.rpartition("/")[2].encode()) + size)
            if i % 8 == 7 and i < len(names) - 1:
                self.reply(command, field(fz.LISTED, entries), more=True)
                entries = b""
        self.reply(command, field(fz.LISTED, entries))


class Elsewhere:
    """In the place of a Card when the Flipper has a life of its own"""

    def pump(self, seconds):
        time.sleep(seconds)


class Desk:
    """The three together. Waits for everything it asks for."""

    def __init__(self, program, files=(), viewer=True, link=None, **how):
        """link: a socket to a Flipper that isn't ours to play"""
        self.module = Module(program, link)
        self.flipper = Elsewhere() if link else Card(self.module, files, **how)
        self.buffer = b""
        self.rows, self.palette, self.hellos = {}, [], 0
        self.caps = 0
        if viewer:
            self.module.do("viewer 1")
        if not link:
            self.flipper.start()
            self.flipper.send_screen()

    def close(self):
        self.module.close()

    def pump(self, seconds=0.0):
        end = time.monotonic() + seconds
        while True:
            self.flipper.pump(0.002)
            self.receive()
            if time.monotonic() >= end:
                return

    def receive(self):
        display = self.module.display
        while select.select([display], [], [], 0)[0]:
            self.buffer += display.recv(65536)
        while len(self.buffer) >= 5:
            magic, kind, size = struct.unpack_from("<2sBH", self.buffer)
            assert magic == b"\xa5\x5a"
            if len(self.buffer) < 5 + size:
                return
            body, self.buffer = self.buffer[5 : 5 + size], self.buffer[5 + size :]
            if kind == 1:
                w, h, n = struct.unpack_from("<HHH", body)
                assert (w, h) == (320, 240)
                self.palette = [body[6 + i * 3 : 9 + i * 3].hex() for i in range(n)]
                version, self.caps = struct.unpack_from("<BH", body, 6 + n * 3)
                assert version == 1
                self.hellos += 1
                self.rows.clear()
            elif kind == 2:
                y = struct.unpack_from("<H", body)[0]
                row = b"".join(bytes([body[i + 1]]) * body[i] for i in range(2, size, 2))
                assert len(row) == 320
                self.rows[y] = row

    def until(self, ready, what, seconds=3.0):
        end = time.monotonic() + seconds
        while not ready():
            if time.monotonic() > end:
                raise AssertionError(f"{what}; the screen: {[t[3] for t in self.module.screen()]}")
            self.pump(0.005)

    # -- input

    def send(self, kind, body):
        self.module.display.sendall(b"\xa5\x5a" + struct.pack("<BH", kind, len(body)) + body)

    def key(self, *keys, long=False):
        for key in keys:
            self.send(0x11, bytes([key, long]))
            self.pump(0.02)

    def type(self, text):
        self.send(0x14, text.encode())
        self.pump(0.02)

    def click(self, x, y, button=0):
        self.send(0x12, struct.pack("<HHB", x, y, button))
        self.pump(0.02)

    def wheel(self, delta):
        self.send(0x13, struct.pack("<b", delta))
        self.pump(0.02)

    # -- the screen

    def texts(self):
        return [t[3] for t in self.module.screen()]

    def see(self, *wanted, seconds=3.0):
        for text in wanted:
            self.until(
                lambda text=text: any(text in t for t in self.texts()), f"no {text!r}", seconds
            )

    def gone(self, text):
        self.until(lambda: not any(text in t for t in self.texts()), f"{text!r} is still there")

    def is_at(self, name):
        return any(t[2] == ON_ACCENT and t[3] == name for t in self.module.screen())

    def at(self, name):
        self.until(lambda: self.is_at(name), f"{name} isn't selected")

    def pick(self, name, presses=80):
        """Moves down to that file or menu item"""
        for _ in range(presses):
            if self.is_at(name):
                return
            self.key(DOWN)
        raise AssertionError(f"{name} can't be selected; the screen: {self.texts()}")

    def enter(self, folder):
        self.pick(folder)
        self.key(ENTER)
        self.until(lambda: any(t.startswith("Files  ") and t.endswith("/" + folder)
                               for t in self.texts()), f"not in {folder}")
        self.until(lambda: "Loading..." not in self.texts(), "still loading")

    def files(self):
        """To the file list, from the Flipper's window"""
        self.key(TAB)
        self.see("Enter open")


CARD = {
    "/ext/subghz": None,
    "/ext/subghz/gate.sub": b"x" * 2000,
    "/ext/subghz/assets": None,
    "/ext/badusb": None,
    "/ext/badusb/demo.txt": b"REM",
    "/ext/nfc": None,
    "/ext/nfc/card.nfc": b"Filetype",
    "/ext/notes.txt": b"hello",
    "/ext/readme.xyz": b"?",
    "/ext/.hidden": b"",
    "/ext/apps": None,
    "/ext/apps/Games": None,
    "/ext/apps/Games/snake.fap": b"ELF",
    "/ext/full": None,
    "/ext/full/a.txt": b"",
}


def test_auto_shows_the_flipper_until_a_computer_connects(program):
    desk = Desk(program, CARD, viewer=False)
    desk.flipper.pump(0.3)
    assert desk.module.screen() == [], desk.module.screen()
    desk.module.do("viewer 1")
    desk.see("Files  /ext", "badusb", "76%", "14:05", "5.0 GB free")
    desk.until(lambda: desk.caps == 3, "no hello")
    desk.gone(".hidden")
    desk.module.do("viewer 0")
    desk.until(lambda: desk.module.screen() == [], "the desktop is still there")
    desk.close()


def test_viewer_gets_every_row(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.until(lambda: len(desk.rows) == 240, "rows are missing")
    assert desk.palette[ACCENT] == "ff8200", desk.palette
    # DT_C_PANEL: the hint bar has taken the place of the Flipper's screen
    desk.until(lambda: set(desk.rows[239]) == {2}, "the last row is another")
    desk.close()


def test_open_files_in_their_apps(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    for steps, wanted in [
        (["subghz", "gate.sub"], ("Sub-GHz", "/ext/subghz/gate.sub")),
        (["badusb", "demo.txt"], ("Bad KB", "/ext/badusb/demo.txt")),
        (["notes.txt"], ("/ext/apps/Tools/text_viewer.fap", "/ext/notes.txt")),
        (["apps", "Games", "snake.fap"], ("/ext/apps/Games/snake.fap", "")),
    ]:
        desk.files()
        for folder in steps[:-1]:
            desk.enter(folder)
        desk.pick(steps[-1])
        desk.key(ENTER)
        desk.until(lambda: desk.flipper.started, "nothing started")
        assert desk.flipper.started.pop() == wanted
        desk.see("Starting", "Arrows Enter Esc")  # the Flipper has the keys now
        desk.files()
        while "Files  /ext" not in desk.texts():
            desk.key(BACKSPACE)
        desk.key(SHIFT_TAB)
    desk.files()
    desk.pick("readme.xyz")
    desk.key(ENTER)
    desk.see("No app for .xyz files")
    desk.close()


def test_app_that_does_not_start(program):
    desk = Desk(program, CARD)
    desk.flipper.busy = True
    desk.see("badusb")
    desk.key(TAB, TAB, DOWN, ENTER)
    desk.see("Close the app on the Flipper first")
    assert desk.flipper.started == [("NFC", "")]
    desk.close()


def test_going_up_selects_the_folder_we_were_in(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.enter("nfc")
    desk.see("card.nfc")
    desk.key(BACKSPACE)
    desk.at("nfc")
    desk.close()


def test_a_folder_of_hundreds(program):
    files = {f"/ext/f{i * 7919 % 700:04d}.sub": b"" for i in range(700)}
    files["/ext/zoo"] = None
    desk = Desk(program, files)
    desk.see("zoo", "f0000.sub", seconds=10)
    desk.files()
    desk.type(" ")  # the large list
    desk.see("f0015.sub")
    seen = {t for t in desk.texts() if t.endswith(".sub")}
    while "f0300.sub" not in seen:
        desk.key(RIGHT)
        desk.until(lambda: "..." not in desk.texts(), "rows stay empty", 10)
        seen |= {t for t in desk.texts() if t.endswith(".sub")}
    assert {f"f{i:04d}.sub" for i in range(301)} <= seen, "some were skipped"
    desk.key(UP, UP)
    for _ in range(19):
        desk.key(LEFT)
        desk.until(lambda: "..." not in desk.texts(), "rows stay empty", 10)
    desk.see("zoo")
    desk.key(LEFT, UP)  # from the first to the last
    desk.see("f0699.sub", seconds=10)
    desk.key(DOWN)
    desk.see("f0000.sub", seconds=10)
    desk.type("F05")
    desk.type("3")
    desk.at("f0530.sub")
    desk.pump(1.1)  # then it is a new word
    desk.type("Z")
    desk.at("zoo")
    desk.key(ENTER, BACKSPACE)  # and typed before the folder is there
    desk.type("f01")
    desk.at("f0100.sub")
    desk.close()


def test_rename(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.pick("notes.txt")
    desk.key(ENTER, long=True)
    desk.see("Rename...")
    desk.pick("Rename...")
    desk.key(ENTER)
    desk.see("Rename to")
    desk.type("/")
    desk.key(ENTER)
    desk.see("in a name")
    desk.key(*[BACKSPACE] * 10)
    desk.type("README.xyz")  # the card doesn't tell cases apart
    desk.key(ENTER)
    desk.see("that name is taken", "Rename to")
    assert desk.flipper.files["/ext/readme.xyz"] == b"?"
    desk.key(BACKSPACE, BACKSPACE, BACKSPACE)
    desk.type("txt")
    desk.key(LEFT, LEFT, LEFT, LEFT)
    desk.type("-2")
    desk.key(ENTER)
    desk.see("Renamed to README-2.txt")
    assert desk.flipper.files["/ext/README-2.txt"] == b"hello"
    assert "/ext/notes.txt" not in desk.flipper.files
    desk.at("README-2.txt")
    desk.close()


def test_rename_to_another_case(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.pick("nfc")
    desk.key(ENTER, long=True)
    desk.pick("Rename...")
    desk.key(ENTER, *[BACKSPACE] * 3)
    desk.type("NFC")
    desk.key(ENTER)
    desk.see("Renamed to NFC")
    assert desk.flipper.files["/ext/NFC/card.nfc"] == b"Filetype"
    desk.close()


def test_delete_asks_first(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.pick("notes.txt")
    desk.key(ENTER, long=True)
    desk.pick("Delete...")
    desk.key(ENTER)
    desk.see("Delete this file?")
    desk.key(ENTER)  # Cancel comes first
    desk.gone("Delete this file?")
    assert "/ext/notes.txt" in desk.flipper.files
    desk.key(ENTER, long=True)
    desk.pick("Delete...")
    desk.key(ENTER, DOWN, ENTER)
    desk.see("Deleted notes.txt")
    assert "/ext/notes.txt" not in desk.flipper.files
    desk.until(lambda: "notes.txt" not in desk.texts(), "it is still listed")
    desk.close()


def test_delete_of_a_full_folder_asks_twice(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    for answer in (ENTER, DOWN):
        desk.pick("full")
        desk.key(ENTER, long=True)
        desk.pick("Delete...")
        desk.key(ENTER, DOWN, ENTER)
        desk.see("The folder isn't empty")
        assert "/ext/full/a.txt" in desk.flipper.files
        desk.key(answer)
        if answer == DOWN:
            desk.key(ENTER)
        desk.gone("The folder isn't empty")
    desk.see("Deleted full")
    assert not [p for p in desk.flipper.files if p.startswith("/ext/full")]
    assert "/ext/subghz/gate.sub" in desk.flipper.files
    desk.close()


def test_new_folder(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.key(ENTER, long=True)
    desk.pick("New folder...")
    desk.key(ENTER)
    desk.type("nfc")
    desk.key(ENTER)
    desk.see("that name is taken")
    desk.type(" new")
    desk.key(ENTER)
    desk.see("Made nfc new")
    assert "/ext/nfc new" in desk.flipper.files
    desk.at("nfc new")
    desk.close()


def test_settings_are_kept_on_the_card(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.key(TAB, TAB, UP, ENTER)
    desk.see("Start with", "Flipware VGM firmware")
    desk.key(RIGHT, RIGHT, DOWN, RIGHT, DOWN, DOWN, RIGHT)  # blue, 12 h, dot files
    desk.key(DOWN, DOWN, LEFT)  # no app in the first place
    desk.key(ESC)
    desk.see("2:05 PM", "Empty")
    desk.key(TAB, TAB)
    desk.files()
    desk.type(" ")
    desk.see(".hidden")
    desk.until(lambda: desk.palette[ACCENT] != "ff8200", "still orange")
    desk.until(lambda: CONFIG in desk.flipper.files, "nothing saved")
    text = desk.flipper.files[CONFIG].decode()
    for line in ("Colours: Blue", "Clock_12h: yes", "Hidden_files: yes", "Dock_1: -", "Dock_2: NFC"):
        assert line + "\n" in text, text
    files = desk.flipper.files
    desk.close()

    desk = Desk(program, files)
    desk.see("2:05 PM", "Empty")
    desk.files()
    desk.type(" ")
    desk.see(".hidden")
    desk.close()


def test_broken_settings_file(program):
    files = {**CARD, "/ext/apps_data": None, "/ext/apps_data/vgm_desktop": None}
    junk = b"Colours: Pink\r\nStart: Desktop\r\nDock_9: x\nDock_2: " + b"y" * 300 + b"\n\0\xff: \nClock_12h: yes"
    desk = Desk(program, {**files, CONFIG: junk}, viewer=False)
    # Start: Desktop holds without a computer, too
    desk.see("2:05 PM", "NFC", "connect the module's USB-C")
    desk.close()


def test_start_with_the_flippers_screen(program):
    files = {**CARD, "/ext/apps_data": None, "/ext/apps_data/vgm_desktop": None}
    desk = Desk(program, {**files, CONFIG: b"Start: Flipper screen\n"})
    desk.see("Tab = desktop")
    desk.key(DOWN, ENTER, ESC)
    desk.until(lambda: desk.flipper.pressed == ["down", "ok", "back"], desk.flipper.pressed)
    desk.key(TAB)
    desk.see("Files  /ext", "badusb")
    desk.close()


def test_put_a_file_under_apps(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.enter("subghz")
    desk.pick("gate.sub")
    desk.key(ENTER, long=True)
    desk.pick("Put under Apps...")
    desk.key(ENTER)
    desk.see("In place of", "3  RFID")
    desk.pick("3  RFID")
    desk.key(ENTER)
    desk.see("gate")
    desk.until(lambda: CONFIG in desk.flipper.files, "nothing saved")
    assert b"Dock_3: /ext/subghz/gate.sub\n" in desk.flipper.files[CONFIG]
    desk.key(TAB, DOWN, DOWN, ENTER)
    desk.until(lambda: desk.flipper.started, "nothing started")
    assert desk.flipper.started == [("Sub-GHz", "/ext/subghz/gate.sub")]
    desk.close()


def test_keys_and_typing_on_the_flipper(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.key(UP, DOWN, LEFT, RIGHT, ENTER, ESC)
    desk.key(ENTER, ESC, long=True)
    desk.until(lambda: len(desk.flipper.pressed) == 8, desk.flipper.pressed)
    assert desk.flipper.pressed == ["up", "down", "left", "right", "ok", "back", "OK", "BACK"]
    assert desk.flipper.typed == ""
    desk.type("Garage 2")
    desk.type("x" * 59)
    desk.key(LEFT, BACKSPACE, ENTER, ENTER)
    desk.until(lambda: len(desk.flipper.pressed) == 9, desk.flipper.pressed)
    assert desk.flipper.typed == "Garage 2" + "x" * 59 + "\x14\b\r"
    assert desk.flipper.pressed[8] == "ok"  # nothing is being typed any more
    desk.close()


def test_much_typing_while_the_screen_changes(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    flipper = desk.flipper
    flipper.ack_after, flipper.patience = 0.005, 0.25
    desk.type("y" * 59)
    for i in range(4):
        flipper.send_screen(i)
    desk.until(lambda: len(flipper.typed) == 59, flipper.typed)
    assert flipper.connections == 1
    desk.close()


def test_mouse_on_the_flipper(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    for button in (0, 1, 2):
        desk.click(100, 100, button)
    desk.wheel(2)
    desk.wheel(-1)
    desk.until(lambda: len(desk.flipper.pressed) == 6, desk.flipper.pressed)
    assert desk.flipper.pressed == ["ok", "OK", "back", "down", "down", "up"]
    desk.close()


def test_mouse_in_the_file_list(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    row = 169 + 12 + 5
    names = [t for t in desk.texts() if "/ext/" + t in desk.flipper.files]
    desk.click(50, row + 11)
    desk.see("Enter open")
    desk.at(names[1])
    desk.wheel(3)
    desk.click(50, row + 22)
    desk.at("notes.txt")
    desk.click(50, row, 2)
    desk.see("Rename...")
    desk.click(2, 100)  # beside the menu
    desk.gone("Rename...")
    assert not desk.flipper.pressed and not desk.flipper.started
    desk.close()


def test_locked_with_a_pin(program):
    desk = Desk(program, CARD, locked=True)
    desk.see("Locked: enter the PIN on the Flipper")
    assert not desk.flipper.lists
    desk.key(TAB, TAB, ENTER)
    desk.type("ls")
    desk.click(300, 60)
    desk.pump(0.2)
    texts = desk.texts()
    assert texts == ["Locked: enter the PIN on the Flipper"], texts
    assert not desk.flipper.started
    desk.flipper.lock(False)
    desk.see("Files  /ext", "badusb", "76%", "14:05")

    desk.files()
    desk.key(ENTER, long=True)
    desk.see("New folder...")
    desk.flipper.lock(True)
    desk.see("Locked: enter the PIN on the Flipper")
    assert len(desk.texts()) == 1
    lists = len(desk.flipper.lists)
    desk.key(ENTER, DOWN, ENTER)
    desk.pump(0.2)
    assert len(desk.flipper.lists) == lists and not desk.flipper.started
    desk.flipper.lock(False)
    desk.see("Files  /ext", "badusb")
    desk.gone("New folder...")
    assert desk.flipper.connections == 1
    desk.close()


def test_locked_without_a_pin(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.flipper.lock(True, pin=False)
    desk.pump(0.2)
    desk.see("Files  /ext", "badusb")
    desk.close()


def test_colours_from_the_flipper(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.until(lambda: len(desk.rows) == 240, "no picture yet")
    colour = 1 | 0x12 << 8 | 0xC0 << 16 | 0xFE << 24
    desk.flipper.colours = field(3, colour) + field(4, 0)
    desk.flipper.send_screen()
    desk.until(lambda: desk.palette[11][:2] == "10", desk.palette)
    assert desk.palette[11] == "10c3ff", desk.palette  # what RGB565 leaves of it
    desk.until(lambda: len(desk.rows) == 240, "not every row came again")
    before = desk.hellos
    desk.flipper.colours = field(3, 2)  # rainbow
    desk.flipper.send_screen()
    desk.pump(2.2)
    assert 3 <= desk.hellos - before <= 6, desk.hellos - before
    desk.close()


def test_another_view_in_place_of_the_desktop(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.module.do("view")
    desk.until(lambda: desk.rows.get(239) == bytes([ACCENT]) * 320, "the view isn't drawn")
    desk.key(LEFT)
    desk.type("ab")
    desk.click(5, 6, 2)
    desk.wheel(-1)
    for told in ("view key 3 0", "view text ab", "view click 5 6 2", "view wheel -1"):
        desk.module.expect(told, pump=desk.flipper.pump)
    desk.flipper.lock(True)
    desk.see("Locked: enter the PIN on the Flipper")
    desk.until(lambda: desk.rows.get(239) != bytes([ACCENT]) * 320, "the view is still there")
    desk.flipper.lock(False)
    desk.until(lambda: desk.rows.get(239) == bytes([ACCENT]) * 320, "the view isn't back")
    desk.key(ESC)
    desk.module.expect("view closed", pump=desk.flipper.pump)
    desk.see("Files  /ext", "badusb")
    desk.until(lambda: desk.rows.get(239) == bytes([2]) * 320, "the desktop isn't back")
    desk.close()


def test_pins_on_the_big_screen(program):
    """The Bench's live picture of the demo signals: a UART on GPIO 16"""
    desk = Desk(program, CARD)
    desk.see("badusb")

    def job(*request):
        return desk.flipper.run(BENCH, bytes(request), 6)[0]

    assert job(0x31, 1) != 0  # a key, and nothing is open
    assert job(0x30, 1) == 0
    desk.see("VGM Bench", "GPIO 16", "GPIO 26", "100 us/div", "no trigger", "live")
    desk.until(lambda: len(set(desk.rows.get(30, b"")[70:])) > 1, "no waveform")
    # The keyboard, the Flipper and the mouse all work it.
    desk.key(RIGHT)
    desk.see("200 us/div")
    assert job(0x31, 4) == 0
    desk.see("500 us/div")
    desk.wheel(-1)
    desk.see("200 us/div")
    desk.key(ENTER)
    desk.see("GPIO 16 rising", "triggered")
    desk.key(ENTER)
    desk.see("GPIO 16 falling")
    desk.click(20, 60)
    desk.see("GPIO 17 falling")
    desk.type(" ")
    desk.see("hold")
    desk.type(" ")
    desk.see("triggered")
    # Whoever captures goes first; the picture comes back after it.
    start = struct.pack("<BHIIIHHHHH", 1, 1, 1000000, 200000, 0, 0, 0, 0, 0, 0)
    assert desk.flipper.run(BENCH, start, 6)[0] == 0
    desk.see("in use")
    assert job(5) == 0
    desk.see("triggered")
    desk.key(ESC)
    desk.see("Files  /ext", "badusb")
    assert job(0x31, 1) != 0
    # From the Flipper: on and off
    assert job(0x30, 1) == 0
    desk.see("VGM Bench")
    assert job(0x30, 0) == 0
    desk.see("Files  /ext", "badusb")
    # It doesn't stay without the Flipper: on HDMI nobody could close it.
    assert job(0x30, 1) == 0
    desk.see("VGM Bench")
    desk.flipper.start()
    desk.flipper.send_screen()
    desk.see("Files  /ext", "badusb")
    desk.close()


def test_card_taken_out(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.pick("nfc")
    desk.flipper.card = False
    desk.key(ENTER)
    desk.see("No SD card")
    desk.close()


def test_stock_flipper(program):
    desk = Desk(program, CARD, knows_coproc=False)
    desk.see("badusb")
    desk.type("abc")
    desk.see("Typing needs Flipware")
    desk.key(BACKSPACE)
    desk.until(lambda: desk.flipper.pressed == ["back"], desk.flipper.pressed)
    assert desk.flipper.typed == ""
    desk.close()


def test_everything_comes_back_after_a_link_loss(program):
    desk = Desk(program, CARD)
    desk.see("badusb")
    desk.files()
    desk.key(ENTER, long=True)
    time.sleep(0.7)
    desk.flipper.start()
    desk.flipper.send_screen()
    desk.see("Files  /ext", "badusb", "76%")
    desk.close()


def test_screen_stream_beside_everything(program):
    files = {f"/ext/{i}.ir": bytes(i) for i in range(400)}
    desk = Desk(program, files)
    desk.see("0.ir")
    desk.files()
    for i in range(60):
        desk.flipper.send_screen(i)
        desk.key(RIGHT if i % 3 else UP)
    desk.pump(0.5)
    assert desk.flipper.connections == 1
    desk.close()


if __name__ == "__main__":
    import sys

    sys.exit(main(globals()))
