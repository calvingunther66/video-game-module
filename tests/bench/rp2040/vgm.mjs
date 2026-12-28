// Runs an RP2040 image in rp2040js with what that emulator leaves out and the
// Bench depends on: PIO state machines that keep time with the CPU and honour
// their clock dividers, joined FIFOs, and inputs that follow a signal.
import fs from 'node:fs';
import { RP2040 } from 'rp2040js';

// Not exported by the package.
const inside = (path) => import(new URL(path, import.meta.resolve('rp2040js')));
const { SimulationClock } = await inside('./clock/simulation-clock.js');
const { FIFO } = await inside('./utils/fifo.js');

export const CLK_SYS = 252e6;

// signal(cycles) gives the levels from outside (bit n = GPIO n) at a time in
// clk_sys cycles since the start.
export class Vgm {
  constructor(image, bootrom, signal = () => 0) {
    const clock = new SimulationClock();
    this.clock = clock;
    this.chip = new RP2040(clock);
    this.signal = signal;
    this.cycles = 0;
    this.output = [];
    this.chip.logger = { debug() {}, info() {}, warn() {}, error: (c, m) => console.error(c, m) };
    this.chip.loadBootrom(bootrom);
    this.chip.flash.set(fs.readFileSync(image));
    this.chip.uart[0].onByte = (byte) => this.output.push(byte);
    this.chip.core.PC = 0x10000000;

    const self = this;
    this.pinCycle = -1;
    Object.defineProperty(this.chip, 'gpioValues', { get: () => self.pins() });
    this.chip.gpio.forEach((pin, index) => {
      Object.defineProperty(pin, 'inputValue', {
        get: () => pin.inputEnable && !!(self.pins() & (1 << index)),
      });
    });

    for (const pio of this.chip.pio) {
      pio.run = () => {};
      pio.machines.forEach((machine, index) => {
        machine.due = 0;
        const write = machine.writeUint32.bind(machine);
        machine.writeUint32 = (offset, value) => {
          const before = machine.shiftCtrl;
          write(offset, value);
          // Joining or splitting the FIFOs also empties them.
          const join = machine.shiftCtrl >>> 30;
          if (offset !== 8 || join === before >>> 30) return;
          machine.txFIFO = new FIFO([4, 8, 0, 0][join]);
          machine.rxFIFO = new FIFO([4, 0, 8, 0][join]);
          machine.updateDMATx();
          machine.updateDMARx();
          pio.rxStall &= ~(0x01010101 << index);
          pio.txStall &= ~(0x01010101 << index);
        };
      });
    }

    // Core 1 is not emulated; it only draws the picture. Echo what
    // multicore_launch_core1() says to it, as the boot ROM there would.
    const { sio } = this.chip;
    const fromCore1 = [];
    const read = sio.readUint32.bind(sio);
    const write = sio.writeUint32.bind(sio);
    sio.readUint32 = (offset) => {
      if (offset === 0x50) return 2 | (fromCore1.length ? 1 : 0);
      if (offset === 0x58) return fromCore1.shift() ?? 0;
      return read(offset);
    };
    sio.writeUint32 = (offset, value) => {
      if (offset === 0x54) fromCore1.push(value);
      else if (offset !== 0x50) write(offset, value);
    };

    const adc = this.chip.adc;
    Object.defineProperty(adc, 'activeChannel', {
      get: () => (adc.cs >> 12) & 7,
      set: (channel) => (adc.cs = (adc.cs & ~(7 << 12)) | (channel << 12)),
    });
  }

  // What the pins are at: driven by the chip, or else from outside.
  pins() {
    if (this.pinCycle === this.cycles && !this.pinsChanged) return this.pinLevels;
    let levels = this.signal(this.cycles);
    for (let index = 16; index < 30; index++) {
      const pin = this.chip.gpio[index];
      if (pin.functionSelect !== 31 && pin.outputEnable) {
        levels = pin.outputValue ? levels | (1 << index) : levels & ~(1 << index);
      }
    }
    this.pinCycle = this.cycles;
    this.pinLevels = levels;
    return levels;
  }

  stepPio() {
    for (const pio of this.chip.pio) {
      if (pio.stopped) continue;
      let ran = false;
      for (const machine of pio.machines) {
        if (!machine.enabled) {
          machine.due = 0;
          continue;
        }
        if (machine.due <= 0) {
          // Delays and side effects: rp2040js counts them in machine.cycles.
          const before = machine.cycles;
          machine.step();
          const took = Math.max(1, machine.cycles - before);
          machine.due += took * ((machine.clockDivInt || 65536) + machine.clockDivFrac / 256);
          ran = true;
        }
        machine.due -= 1;
      }
      if (ran) pio.checkChangedPins();
    }
  }

  run(cycles) {
    const end = this.cycles + cycles;
    const nanos = 1e9 / CLK_SYS;
    const { core } = this.chip;
    while (this.cycles < end) {
      const took = core.waiting ? 1 : core.executeInstruction();
      for (let i = 0; i < took; i++) {
        this.cycles++;
        this.stepPio();
        this.clock.tick(nanos);
      }
    }
  }

  // The big screen's picture (see bench_live.h) after the one of that number.
  picture(seen) {
    const end = this.cycles + CLK_SYS;
    let count = seen;
    while (count === seen && this.cycles < end) {
      this.run(100000);
      this.output.length = 0;
      this.send('?');
      if (!this.runUntil(() => this.output.length, 1e7)) break;
      count = this.output[0];
    }
    if (count === seen) throw new Error('no new picture');
    this.output.length = 0;
    this.send('#');
    if (!this.runUntil(() => this.output.length >= 533, 3e7)) throw new Error('no picture');
    const bytes = Buffer.from(this.output);
    return {
      high: [...bytes.subarray(0, 250)],
      low: [...bytes.subarray(250, 500)],
      frequency: Array.from({ length: 8 }, (_, i) => bytes.readUInt32LE(500 + 4 * i)),
      count,
      triggered: !!bytes[532],
    };
  }

  // Runs a job (see bench_job.h) and returns the answer without its status.
  job(...bytes) {
    this.output.length = 0;
    this.send([61, bytes.length & 255, bytes.length >> 8, ...bytes]);
    const size = () => this.output[0] | (this.output[1] << 8);
    if (!this.runUntil(() => this.output.length >= 2 && this.output.length >= 2 + size(), 3e7)) {
      throw new Error(`job ${bytes[0]}: no answer`);
    }
    const [status, ...answer] = this.output.slice(2);
    if (status !== 0) throw new Error(`job ${bytes[0]}: status ${status}`);
    return Buffer.from(answer);
  }

  runUntil(done, limit) {
    const end = this.cycles + limit;
    while (this.cycles < end) {
      if (done()) return true;
      this.run(5000);
    }
    return done();
  }

  send(text) {
    for (const byte of Buffer.from(text)) {
      this.chip.uart[0].feedByte(byte);
      this.run(3000);
    }
  }

  async ask(text, answer) {
    this.output.length = 0;
    this.send(text);
    this.runUntil(() => this.output.length >= answer.length, 1e6);
    const got = Buffer.from(this.output).toString('latin1');
    if (got !== answer) throw new Error(`${JSON.stringify(text)}: ${JSON.stringify(got)}`);
  }
}
