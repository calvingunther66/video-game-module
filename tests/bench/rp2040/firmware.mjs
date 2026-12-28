// Boots the real firmware in the rp2040js emulator and uses its logic analyzer
// port the way PulseView does.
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
