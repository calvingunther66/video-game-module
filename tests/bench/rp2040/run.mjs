// Checks the PIO and DMA side of the Bench in the rp2040js emulator.
//   node run.mjs bench_rp2040.bin bootrom.bin
import fs from 'node:fs';
import { CLK_SYS, Vgm } from './vgm.mjs';

const [image, bootromFile] = process.argv.slice(2);
const raw = fs.readFileSync(bootromFile);
const bootrom = new Uint32Array(raw.buffer, raw.byteOffset, raw.length / 4);

const PINS = [16, 17, 22, 23, 26, 27, 28, 29, 21, 24, 25];
let failures = 0;

function check(ok, text) {
  if (!ok) failures++;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${text}`);
}

function decode(bytes, channels) {
  const compact = !(channels & ~0xf);
  const values = [];
  let i = 0;
  while (i < bytes.length && bytes[i] >= 0x30) {
    const byte = bytes[i];
    let repeat = 0;
    if (byte < 0x80) repeat = compact ? (byte - 47) * 8 : byte < 0x50 ? byte - 47 : (byte - 78) * 32;
    else if (compact) repeat = (byte >> 4) & 7;
    for (; repeat; repeat--) values.push(values[values.length - 1]);
    if (byte < 0x80) i++;
    else if (compact) {
      values.push(byte & 0xf);
      i++;
    } else {
      let value = 0;
      if (channels & 0x7f) value |= bytes[i++] & 0x7f;
      if (channels & 0x780) value |= (bytes[i++] & 0x7f) << 7;
      values.push(value);
    }
  }
  return { values, tail: Buffer.from(bytes.slice(i)).toString('latin1'), bytes: i };
}

function toChannels(pins, channels) {
  let value = 0;
  PINS.forEach((pin, c) => {
    if (channels & (1 << c) && pins & (1 << pin)) value |= 1 << c;
  });
  return value;
}

// One capture. The samples must be the signal at a steady pace from some
// moment on; with a trigger, that moment is also checked.
async function capture({ name, signal, channels, rate, samples, triggers = [], pre = 0, triggerAt }) {
  const vgm = new Vgm(image, bootrom, signal);
  vgm.runUntil(() => vgm.output.length > 0, 1e8);
  await vgm.ask('*i\n', 'SRPICO,A042D11,02');
  for (let c = 0; c < 11; c++) await vgm.ask(`D${(channels >> c) & 1}${c}\n`, '*');
  await vgm.ask(`L${samples}\n`, '*');
  await vgm.ask(`R${rate}\n`, '*');
  for (const trigger of triggers) await vgm.ask(`${trigger}\n`, '*');
  if (triggers.length) await vgm.ask(`p${pre}\n`, '*');
  vgm.output.length = 0;
  const started = vgm.cycles;
  vgm.send(triggers.length ? 'C\n' : 'F\n');
  const last = () => vgm.output[vgm.output.length - 1];
  const done = vgm.runUntil(
    () => last() === 43 || last() === 33,
    (samples / rate) * CLK_SYS * 3 + 4e8,
  );
  if (!done) return check(false, `${name}: no end after ${vgm.output.length} bytes`);

  const { values, tail, bytes } = decode(vgm.output, channels);
  if (tail !== `$${bytes}+`) return check(false, `${name}: ends with ${JSON.stringify(tail)}`);

  // The hardware's pace: a divider with 8 bits of fraction.
  let period = Math.round((CLK_SYS * 256) / rate) / 256;
  if (period >= 65536) period = (Math.round((CLK_SYS * 256) / rate / 32) / 256) * 32;
  // Find the start: the first of the possible ones that fits.
  const from = triggerAt === undefined ? started : triggerAt - (pre + 2) * period - 8;
  const to = triggerAt === undefined ? started + 200000 : triggerAt - (pre - 2) * period + 8;
  const slack = Math.max(2, period * 0.02);
  let best = 20; // more than that is just "no"
  for (let start = Math.floor(from); start < to && best > 0; start++) {
    let wrong = 0;
    for (let i = 0; i < values.length && wrong < best; i++) {
      const t = start + i * period;
      if (
        values[i] !== toChannels(signal(Math.round(t)), channels) &&
        values[i] !== toChannels(signal(Math.round(t - slack)), channels) &&
        values[i] !== toChannels(signal(Math.round(t + slack)), channels)
      ) {
        wrong++;
      }
    }
    best = Math.min(best, wrong);
  }
  check(
    best === 0 && values.length === samples,
    `${name}: ${values.length} of ${samples} samples, ${best} wrong, ${bytes} bytes`,
  );
}

const bit = (c) => 1 << PINS[c];
// Different square waves on the first channels, and one lone pulse each.
const waves = (t) => {
  let pins = 0;
  if (Math.floor(t / 997) & 1) pins |= bit(0);
  if (Math.floor(t / 5003) & 1) pins |= bit(1);
  if (t >= 9e6 && t < 9e6 + 400) pins |= bit(2);
  if (Math.floor(t / 60013) & 1) pins |= bit(3);
  if (Math.floor(t / 131) & 1) pins |= bit(9);
  return pins;
};

const only = process.argv[4];
const cases = [
  { name: '1 channel, 126 MHz', channels: 0x001, rate: 126000000, samples: 100000 },
  { name: '4 channels, 100 MHz', channels: 0x00f, rate: 100000000, samples: 30000 },
  { name: '11 channels, 63 MHz', channels: 0x7ff, rate: 63000000, samples: 20000 },
  { name: '4 channels, 1 MHz', channels: 0x00f, rate: 1000000, samples: 5000 },
  { name: '2 channels, 5 kHz', channels: 0x003, rate: 5000, samples: 64 },
  { name: 'longer than the ring, 4 MHz', channels: 0x003, rate: 4000000, samples: 40000 },
  { name: 'rising edge, live', channels: 0x007, rate: 2000000, samples: 3000, triggers: ['t204'], pre: 1000, triggerAt: 9e6 },
  { name: 'rising edge, 42 MHz', channels: 0x007, rate: 42000000, samples: 20000, triggers: ['t204'], pre: 6000, triggerAt: 9e6 },
  { name: 'falling edge, 84 MHz', channels: 0x007, rate: 84000000, samples: 50000, triggers: ['t304'], pre: 20000, triggerAt: 9e6 + 400 },
  { name: 'either edge, 42 MHz', channels: 0x007, rate: 42000000, samples: 5000, triggers: ['t404'], pre: 10, triggerAt: 9e6 },
];
for (const one of cases) {
  if (only && !one.name.includes(only)) continue;
  await capture({ signal: waves, ...one });
}

// An edge while other pins are at given levels, among edges that do not count
if (!only || only.includes('pattern')) {
  const pattern = (t) => {
    let pins = 0;
    if (Math.floor(t / 1500) & 1) pins |= bit(3); // an edge every 12 us
    if (t >= 5e6 && Math.floor(t / 10007) & 1) pins |= bit(0);
    if (t >= 7e6) pins |= bit(6);
    return pins;
  };
  let at = 7e6;
  const matches = (t) => {
    const now = pattern(t);
    return now & bit(3) && !(pattern(t - 1) & bit(3)) && !(now & bit(0)) && now & bit(6);
  };
  while (!matches(at)) at++;
  await capture({
    name: 'pattern: edge and two levels, 21 MHz', signal: pattern, channels: 0x04f, rate: 21000000,
    samples: 20000, triggers: ['t205', 't002', 't108'], pre: 4000, triggerAt: at,
  });
}
// The Flipper's jobs: the generator into the analyzer, and the scope
const u16 = (n) => [n & 255, (n >> 8) & 255];
const u32 = (n) => [...u16(n & 0xffff), ...u16(n >>> 16)];

function runsOf(vgm) {
  const runs = [];
  for (let part = 0; ; part++) {
    const answer = vgm.job(0x04, ...u16(part));
    for (let i = 3; i < answer.length; ) {
      const head = answer.readUInt16LE(i);
      i += 2;
      let count = head >> 11;
      if (!count) {
        for (let shift = 0, more = true; more; shift += 7) {
          count += (answer[i] & 0x7f) * 2 ** shift;
          more = answer[i++] >= 0x80;
        }
      }
      runs.push({ value: head & 0x7ff, count });
    }
    if (!answer[2]) return runs;
  }
}

function captureJob(vgm, channels, rate, samples) {
  vgm.job(0x01, ...u16(channels), ...u32(rate), ...u32(samples), ...u32(0), ...Array(10).fill(0));
  for (;;) {
    const state = vgm.job(0x02)[0];
    if (state === 3) return runsOf(vgm);
    if (state === 4) throw new Error('the capture failed');
  }
}

function boot(signal) {
  const vgm = new Vgm(image, bootrom, signal);
  vgm.runUntil(() => vgm.output.length > 0, 1e8);
  return vgm;
}

if (!only || only.includes('generator')) {
  const vgm = boot(() => 0x3fffffff);
  // Samples at 10 MHz on channels 0 and 1
  const steps = [[1, 1], [2, 2], [3, 3], [0, 5000], [1, 1], [2, 300]];
  const bytes = steps.flatMap(([value, count]) =>
    count < 32 ? u16(value | (count << 11)) : [...u16(value), (count & 127) | 128, count >> 7].slice(0, count < 128 ? 3 : 4),
  );
  vgm.job(0x21, ...u16(3), 1, ...u32(10e6), ...bytes);
  let runs = captureJob(vgm, 3, 50e6, 100000);
  // Five samples each, give or take the one at the edges and the rounding of
  // both clocks
  const at = runs.findIndex((run, i) => i && run.value === 0 && run.count > 1000);
  const wanted = [...steps.slice(3), ...steps, ...steps];
  const good = wanted.every(([value, count], i) => {
    const run = runs[at + i];
    return run && run.value === value && Math.abs(run.count - count * 5) <= 1 + count * 0.002;
  });
  check(at >= 0 && good, `generator: a pattern of 10 MHz comes back at 50 MHz, ${runs.length} runs`);

  vgm.job(0x20, 4, ...u32(1000), ...u16(250));
  runs = captureJob(vgm, 0x10, 1e6, 10000);
  check(
    runs.slice(1, -1).every((run) => Math.abs(run.count - (run.value ? 250 : 750)) <= 1) && runs.length > 18,
    `generator: PWM of 1 kHz and 25 %, ${runs.length} runs`,
  );

  vgm.job(0x23, 0, 1, 1, ...u32(400000), 0x3c, ...u16(0), 0x55);
  runs = captureJob(vgm, 3, 8e6, 8000);
  const clocks = runs.filter((run, i) => i && run.value & 1 && !(runs[i - 1].value & 1)).length;
  check(clocks > 30, `generator: I2C of 400 kHz, ${clocks} clocks in 1 ms`);
  vgm.job(0x26);
  runs = captureJob(vgm, 0x13, 1e6, 1000);
  check(runs.length === 1 && runs[0].value === 0x13, 'generator: lets go of the pins');
}

if (!only || only.includes('scope')) {
  const vgm = boot(() => 0);
  const adc = vgm.chip.adc;
  // A ramp of 100 Hz on GPIO 27, a steady level on GPIO 28
  adc.onADCRead = (channel) => {
    const phase = ((vgm.cycles / CLK_SYS) * 100) % 1;
    adc.completeADCRead(channel === 1 ? Math.floor(phase * 4096) : 1234, false);
  };
  vgm.job(0x10, 0b0110, ...u32(20000));
  vgm.run(CLK_SYS * 0.04);
  const view = vgm.job(0x11, 1, 0, ...u16(2048), ...u16(128), ...u16(32), ...u16(1));
  const value = (point, input) => view.readUInt16LE(1 + point * 4 + input * 2);
  check(
    view[0] === 3 && value(32, 0) >= 2048 && value(31, 0) < 2048 && value(127, 0) > 3800 && value(5, 1) === 1234,
    `scope: ramp triggered at ${value(31, 0)}-${value(32, 0)}, other input ${value(5, 1)}`,
  );
}

if (!only || only.includes('screen')) {
  // 100 kHz on channel 0, 1 MHz on channel 1
  const square = (cycles, hertz) => Math.floor((cycles * 2 * hertz) / CLK_SYS) & 1;
  const vgm = boot((cycles) => (square(cycles, 1e5) << 16) | (square(cycles, 1e6) << 17));
  vgm.job(0x30, 1); // 100 us a division, 1 MHz
  let seen = 0;
  vgm.job(0x31, 5); // rising edges of channel 0
  for (const division of [100, 50, 20, 10, 5, 2, 1]) {
    const { high, low, frequency, triggered, count } = vgm.picture(seen);
    seen = count;
    const whole = high.every((byte, x) => (byte | low[x]) === 0xff);
    // A period of channel 0 has this many of the 250 points.
    const period = 250 / division;
    const start = high.findIndex((byte, x) => x >= 47 && byte & 1);
    const right = period < 20 || (start >= 49 && start <= 51 && !(high[start - 4] & 1) && !(low[start + 4] & 1));
    const exact = (division < 5 || Math.abs(frequency[0] - 1e5) < 1500) && (division > 20 || Math.abs(frequency[1] - 1e6) < 15000);
    check(
      triggered && whole && right && exact,
      `big screen: ${division} us a division, ${frequency[0]} and ${frequency[1]} Hz, trigger at ${start}`,
    );
    vgm.job(0x31, 3); // half the time or so
  }
}

console.log(failures ? `${failures} failed` : 'all passed');
process.exit(failures ? 1 : 0);
