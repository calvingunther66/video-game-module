// Boots the real firmware in the rp2040js emulator, opens its display port the
// way a viewer does, and uses its logic analyzer port the way PulseView does.
//   node firmware.mjs firmware.bin bootrom.bin
import fs from 'node:fs';
import { CLK_SYS, Vgm } from './vgm.mjs';
import { UsbHost } from './usb.mjs';

const [image, bootromFile] = process.argv.slice(2);
const raw = fs.readFileSync(bootromFile);
const bootrom = new Uint32Array(raw.buffer, raw.byteOffset, raw.length / 4);

const vgm = new Vgm(image, bootrom, (t) => (Math.floor(t / 25200) & 1 ? 1 << 16 : 0));
const usb = new UsbHost(vgm.chip);
const began = Date.now();
const state = () => `after ${(vgm.cycles / CLK_SYS).toFixed(3)} s, PC ${vgm.chip.core.PC.toString(16)}`;
if (!vgm.runUntil(() => usb.ready, 2e8)) throw new Error(`USB did not come up ${state()}`);
console.log(`ports: ${Object.keys(usb.ports).join(', ')} ${state()}`);

// The display: a hello, every row of the picture, and the end of the frame.
const display = usb.ports['VGM Display'];
let stream = [];
usb.open(display, (data) => stream.push(...data));
const rows = new Map();
let palette = [];
function readDisplay() {
  while (stream.length >= 5) {
    if (stream[0] !== 0xa5 || stream[1] !== 0x5a) throw new Error(`out of step ${state()}`);
    const size = stream[3] | (stream[4] << 8);
    if (stream.length < 5 + size) return false;
    const [type, body] = [stream[2], stream.slice(5, 5 + size)];
    stream = stream.slice(5 + size);
    if (type === 1) {
      palette = body.slice(6, 6 + 48);
      if (size !== 6 + 48 + 3 || body[54] !== 1) throw new Error(`hello: ${body}`);
    } else if (type === 2) {
      const row = [];
      for (let i = 2; i < size; i += 2) for (let n = body[i]; n; n--) row.push(body[i + 1]);
      rows.set(body[0] | (body[1] << 8), row);
    } else if (type === 3) return true;
  }
  return false;
}
let frames = 0;
if (!vgm.runUntil(() => (frames += readDisplay()) > 1, 1e8)) {
  throw new Error(`the display shows ${rows.size} rows ${state()}`);
}
const width = new Set([...rows.values()].map((row) => row.length));
if (rows.size !== 240 || width.size !== 1 || !width.has(320)) throw new Error('not a whole picture');
if (rows.get(4)[2] !== 2) throw new Error('not the desktop'); // DT_C_PANEL, the top bar
console.log(`display: ${rows.size} rows, accent ${palette.slice(24, 27)} ${state()}`);
usb.close(display);
vgm.run(2e6);

const port = usb.ports['VGM Logic'];
let got = [];
usb.open(port, (data) => got.push(...data));
vgm.run(2e6);

function ask(text, answer) {
  got = [];
  usb.send(port, text);
  vgm.runUntil(() => got.length >= answer.length, 2e7);
  const text_ = Buffer.from(got).toString('latin1');
  if (text_ !== answer) throw new Error(`${JSON.stringify(text)}: ${JSON.stringify(text_)} ${state()}`);
}
ask('*', '');
ask('i\n', 'SRPICO,A042D11,02');
ask('D10\n', '*');
ask('D11\n', '*');
ask('L20000\n', '*');
ask('R1000000\n', '*');
got = [];
usb.send(port, 'F\n');
if (!vgm.runUntil(() => got[got.length - 1] === 43, 5e7)) {
  throw new Error(`no end: ${got.length} bytes ${state()}`);
}
let samples = 0;
let edges = 0;
let last = -1;
for (const byte of got) {
  if (byte < 0x30) break;
  if (byte < 0x80) samples += (byte - 47) * 8;
  else {
    samples += ((byte >> 4) & 7) + 1;
    if ((byte & 15) !== last) edges++;
    last = byte & 15;
  }
}
// The wave has an edge every 100 samples.
console.log(`${samples} samples, ${edges} edges, ${got.length} bytes ${state()}`);
if (samples !== 20000 || edges < 199 || edges > 202) throw new Error('not the signal');
console.log(`ok, ${((Date.now() - began) / 1000).toFixed(0)} s`);
process.exit(0);
