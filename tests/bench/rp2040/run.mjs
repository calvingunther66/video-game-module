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
console.log(failures ? `${failures} failed` : 'all passed');
process.exit(failures ? 1 : 0);
