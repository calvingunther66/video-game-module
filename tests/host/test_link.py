#!/usr/bin/env python3
"""Tests of the link and the coprocessor against the simulated module.

    test_link.py PROGRAM [test name...]"""
import struct
import sys
import time
import traceback
import zlib
from concurrent.futures import ThreadPoolExecutor

from flipper import COPROC, FIRST, LAST, REQUEST, Flipper, LinkLost, Module, frame

CRC, COMPRESS, DECOMPRESS, HID, GPIO, EVENTS, _, BUS, BENCH = range(9)


def session(program, **how):
    module = Module(program)
    flipper = Flipper(module, **how)
    flipper.start()
    return module, flipper


def test_hello(program):
    module, flipper = session(program)
    assert flipper.baud == 2_000_000
    version, major, minor, patch, mask, most, window, features, baud = struct.unpack(
        "<BBBBIHBBI", flipper.hello
    )
    assert version == 2
    assert f"{major}.{minor}.{patch}" == open(f"{sys.path[0]}/../../VERSION").read().strip()
    assert mask & 0x1BF == 0x1BF, hex(mask)
    assert (most, window, features & 3, baud) == (4096, 8, 3, 2_000_000)
    assert flipper.connections == 1
    module.close()


def test_stock_flipper_gets_the_mirror(program):
    module, flipper = session(program, knows_coproc=False)
    # two hellos are lost on it, then the module does without
    assert flipper.connections == 3, flipper.connections
    flipper.send_screen(7)
    module.expect("frame 0 7", pump=flipper.pump)
    flipper.pump(0.6)
    flipper.send_screen(8)
    module.expect("frame 0 8", pump=flipper.pump)
    module.close()


def test_screen_stream(program):
    module, flipper = session(program)
    for i in range(1, 30):
        flipper.send_screen(i)
    module.expect("frame 0 29", pump=flipper.pump)
    module.close()


def test_link_loss_and_return(program):
    module, flipper = session(program)
    time.sleep(0.6)  # the Flipper is busy for longer than the module waits
    flipper.start()
    assert flipper.hello
    assert flipper.run(CRC, b"123456789") == struct.pack("<I", 0xCBF43926)
    module.close()


def test_jobs(program):
    module, flipper = session(program)
    for size in (0, 1, 55, 56, 57, 112, 1000, 4096):
        data = bytes(i * 7 & 255 for i in range(size))
        for window in (1, 3, 8):
            got = flipper.run(CRC, data, window)
            assert got == struct.pack("<I", zlib.crc32(data)), (size, window)
    module.close()


def test_result_window(program):
    data = bytes(i // 9 & 255 for i in range(4000))
    for window in (0, 1, 6):
        module, flipper = session(program, window=window)
        packed = flipper.run(COMPRESS, data, 8)
        assert packed and len(packed) < len(data)
        flipper.stats["most unconfirmed"] = 0
        assert flipper.run(DECOMPRESS, packed, 8) == data
        assert flipper.stats["most unconfirmed"] <= max(1, window), flipper.stats
        module.close()


def test_job_beside_the_screen_stream(program):
    module, flipper = session(program)
    data = bytes(2000)
    for i in range(20):
        assert not flipper.submit(CRC, data, 8)
        flipper.send_screen(i)
        job = flipper.job
        flipper.wait(lambda job=job: job in flipper.results, "result")
        assert flipper.results.pop(job) == struct.pack("<I", zlib.crc32(data))
    module.expect("frame 0 19", pump=flipper.pump)
    module.close()


def test_latency(program):
    module, flipper = session(program)
    start = time.monotonic()
    for _ in range(50):
        flipper.run(CRC, b"x")
    each = (time.monotonic() - start) / 50
    # The simulated UART is only looked at every millisecond. Without the
    # wake-up from compute_task this is above 5 ms.
    assert each < 0.005, f"{each * 1000:.1f} ms"
    module.close()


def test_unknown_and_malformed_jobs(program):
    module, flipper = session(program)
    assert flipper.run(31, b"abc") is None
    assert flipper.run(200, b"abc") is None
    assert flipper.run(DECOMPRESS, b"\x01\x00\xff\xff123") is None
    assert flipper.run(GPIO, b"ab") is None
    assert flipper.run(EVENTS, b"ab") is None
    assert flipper.run(CRC, b"") == bytes(4)
    module.close()


def test_chunk_out_of_order(program):
    module, flipper = session(program)
    chunks = list(flipper.chunks(CRC, bytes(200)))
    flipper.send(chunks[0] + chunks[2] + chunks[3])
    assert [flipper.wait_status() for _ in range(3)] == [0, 1, 1]
    assert flipper.run(CRC, b"123456789") == struct.pack("<I", 0xCBF43926)
    assert flipper.connections == 1
    module.close()


def test_too_big_a_job(program):
    module, flipper = session(program)
    assert flipper.submit(CRC, bytes(4097), 8)
    flipper.pump(0.05)
    assert flipper.job not in flipper.results
    assert flipper.run(CRC, bytes(4096), 8)
    module.close()


def test_result_that_the_flipper_refuses(program):
    module, flipper = session(program)
    whole = flipper.coproc_chunk
    flipper.coproc_chunk = lambda body: 1  # out of memory, say
    assert not flipper.submit(CRC, b"abc")
    flipper.pump(0.1)
    flipper.coproc_chunk = whole
    assert flipper.run(CRC, b"123456789") == struct.pack("<I", 0xCBF43926)
    assert flipper.connections == 1
    module.close()


def test_events_only_when_wanted(program):
    module, flipper = session(program)
    assert module.do("event 4 10") == "event dropped"
    assert flipper.subscribe(GPIO, 30) == 1 << GPIO  # there is no task 30
    for size in (0, 10, 300, 4096):
        assert module.do(f"event 4 {size}") == "event sent"
        task, data = flipper.wait(lambda: flipper.events, "event")[0]
        assert (task, data) == (GPIO, bytes(i & 255 for i in range(size)))
        flipper.events.clear()
    assert module.do("event 3 10") == "event dropped"
    flipper.subscribe()
    assert module.do("event 4 10") == "event dropped"
    module.close()


def test_refused_event_ends_the_subscription(program):
    module, flipper = session(program, refuse_events=[GPIO])
    flipper.subscribe(GPIO, HID)
    assert module.do("event 4 10") == "event sent"
    flipper.pump(0.1)
    assert module.do("event 4 10") == "event dropped"
    assert module.do("event 3 10") == "event sent"
    assert flipper.connections == 1
    module.close()


def test_events_keep_coming_after_a_link_loss(program):
    module, flipper = session(program)
    flipper.subscribe(GPIO)
    time.sleep(0.6)
    flipper.start()
    assert module.do("event 4 10") == "event sent"
    flipper.wait(lambda: flipper.events, "event")
    module.close()


def test_event_queue_has_an_end(program):
    module, flipper = session(program)
    flipper.subscribe(GPIO)
    sent = [module.do("event 4 4096") for _ in range(20)]
    assert "event dropped" in sent, sent
    flipper.pump(0.5)
    assert len(flipper.events) == sent.count("event sent")
    module.close()


def record(op, pin, arg=0):
    return bytes([op, pin, arg])


def results(data):
    return [struct.unpack("<BH", data[i : i + 3]) for i in range(0, len(data), 3)]


MODE, WRITE, READ, ADC, EDGE = range(5)
IN, OUT, UP, DOWN = range(4)


def test_gpio(program):
    module, flipper = session(program)
    module.do("wire 16 17")
    module.do("adc 27 2048")
    got = flipper.run(
        GPIO,
        record(MODE, 16, OUT)
        + record(MODE, 17, DOWN)
        + record(READ, 17)
        + record(WRITE, 16, 1)
        + record(READ, 17)
        + record(ADC, 27)
        + record(READ, 1)  # the link's own pin
        + record(MODE, 8, OUT)  # HDMI
        + record(WRITE, 17, 1)
        + record(ADC, 22)
        + record(MODE, 22, 9)
        + record(9, 22),
    )
    assert results(got) == [
        (0, 0), (0, 0), (0, 0), (0, 0), (0, 1), (0, 2048),
        (1, 0), (1, 0), (5, 0), (4, 0), (3, 0), (2, 0),
    ], results(got)  # fmt: skip
    module.close()


def test_gpio_batch_of_a_whole_message(program):
    module, flipper = session(program)
    records = record(READ, 22) * (4096 // 3)
    assert flipper.run(GPIO, records, 8) == bytes(len(records))
    module.close()


def edges(flipper, count):
    flipper.wait(lambda: sum(len(d) for _, d in flipper.events) >= 6 * count, "edges")
    data = b"".join(data for task, data in flipper.events if task == GPIO)
    flipper.events.clear()
    return [struct.unpack("<BBI", data[i : i + 6]) for i in range(0, len(data), 6)]


def test_gpio_edges(program):
    module, flipper = session(program)
    flipper.subscribe(GPIO)
    setup = record(MODE, 22, DOWN) + record(EDGE, 22, 3) + record(MODE, 23, UP) + record(EDGE, 23, 2)
    assert results(flipper.run(GPIO, setup)) == [(0, 0)] * 4
    module.do("pin 22 1")
    module.do("pin 22 0")
    module.do("pin 23 0")
    module.do("pin 23 1")  # only falling edges are watched there
    module.do("pin 22 1")
    got = edges(flipper, 4)
    assert [e[:2] for e in got] == [(22, 1), (22, 0), (23, 0), (22, 1)], got
    assert [e[2] for e in got] == sorted(e[2] for e in got)

    assert results(flipper.run(GPIO, record(EDGE, 22, 0))) == [(0, 0)]
    module.do("pin 22 0")
    module.do("pin 23 0")
    assert [e[:2] for e in edges(flipper, 1)] == [(23, 0)]
    assert results(flipper.run(GPIO, record(EDGE, 22, 4) + record(EDGE, 5, 1))) == [(3, 0), (1, 0)]
    module.close()


def test_gpio_edges_are_lost_loudly(program):
    module, flipper = session(program)
    flipper.subscribe(GPIO)
    module.do("wire 16 17")
    # 200 edges in one job, more than there is room for
    batch = record(MODE, 16, OUT) + record(MODE, 17, DOWN) + record(EDGE, 17, 3)
    batch += (record(WRITE, 16, 1) + record(WRITE, 16, 0)) * 600
    flipper.run(GPIO, batch, 8)
    flipper.pump(0.3)
    data = b"".join(data for _, data in flipper.events)
    assert 0xFF in data[0::6], "nothing says that edges were lost"
    module.close()


RELEASE, PWM, NONE = 0x00, 0x10, 0xFF
I2C_OPEN, I2C_TRANSFER, I2C_SCAN = 0x20, 0x21, 0x22
SPI_OPEN, SPI_TRANSFER, UART_OPEN, UART_WRITE = 0x30, 0x31, 0x40, 0x41


def op(code, form="", *values, more=b""):
    payload = struct.pack("<" + form, *values) + more
    return struct.pack("<BH", code, len(payload)) + payload


def bus(flipper, *ops):
    """Runs the ops in one job: [(status, bytes)]"""
    got, out = flipper.run(BUS, b"".join(ops)), []
    while got:
        status, size = struct.unpack("<BH", got[:3])
        out.append((status, got[3 : 3 + size]))
        got = got[3 + size :]
    return out


def test_bus_pwm(program):
    module, flipper = session(program)
    assert bus(flipper, op(PWM, "BIH", 16, 1000, 2500)) == [(0, struct.pack("<I", 1001))]
    module.expect("pwm 16 1000 2500")
    got = bus(
        flipper,
        op(PWM, "BIH", 17, 2000, 1),  # 16 and 17 have one counter
        op(PWM, "BIH", 17, 1000, 1),
        op(PWM, "BIH", 24, 1000, 1),  # the HDMI clock's
        op(PWM, "BIH", 9, 1000, 1),
        op(PWM, "BIH", 21, 0, 1),
        op(PWM, "BIH", 21, 1000, 10001),
        op(I2C_OPEN, "BBI", 16, 17, 100000),
        op(RELEASE, "B", 16),
        op(PWM, "BI", 21, 1000),
        op(0x7F),
    )
    assert [status for status, _ in got] == [9, 0, 1, 1, 3, 3, 4, 0, 3, 2], got
    module.expect("pwm 16 off")
    # Setting the mode ends it as well, and then the pin is free for others
    assert results(flipper.run(GPIO, record(MODE, 17, OUT))) == [(0, 0)]
    module.expect("pwm 17 off")
    assert bus(flipper, op(I2C_OPEN, "BBI", 16, 17, 100000))[0][0] == 0
    module.close()


def test_bus_i2c(program):
    module, flipper = session(program)
    got = bus(
        flipper,
        op(I2C_TRANSFER, "BBHB", 0, 0x50, 1, 10),  # not open
        op(I2C_OPEN, "BBI", 17, 16, 100000),  # the wrong way round
        op(I2C_OPEN, "BBI", 16, 17, 0),
        op(I2C_OPEN, "BBI", 22, 23, 400000),
        op(I2C_SCAN, "B", 1),
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 0, 10, more=b"\x10hello"),
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 5, 10, more=b"\x10"),
        op(I2C_TRANSFER, "BBHB", 1, 0x51, 5, 10, more=b"\x10"),
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 0, 10),
        op(I2C_TRANSFER, "BBHB", 1, 0x03, 1, 10),
        op(I2C_TRANSFER, "BBHB", 2, 0x50, 1, 10),
    )
    assert got == [
        (5, b""), (1, b""), (3, b""), (0, struct.pack("<BI", 1, 400000)), (0, b"\x50"),
        (0, b""), (0, b"hello"), (6, b""), (3, b""), (3, b""), (3, b""),
    ], got  # fmt: skip
    # The two buses beside each other; opening one again keeps its pins
    got = bus(
        flipper,
        op(I2C_OPEN, "BBI", 28, 29, 100000),
        op(I2C_OPEN, "BBI", 26, 27, 100000),  # moves bus 1
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 5, 10, more=b"\x10"),
        op(PWM, "BIH", 22, 50, 750),
        op(PWM, "BIH", 28, 50, 750),
    )
    assert [status for status, _ in got] == [0, 0, 0, 0, 4], got
    # A result that doesn't fit is refused, and the job goes on after it
    got = bus(
        flipper,
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 4000, 10),
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 200, 10),
        op(I2C_TRANSFER, "BBHB", 1, 0x50, 20, 10),
    )
    assert [(s, len(d)) for s, d in got] == [(0, 4000), (3, 0), (0, 20)]
    module.close()


def test_bus_spi(program):
    module, flipper = session(program)
    pins = (22, 23, 26, 27)
    got = bus(
        flipper,
        op(SPI_TRANSFER, "BH", 0, 1),
        op(SPI_OPEN, "BBBBBI", *pins, 4, 1000000),
        op(SPI_OPEN, "BBBBBI", 22, 23, 23, NONE, 0, 1000000),
        op(SPI_OPEN, "BBBBBI", NONE, 23, 26, NONE, 0, 1000000),
        op(SPI_OPEN, "BBBBBI", *pins, 0, 1000000),
        op(SPI_TRANSFER, "BH", 1, 0, more=b"\x9f"),
        op(SPI_TRANSFER, "BH", 0, 3),
        op(SPI_TRANSFER, "BH", 2, 1, more=b"\x01\x02"),
        op(SPI_TRANSFER, "BH", 4, 1),
    )
    assert got == [
        (5, b""), (3, b""), (3, b""), (1, b""), (0, struct.pack("<I", 1000000)),
        (0, b""), (0, b"\xff\xff\xff"), (0, b"\xfe\xfd\xff"), (3, b""),
    ], got  # fmt: skip
    module.read_lines(0.2)
    # Selected through the first two
    assert [x for x in module.lines if "cs" in x] == ["cs 0", "cs 0", "cs 1", "cs 0", "cs 1"]
    # Without MISO there is nothing to read
    got = bus(
        flipper,
        op(SPI_OPEN, "BBBBBI", 22, 23, NONE, NONE, 0, 1000000),
        op(SPI_TRANSFER, "BH", 0, 0, more=b"\1"),
        op(SPI_TRANSFER, "BH", 0, 1),
    )
    assert [status for status, _ in got] == [0, 0, 1]
    module.close()


def test_bus_uart(program):
    module, flipper = session(program)
    got = bus(
        flipper,
        op(UART_WRITE, more=b"?"),
        op(UART_OPEN, "BBI", NONE, NONE, 9600),
        op(UART_OPEN, "BBI", 24, 25, 10),
        op(UART_OPEN, "BBI", 24, 25, 9600),
        op(UART_WRITE, more=b"AT\r"),
        op(UART_WRITE, more=bytes(150)),
    )
    assert got == [
        (5, b""), (3, b""), (3, b""), (0, struct.pack("<I", 9600)),
        (0, b"\3\0"), (0, b"\x64\0"),
    ], got  # fmt: skip
    module.expect("uart 41540d")
    module.do("serial 4f4b")
    flipper.pump(0.1)
    assert not flipper.events  # not asked for
    flipper.subscribe(BUS)
    flipper.wait(lambda: flipper.events, "bytes")
    assert flipper.events.pop() == (BUS, b"\x40\0OK")
    module.do("serial 0d0a")
    flipper.wait(lambda: flipper.events, "bytes")
    assert flipper.events.pop() == (BUS, b"\x40\0\r\n")
    assert bus(flipper, op(RELEASE, "B", 25), op(UART_WRITE, more=b"?")) == [(0, b""), (5, b"")]
    module.close()


def test_bus_malformed(program):
    module, flipper = session(program)
    pwm = op(PWM, "BIH", 16, 1000, 2500)
    for job in (b"", b"\0", pwm + b"\0\1", pwm[:-1]):
        assert flipper.run(BUS, job) is None, job
    module.read_lines(0.05)
    assert not [x for x in module.lines if "pwm" in x]
    # More results than fit into a message: the last ones are missing
    flipper.run(BUS, op(SPI_OPEN, "BBBBBI", 22, 23, 26, 27, 0, 1000000))
    job = (op(SPI_TRANSFER, "BH", 0, 4090) + op(RELEASE, "B", 16)) * 2
    got = bus(flipper, job)
    assert [(s, len(d)) for s, d in got] == [(0, 4090), (0, 0)], got
    module.close()


def key(kind, *payload):
    return bytes([kind]) + struct.pack("<H", len(payload)) + bytes(payload)


def test_hid(program):
    module, flipper = session(program)
    assert flipper.run(HID, key(0x0A)) == b"\1"  # nothing plugged in
    module.do("usb 1")
    assert flipper.run(HID, key(0x0A)) == b"\0"
    assert flipper.run(HID, key(0x0B)) == b"\0\5"  # Num and Scroll Lock are lit
    script = (
        key(1, 0xE1, 0) + key(1, 4, 0) + key(2, 4, 0) + key(2, 0xE1, 0)
        + key(4, 5, 0xFB) + key(5, 1, 1) + key(5, 1, 0) + key(6, 0xFF)
        + key(0x55, 1, 2, 3) + key(7, 0xE9, 0) + key(9, 0xE9, 0) + key(8)
    )  # fmt: skip
    assert flipper.run(HID, script) == b"\0"
    for line in (
        "press 225", "press 4", "release 4", "release 225", "move 5 -5", "button 1 1",
        "button 1 0", "scroll -1", "consumer 233", "consumer 0", "release-all",
    ):  # fmt: skip
        module.expect("hid " + line)
    assert flipper.run(HID, key(1, 4)) == b"\1"  # one byte short
    assert flipper.run(HID, b"\1\2") == b"\1"
    assert flipper.run(HID, b"\1\xff\xff\4\0") == b"\1"
    module.close()


def test_held_keys_are_released_when_the_link_goes(program):
    module, flipper = session(program)
    module.do("usb 1")
    assert flipper.run(HID, key(1, 4, 0)) == b"\0"
    time.sleep(0.6)
    module.expect("hid release-all")
    module.close()


def test_new_job_while_one_runs(program):
    module, flipper = session(program)
    # Both arrive in one go: the second finds the first at work, or done.
    first = b"".join(flipper.chunks(COMPRESS, bytes(range(250)), job=100))
    second = b"".join(flipper.chunks(CRC, b"abc", job=101))
    flipper.send(first + second)
    statuses = [flipper.wait_status() for _ in range(6)]
    assert statuses[:5] == [0] * 5
    flipper.wait(lambda: 100 in flipper.results, "first result")
    flipper.pump(0.1)
    assert (101 in flipper.results) == (statuses[5] == 0)
    assert flipper.connections == 1
    module.close()


def test_garbage_restarts_the_link(program):
    module, flipper = session(program)
    flipper.send(b"\x99\x98\x97")
    try:
        flipper.pump(0.5)
    except LinkLost:
        pass
    flipper.start()
    flipper.send(frame(COPROC, struct.pack("<HBBHHB", 1, 0, REQUEST | FIRST | LAST, 0, 1, 0))[:-1] + b"\x77")
    try:
        flipper.pump(0.5)
    except LinkLost:
        pass
    flipper.start()
    assert flipper.run(CRC, b"123456789") == struct.pack("<I", 0xCBF43926)
    module.close()


def test_bench(program):
    module, flipper = session(program)
    _, major, minor, patch, mask, *_ = struct.unpack("<BBBBIHBBI", flipper.hello)
    assert mask & 1 << BENCH

    def job(op, form="", *values, tail=b""):
        answer = flipper.run(BENCH, struct.pack("<B" + form, op, *values) + tail, 6)
        assert answer[0] == 0, f"job {op:#x}: status {answer[0]}"
        return answer[1:]

    # The first letter of the demo UART on channel 0, 115200 baud at 1.152 MHz
    job(1, "HIIIHHHHH", 1, 1152000, 20000, 100, 0, 0, 0, 1, 0)
    end = time.monotonic() + 3
    while job(2)[0] != 3:
        assert time.monotonic() < end
    levels, part, more = [], 0, 1
    while more:
        answer = job(4, "H", part)
        got, more = struct.unpack_from("<HB", answer)
        assert got == part
        part, at = part + 1, 3
        while at < len(answer):
            head = answer[at] | answer[at + 1] << 8
            at += 2
            count = head >> 11
            shift = 0
            while not head >> 11:
                count |= (answer[at] & 127) << shift
                shift += 7
                at += 1
                if answer[at - 1] < 128:
                    break
            levels += [head & 1] * count
    assert len(levels) == 20000
    trigger = struct.unpack_from("<Q", job(2), 15)[0]
    assert levels[trigger - 1] == 1 and levels[trigger] == 0
    # The capture can start in the middle of the text: read it where it begins, after a pause.
    start = bytes(levels).index(b"\1" * 200 + b"\0") + 200
    letters = bytes(
        sum(levels[start + 5 + 10 * (10 * n + bit + 1)] << bit for bit in range(8))
        for n in range(14)
    )
    assert letters == b"Flipware Bench", letters
    job(5)

    # The ADC is the scope's while it runs.
    job(0x10, "BI", 1, 50000)
    assert flipper.run(GPIO, bytes([3, 26, 0]))[0] == 6
    job(0x12)
    assert flipper.run(GPIO, bytes([3, 26, 0]))[0] == 0
    module.close()


def main(names):
    program, wanted = sys.argv[1], sys.argv[2:]
    tests = {n: f for n, f in names.items() if n.startswith("test_")}

    def run(name):
        start = time.monotonic()
        try:
            tests[name](program)
        except Exception:
            return f"FAIL  {name}\n{traceback.format_exc()}"
        return f"ok    {name} ({time.monotonic() - start:.1f} s)"

    names = wanted or list(tests)
    # The one that measures time runs alone.
    alone = [name for name in names if name == "test_latency"]
    reports = [run(name) for name in alone]
    with ThreadPoolExecutor(8) as pool:
        for report in pool.map(run, [name for name in names if name not in alone]):
            reports.append(report)
            print(report, flush=True)
    failed = sum(report.startswith("FAIL") for report in reports)
    print("\n".join(reports[: len(alone)]))
    print(f"{len(reports) - failed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(globals()))
