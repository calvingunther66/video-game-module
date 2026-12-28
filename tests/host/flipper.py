"""The Flipper's end of the expansion link, enough of it to test the VGM's end:
the handshake, statuses, an RPC session with a screen stream, and Coproc jobs
and events. Frames are documented in Flipware's ExpansionModules.md."""
import select
import socket
import struct
import subprocess
import tempfile
import time

HEARTBEAT, STATUS, BAUD, CONTROL, DATA, COPROC = 1, 2, 3, 4, 5, 6
REQUEST, FIRST, LAST, ERROR = 1, 2, 4, 8
HELLO = 0xFF
CHUNK = 56

EMPTY, PING, STREAM_START, FRAME, INPUT, DISPLAY_START, DISPLAY_STOP = 4, 5, 20, 22, 23, 26, 27
LIST, LISTED, READ, READ_ANSWER, WRITE, DELETE, MKDIR = 7, 8, 9, 10, 11, 12, 13
APP_START, STAT, STAT_ANSWER, INFO, INFO_ANSWER, RENAME = 16, 24, 25, 28, 29, 30
DATETIME, DATETIME_ANSWER, POWER, POWER_ANSWER, ASCII = 35, 36, 44, 45, 100
IS_LOCKED, LOCK_SUBSCRIBE, LOCK_STATUS = 66, 68, 70
# command_status
ERROR_ANY, ERROR_EXIST, ERROR_NOT_EXIST, ERROR_BUSY, ERROR_NOT_EMPTY = 1, 6, 7, 17, 18


class LinkLost(Exception):
    pass


def frame(kind, body=b""):
    data = bytes([kind]) + body
    check = 0
    for b in data:
        check ^= b
    return data + bytes([check])


def varint(n):
    out = b""
    while n > 127:
        out += bytes([n & 127 | 128])
        n >>= 7
    return out + bytes([n])


def field(number, value):
    if isinstance(value, int):
        return varint(number << 3) + varint(value)
    return varint(number << 3 | 2) + varint(len(value)) + value


def read_varint(data, at):
    value = shift = 0
    while True:
        b = data[at]
        at += 1
        value |= (b & 127) << shift
        shift += 7
        if b < 128:
            return value, at


def fields(data):
    out, at = {}, 0
    while at < len(data):
        key, at = read_varint(data, at)
        value, at = read_varint(data, at)
        if key & 7 == 2:
            value, at = data[at : at + value], at + value
        out[key >> 3] = value
    return out


class Module:
    """The simulated VGM: its link and what it tells about its hardware"""

    def __init__(self, program, link=None):
        ours, theirs = (link, link) if link else socket.socketpair()
        self.display, display = socket.socketpair()
        self.errors = tempfile.TemporaryFile()
        # bash puts the sockets on file descriptors 3 and 4
        self.process = subprocess.Popen(
            ["bash", "-c", f'exec "$0" 3<&{theirs.fileno()} 4<&{display.fileno()}', program],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self.errors,
            pass_fds=[theirs.fileno(), display.fileno()],
        )
        if not link:
            theirs.close()
        display.close()
        self.link = ours
        self.text = b""
        self.lines = []

    def read_lines(self, seconds=0.0):
        if select.select([self.process.stdout], [], [], seconds)[0]:
            self.text += self.process.stdout.read1(65536)
        *done, self.text = self.text.split(b"\n")
        self.lines += [line.decode() for line in done]

    def expect(self, wanted, seconds=2.0, pump=None):
        """The next line that starts so; the ones before it are dropped"""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.read_lines(0.005)
            if pump:
                pump(0.005)
            while self.lines:
                line = self.lines.pop(0)
                if line.startswith(wanted):
                    return line
        raise AssertionError(f"the module did not say {wanted!r}")

    def screen(self):
        """The texts on the desktop's screen, as (x, y, colour, text)"""
        self.lines.clear()
        self.process.stdin.write(b"screen\n")
        self.process.stdin.flush()
        texts = []
        while True:
            self.read_lines(1)
            while self.lines:
                line = self.lines.pop(0)
                if line == "ok":
                    return texts
                if line.startswith("text "):
                    _, x, y, colour, text = line.split(" ", 4)
                    texts.append((int(x), int(y), int(colour), text))

    def do(self, command):
        self.process.stdin.write(command.encode() + b"\n")
        self.process.stdin.flush()
        return self.expect(("ok", "event"))

    def close(self):
        try:
            self.link.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.link.close()
        self.display.close()
        self.process.stdin.close()
        self.process.stdout.close()
        code = self.process.wait(5)
        self.errors.seek(0)
        # FreeRTOS's POSIX port warns about stacks too small for a thread.
        errors = [e for e in self.errors.read().decode().splitlines() if "[WARN]" not in e]
        self.errors.close()
        assert code == 0 and not errors, f"the module ended with {code}: {errors}"


class Flipper:
    """knows_coproc=False: a stock Flipper, which drops the link when it gets
    a frame of a type it doesn't know"""

    def __init__(self, module, knows_coproc=True, window=6, refuse_events=()):
        self.module = module
        self.knows_coproc = knows_coproc
        self.window = window
        self.refuse_events = set(refuse_events)
        self.ack_after = 0  # seconds until it confirms a data frame
        self.patience = 2.0  # seconds it waits for a status; a real one: 0.25
        self.job = 0
        self.connections = 0
        self.stats = {"most unconfirmed": 0, "heartbeats": 0}
        self.reset()

    def reset(self):
        self.buffer = b""
        self.statuses = []
        self.rpc = b""
        self.rpc_requests = []
        self.streaming = False
        self.hello = None
        self.results = {}
        self.events = []
        self.message = None
        self.answering = False

    # -- bytes and frames

    def send(self, data):
        try:
            self.module.link.sendall(data)
        except OSError:
            raise LinkLost("the module is gone") from None

    def read_bytes(self, seconds):
        if select.select([self.module.link], [], [], seconds)[0]:
            data = self.module.link.recv(65536)
            if not data:
                raise LinkLost("the module is gone")
            self.buffer += data

    def next_frame(self):
        b = self.buffer
        if not b:
            return None
        sizes = {HEARTBEAT: 0, STATUS: 1, BAUD: 4, CONTROL: 1}
        if b[0] in sizes:
            size = sizes[b[0]]
        elif b[0] == DATA:
            if len(b) < 2:
                return None
            size = 1 + b[1]
        elif b[0] == COPROC and self.knows_coproc:
            if len(b) < 10:
                return None
            size = 9 + b[9]
        else:
            raise LinkLost(f"unknown frame {b[0]:#x}")
        if len(b) < size + 2:
            return None
        self.buffer = b[size + 2 :]
        assert frame(b[0], b[1 : 1 + size]) == b[: size + 2], "bad checksum"
        return b[0], b[1 : 1 + size]

    def pump(self, seconds):
        """Handles what comes within that time"""
        end = time.monotonic() + seconds
        while True:
            count = 0
            while True:
                got = self.next_frame()
                if not got:
                    break
                count += got[0] == COPROC
                self.stats["most unconfirmed"] = max(self.stats["most unconfirmed"], count)
                self.handle(*got)
            if self.rpc_requests and not self.answering:
                self.answering = True
                try:
                    self.answer_rpc()
                finally:
                    self.answering = False
            left = end - time.monotonic()
            if left <= 0:
                return
            self.read_bytes(min(left, 0.01))

    def handle(self, kind, body):
        if kind == HEARTBEAT:
            self.stats["heartbeats"] += 1
            self.send(frame(HEARTBEAT))
        elif kind == STATUS:
            self.statuses.append(body[0])
        elif kind == DATA:
            time.sleep(self.ack_after)
            self.send(frame(STATUS, b"\0"))
            self.rpc += body[1:]
            self.read_rpc()
        elif kind == CONTROL:
            self.send(frame(STATUS, b"\0"))
        elif kind == COPROC:
            self.send(frame(STATUS, bytes([self.coproc_chunk(body)])))
        else:
            raise LinkLost(f"unexpected frame {kind}")

    def wait(self, ready, what, seconds=2.0):
        end = time.monotonic() + seconds
        while not ready():
            assert time.monotonic() < end, f"no {what}"
            self.pump(0.002)
        return ready()

    def wait_status(self):
        self.wait(lambda: self.statuses, "status", self.patience)
        return self.statuses.pop(0)

    # -- the session

    def connect(self, attempts=6):
        """Answers the module's call; ends with the baud rate agreed on"""
        for _ in range(attempts):
            self.reset()
            end = time.monotonic() + 3
            while b"\xf0" not in self.buffer:
                assert time.monotonic() < end, "the module does not call"
                self.read_bytes(0.05)
            self.buffer = b""
            self.send(frame(HEARTBEAT))
            try:
                while True:
                    # It may have called again before the heartbeat got there.
                    self.buffer = self.buffer.lstrip(b"\xf0")
                    if got := self.next_frame():
                        break
                    assert time.monotonic() < end, "no baud rate request"
                    self.read_bytes(0.05)
            except LinkLost:
                got = [None]  # the end of what it sent before it called
            if got[0] != BAUD:
                continue
            self.baud = struct.unpack("<I", got[1])[0]
            self.send(frame(STATUS, b"\0"))
            self.connections += 1
            return
        raise AssertionError("no connection")

    def start(self):
        """Up to the screen stream, trying again as often as the module calls"""
        for _ in range(6):
            try:
                self.connect()
                self.wait(lambda: self.streaming, "screen stream", 4)
                return
            except LinkLost:
                continue
        raise AssertionError("no session")

    # -- RPC

    def read_rpc(self):
        while self.rpc:
            try:
                size, at = read_varint(self.rpc, 0)
            except IndexError:
                return
            if len(self.rpc) < at + size:
                return
            message, self.rpc = fields(self.rpc[at : at + size]), self.rpc[at + size :]
            self.rpc_requests.append(message)

    def answer_rpc(self):
        while self.rpc_requests:
            message = self.rpc_requests.pop(0)
            command = message.get(1, 0)
            if self.answer_more(command, message):
                continue
            self.write_rpc(field(1, command) + field(EMPTY, b""))
            if DISPLAY_START in message:
                for kind in (0, 1):  # a button is pressed and released
                    body = field(1, 4) + (field(2, kind) if kind else b"")
                    self.write_rpc(field(INPUT, body))
            elif STREAM_START in message:
                self.streaming = True

    def answer_more(self, command, message):
        """For a test that wants more than an empty answer: true if it gave one"""
        return False

    def write_rpc(self, main):
        data = varint(len(main)) + main
        # No answer to a request may come in between the pieces.
        before, self.answering = self.answering, True
        try:
            for at in range(0, len(data), 64):
                piece = data[at : at + 64]
                self.send(frame(DATA, bytes([len(piece)]) + piece))
                assert self.wait_status() == 0, "data frame refused"
        finally:
            self.answering = before

    def send_screen(self, first_byte):
        self.write_rpc(field(FRAME, field(1, bytes([first_byte]) + bytes(1023))))

    # -- Coproc

    def coproc_chunk(self, body):
        job, task, flags, seq, total, size = struct.unpack("<HBBHHB", body[:9])
        payload = body[9:]
        assert size == len(payload) <= CHUNK
        assert bool(flags & FIRST) == (seq == 0) and bool(flags & LAST) == (seq == total - 1)
        if flags & REQUEST and task in self.refuse_events:
            return 1
        if flags & FIRST:
            self.message = [job, 0, b""]
        if not self.message or self.message[0] != job or self.message[1] != seq:
            self.message = None
            return 1
        self.message[1] += 1
        self.message[2] += payload
        if flags & LAST:
            data, self.message = self.message[2], None
            if flags & REQUEST:
                self.events.append((task, data))
            elif job == 0:
                self.hello = data
            else:
                self.results[job] = None if flags & ERROR else data
        return 0

    def chunks(self, task, data, job=None):
        if job is None:
            self.job = job = self.job % 65535 + 1
        total = max(1, -(-len(data) // CHUNK))
        for seq in range(total):
            flags = REQUEST | self.window << 4
            flags |= (FIRST if seq == 0 else 0) | (LAST if seq == total - 1 else 0)
            piece = data[seq * CHUNK : (seq + 1) * CHUNK]
            head = struct.pack("<HBBHHB", job, task, flags, seq, total, len(piece))
            yield frame(COPROC, head + piece)

    def submit(self, task, data, window=1):
        """Sends a job. -> the statuses that weren't 0"""
        refused, waiting = [], 0
        for chunk in self.chunks(task, data):
            self.send(chunk)
            waiting += 1
            if waiting == window:
                refused += [s for s in (self.wait_status() for _ in range(waiting)) if s]
                waiting = 0
        return refused + [s for s in (self.wait_status() for _ in range(waiting)) if s]

    def run(self, task, data, window=1, seconds=2.0):
        """-> the job's result, None if it failed"""
        assert not self.submit(task, data, window), "job refused"
        self.wait(lambda: self.job in self.results, f"result of task {task}", seconds)
        return self.results.pop(self.job)

    def subscribe(self, *tasks):
        mask = sum(1 << task for task in tasks)
        return struct.unpack("<I", self.run(5, struct.pack("<I", mask)))[0]
