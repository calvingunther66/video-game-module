// Runs the bus expander in the rp2040js emulator and looks at its pins.
//   node run.mjs bus_rp2040.bin bootrom.bin [test name]
import fs from 'node:fs';
import { CLK_SYS, Vgm } from '../bench/rp2040/vgm.mjs';

const [image, bootromFile, only] = process.argv.slice(2);
const raw = fs.readFileSync(bootromFile);
const bootrom = new Uint32Array(raw.buffer, raw.byteOffset, raw.length / 4);

// What the SDK sets up in this program. The emulator runs its CPU and PIO with
// Vgm's clock, but its PWM and timer by the time that this makes.
const CLOCK = 125e6;
const [RELEASE, PWM, I2C_OPEN, I2C_TRANSFER, I2C_SCAN] = [0x00, 0x10, 0x20, 0x21, 0x22];
const [SPI_OPEN, SPI_TRANSFER, UART_OPEN, UART_WRITE] = [0x30, 0x31, 0x40, 0x41];
const NONE = 0xff;

let failures = 0;
function check(ok, text) {
  if (!ok) failures++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${text}`);
}
const near = (a, b, part) => Math.abs(a - b) <= b * part;

const u16 = (n) => [n & 255, n >> 8];
const u32 = (n) => [...u16(n & 0xffff), ...u16(n >>> 16)];
const op = (code, ...bytes) => {
  const payload = bytes.flat();
  return [code, ...u16(payload.length), ...payload];
};

class Board extends Vgm {
  constructor(signal) {
    super(image, bootrom, signal);
    this.trace = null;
    if (!this.runUntil(() => this.output.length > 0, 1e8)) throw new Error('it does not start');
  }

  // Remembers every change of these pins from now on: [cycle, levels]
  watch(...pins) {
    this.trace = [];
    this.mask = pins.reduce((mask, pin) => mask | (1 << pin), 0);
    this.levels = this.pins() & this.mask;
    this.trace.push([this.cycles, this.levels]);
  }

  stepPio() {
    super.stepPio();
    if (!this.trace) return;
    const levels = this.pins() & this.mask;
    if (levels !== this.levels) this.trace.push([this.cycles, levels]);
    this.levels = levels;
  }

  // Cycles of a pin's rising (or falling) edges
  edges(pin, rising) {
    const at = [];
    for (let i = 1; i < this.trace.length; i++) {
      const [was, is] = [this.trace[i - 1][1], this.trace[i][1]].map((l) => (l >> pin) & 1);
      if (was !== is && is === (rising ? 1 : 0)) at.push(this.trace[i][0]);
    }
    return at;
  }

  message(bytes, limit) {
    this.output.length = 0;
    for (const byte of bytes) {
      this.chip.uart[0].feedByte(byte);
      this.run(1500);
    }
    const size = () => (this.output.length < 3 ? 1e9 : this.output[1] | (this.output[2] << 8));
    if (!this.runUntil(() => this.output.length >= 3 + size(), limit)) throw new Error('no answer');
    return this.output.slice(3);
  }

  // Runs the ops as one job: [[status, bytes]]
  bus(...ops) {
    const job = ops.flat();
    let got = this.message([0x4a, ...u16(job.length), ...job], 2e8);
    const out = [];
    while (got.length) {
      const size = got[1] | (got[2] << 8);
      out.push([got[0], got.slice(3, 3 + size)]);
      got = got.slice(3 + size);
    }
    return out;
  }

  event() {
    return this.message([0x45], 1e7);
  }
}

const number = (bytes) => bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (bytes[3] << 24);

const tests = {
  pwm() {
    const board = new Board();
    // [Hz, duty in 1/10000]: a servo, a tone, a fan, the ends
    for (const [hz, duty] of [[50, 750], [440, 5000], [25000, 3333], [1000000, 5000], [16, 5000]]) {
      const [[status, bytes]] = board.bus(op(PWM, 17, u32(hz), u16(duty)));
      board.run(Math.max(140000, (CLK_SYS / hz) * 1.1)); // the lap that was under way
      board.watch(17);
      board.run((CLK_SYS / hz) * 3.2);
      const up = board.edges(17, true);
      const down = board.edges(17, false).filter((t) => t > up[0]);
      const period = up[1] - up[0];
      check(
        status === 0 && near(CLK_SYS / period, hz, 0.01) && near(number(bytes), hz, 0.01) &&
          Math.abs((down[0] - up[0]) / period - duty / 10000) < 0.005,
        `pwm ${hz} Hz ${duty / 100} %: ${(CLK_SYS / period).toFixed(1)} Hz ` +
          `${(((down[0] - up[0]) / period) * 100).toFixed(2)} %`,
      );
      board.trace = null;
    }
    for (const duty of [0, 10000]) {
      board.bus(op(PWM, 17, u32(1000), u16(duty)));
      board.run(CLK_SYS / 10);
      board.watch(17);
      board.run(CLK_SYS / 200);
      const steady = board.trace.length === 1 && !!board.trace[0][1] === duty > 0;
      check(steady, `pwm ${duty / 100} %: steady`);
      board.trace = null;
    }
    const refused = board.bus(
      op(PWM, 24, u32(1000), u16(5000)), op(PWM, 25, u32(1000), u16(5000)),
      op(PWM, 21, u32(5), u16(5000)), op(PWM, 21, u32(60000000), u16(5000)),
      op(PWM, 16, u32(1000), u16(5000)), op(PWM, 16, u32(1001), u16(5000)), op(RELEASE, 17),
    ).map(([status]) => status);
    check(`${refused}` === '1,1,3,3,0,9,0', `pwm refusals: ${refused}`);
  },

  i2c() {
    const board = new Board(() => (1 << 26) | (1 << 27) | (1 << 28) | (1 << 29));
    const memory = [new Uint8Array(256), new Uint8Array(256)];
    board.chip.i2c.forEach((i2c, n) => {
      let at = 0;
      let first = true;
      i2c.onStart = () => i2c.completeStart();
      i2c.onConnect = (address, mode) => {
        first = true;
        i2c.completeConnect(address === 0x50 || address === 0x68);
        // An abort empties the FIFO, which the chip says and the emulator not
        if (mode === 0 && address !== 0x50 && address !== 0x68) i2c.setInterrupts(1 << 4);
      };
      i2c.onWriteByte = (value) => {
        if (first) at = value;
        else memory[n][at++] = value;
        first = false;
        // It takes no more than up to here
        i2c.completeWrite(at <= 0xf8);
        if (at > 0xf8) i2c.setInterrupts(1 << 4);
      };
      i2c.onReadByte = () => i2c.completeRead(memory[n][at++]);
      i2c.onStop = () => i2c.completeStop();
    });
    const got = board.bus(
      op(I2C_OPEN, 26, 27, u32(400000)),
      op(I2C_TRANSFER, 1, 0x50, u16(0), 10, 0x10, 1, 2, 3, 4),
      op(I2C_TRANSFER, 1, 0x50, u16(3), 10, 0x11),
      op(I2C_TRANSFER, 1, 0x51, u16(3), 10, 0x11),
      op(I2C_TRANSFER, 1, 0x51, u16(1), 10),
    );
    check(got[0][0] === 0 && near(number(got[0][1].slice(1)), 400000, 0.02), 'i2c opens at 400 kHz');
    check(got[1][0] === 0 && `${memory[1].slice(0x10, 0x14)}` === '1,2,3,4', 'i2c writes');
    check(got[2][0] === 0 && `${got[2][1]}` === '2,3,4', `i2c reads: ${got[2]}`);
    check(got[3][0] === 6 && got[4][0] === 6, `i2c without a device: ${got[3]} ${got[4]}`);
    const [[cut]] = board.bus(op(I2C_TRANSFER, 1, 0x50, u16(0), 10, 0xf7, 1, 2, 3));
    check(cut === 6, `i2c: a device that takes only some of it: ${cut}`);
    const [[, found]] = board.bus(op(I2C_SCAN, 1));
    check(`${found}` === `${[0x50, 0x68]}`, `i2c scan: ${found.map((a) => a.toString(16))}`);
    const other = board.bus(
      op(I2C_OPEN, 28, 29, u32(100000)),
      op(I2C_TRANSFER, 0, 0x68, u16(0), 10, 0, 9),
      op(I2C_TRANSFER, 1, 0x50, u16(1), 10, 0x13),
    );
    check(memory[0][0] === 9 && `${other[2]}` === '0,4', 'i2c: both buses at once');
  },

  spi() {
    // A device that answers with the complement of what it is sent
    let chip = null;
    const [SCK, MOSI, MISO, CS] = [22, 21, 26, 17];
    const board = new Board(() => (chip && !chip.gpio[MOSI].outputValue ? 1 << MISO : 0));
    chip = board.chip;
    const data = [0x9f, 0x01, 0xfe, 0x55];
    for (const mode of [0, 1, 2, 3]) {
      const [[status, bytes]] = board.bus(op(SPI_OPEN, SCK, MOSI, MISO, CS, mode, u32(1000000)));
      board.watch(SCK, MOSI, CS);
      const [[, back]] = board.bus(op(SPI_TRANSFER, 2, u16(2), data));
      // What a device in that mode takes
      const idle = mode >> 1;
      const bits = board
        .edges(SCK, mode === 0 || mode === 3)
        .map((t) => {
          const before = board.trace.filter(([at]) => at < t);
          return (before[before.length - 1][1] >> MOSI) & 1;
        });
      const seen = [];
      for (let i = 0; i < bits.length; i += 8) seen.push(parseInt(bits.slice(i, i + 8).join(''), 2));
      const first = board.edges(SCK, !idle);
      const select = [board.edges(CS, false)[0], board.edges(CS, true)[0]];
      const inside = select[0] < first[0] && select[1] > first[first.length - 1];
      check(
        status === 0 && `${seen}` === `${[...data, 0, 0]}` && inside &&
          `${back}` === `${[...data.map((b) => b ^ 255), 255, 255]}` &&
          ((board.trace[0][1] >> SCK) & 1) === idle && near(number(bytes), 1e6, 0.05),
        `spi mode ${mode}: out ${seen}, back ${back}`,
      );
      board.trace = null;
    }
    // As fast as a flash chip is read, and more than the FIFOs hold
    const long = Array.from({ length: 200 }, (_, i) => (i * 7) & 255);
    const fast = board.bus(
      op(SPI_OPEN, SCK, MOSI, MISO, NONE, 0, u32(16000000)), op(SPI_TRANSFER, 2, u16(0), long),
    );
    check(`${fast[1][1]}` === `${long.map((b) => b ^ 255)}`, `spi at ${number(fast[0][1]) / 1e6} MHz`);
    const closed = board.bus(op(RELEASE, SCK), op(SPI_TRANSFER, 0, u16(1)), op(PWM, MOSI, u32(1000), u16(1)));
    check(`${closed.map(([s]) => s)}` === '0,5,0', 'spi: released');
  },

  uart() {
    let line = 1;
    const [TX, RX] = [23, 24];
    const board = new Board(() => line << RX);
    for (const baud of [9600, 115200, 1000000]) {
      const [[status, bytes]] = board.bus(op(UART_OPEN, TX, RX, u32(baud)));
      board.watch(TX);
      const text = [0x55, 0x00, 0xff, 0x41];
      const [[, taken]] = board.bus(op(UART_WRITE, text));
      board.run((CLOCK / baud) * 50);
      // Decode what TX did
      const level = (t) => {
        let now = board.trace[0][1];
        for (const [at, levels] of board.trace) if (at <= t) now = levels;
        return (now >> TX) & 1;
      };
      const bit = CLOCK / baud;
      const seen = [];
      let after = 0;
      for (const start of board.edges(TX, false)) {
        if (start < after) continue;
        let byte = 0;
        for (let i = 0; i < 8; i++) byte |= level(start + bit * (1.5 + i)) << i;
        if (!level(start + bit * 9.5)) byte = -1;
        seen.push(byte);
        after = start + bit * 9.3;
      }
      board.trace = null;
      check(
        status === 0 && near(number(bytes), baud, 0.01) && `${taken}` === '4,0' && `${seen}` === `${text}`,
        `uart sends at ${baud}: ${seen}`,
      );

      // And the other way, two percent too fast
      const data = Array.from({ length: baud > 100000 ? 300 : 20 }, (_, i) => (i * 37 + 1) & 255);
      for (const byte of data) {
        for (const b of [0, ...Array.from({ length: 8 }, (_, i) => (byte >> i) & 1), 1]) {
          line = b;
          board.run(bit * 0.98);
        }
      }
      board.run(5000);
      const event = board.event();
      check(
        event[0] === UART_OPEN && event[1] === 0 && `${event.slice(2)}` === `${data}`,
        `uart receives at ${baud}: ${event.length - 2} of ${data.length} bytes`,
      );
    }
    check(board.event().length === 0, 'uart: nothing twice');
    // More than its memory holds: says so, and goes on
    const bit = CLOCK / 1000000;
    for (let n = 0; n < 2500; n++) {
      for (let i = 0; i < 10; i++) {
        line = i === 0 ? 0 : i === 9 ? 1 : ((n & 255) >> (i - 1)) & 1;
        board.run(bit);
      }
    }
    const event = board.event();
    const got = event.slice(2);
    const whole = got.every((byte, i) => i === 0 || byte === ((got[i - 1] + 1) & 255));
    check(
      event[1] === 1 && got.length >= 1000 && whole && got[got.length - 1] === (2499 & 255),
      `uart: too much at once: ${got.length} bytes, lost ${event[1]}`,
    );
    // A break isn't a byte
    line = 0;
    board.run(bit * 30);
    line = 1;
    board.run(bit * 30);
    check(board.event().length === 0, 'uart: a break is no byte');
    const closed = board.bus(op(UART_WRITE, 0x41), op(RELEASE, RX), op(UART_WRITE, 1));
    check(`${closed.map(([s]) => s)}` === '0,0,5', 'uart: released');
  },

  // Everything there is room for at once, over and over: nothing leaks
  together() {
    const board = new Board(() => (1 << 26) | (1 << 27) | (1 << 24));
    let bad = 0;
    for (let i = 0; i < 12; i++) {
      const got = board.bus(
        op(SPI_OPEN, 22, 23, 21, 25, i & 3, u32(1000000)),
        op(UART_OPEN, 17, 24, u32(115200)),
        op(I2C_OPEN, 26, 27, u32(100000)),
        op(PWM, 28, u32(1000), u16(5000)),
        op(PWM, 29, u32(1000), u16(1000)),
        op(SPI_TRANSFER, 0, u16(2)),
        ...(i % 2 ? [op(RELEASE, 22), op(RELEASE, 24), op(RELEASE, 26)] : []),
      );
      bad += got.filter(([status]) => status !== 0).length;
    }
    check(bad === 0, `all together, twelve times: ${bad} refused`);
  },
};

for (const [name, test] of Object.entries(tests)) {
  if (only && only !== name) continue;
  test();
}
console.log(failures ? `${failures} failed` : 'all passed');
process.exit(failures ? 1 : 0);
