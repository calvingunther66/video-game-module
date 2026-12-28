// The computer at the other end of the USB cable, as far as the test of the
// whole firmware needs it: sets the device up and talks to one CDC port.
const SETUP = { address: 5, configuration: 9, descriptor: 6, lineState: 0x22 };

export class UsbHost {
  constructor(chip) {
    this.usb = chip.usbCtrl;
    this.usb.onUSBEnabled = () => this.usb.resetDevice();
    this.usb.onResetReceived = () => this.next();
    this.usb.onEndpointWrite = (endpoint, data) => this.received(endpoint, data);
    this.usb.onEndpointRead = (endpoint) => {
      if (endpoint === 0) return this.usb.endpointReadDone(0, new Uint8Array());
      this.listening.add(endpoint);
      this.flush();
    };
    this.listening = new Set();
    this.queue = [];
    this.reset = false;
    this.steps = null;
    this.descriptor = [];
    this.strings = [];
    this.ports = {}; // by the name of the port
    this.onData = {};
  }

  control(type, request, value, index, length) {
    this.wanted = length;
    this.reply = [];
    this.usb.sendSetupPacket(
      Uint8Array.of(type, request, value & 255, value >> 8, index, 0, length & 255, length >> 8),
    );
  }

  // One request after the other
  *script() {
    yield this.control(0, SETUP.address, 1, 0, 0);
    yield this.control(0x80, SETUP.descriptor, 0x200, 0, 9);
    const total = this.reply[2] | (this.reply[3] << 8);
    yield this.control(0x80, SETUP.descriptor, 0x200, 0, total);
    this.descriptor = this.reply;
    yield this.control(0, SETUP.configuration, 1, 0, 0);
    const interfaces = this.parse();
    for (const port of interfaces) {
      yield this.control(0x80, SETUP.descriptor, 0x300 | port.string, 9, 255);
      const name = Buffer.from(this.reply.slice(2)).toString('utf16le');
      this.ports[name] = port;
    }
    this.ready = true;
  }

  parse() {
    const found = [];
    const d = this.descriptor;
    let control;
    for (let i = 0; i < d.length; i += d[i]) {
      if (d[i + 1] === 4) {
        if (d[i + 5] === 2) control = { interface: d[i + 2], string: d[i + 8] };
        else if (d[i + 5] === 10) found.push(control);
      } else if (d[i + 1] === 5 && (d[i + 3] & 3) === 2) {
        control[d[i + 2] & 0x80 ? 'in' : 'out'] = d[i + 2] & 15;
      }
    }
    return found;
  }

  next() {
    this.steps ??= this.script();
    this.steps.next();
  }

  received(endpoint, data) {
    if (endpoint !== 0) return this.onData[endpoint]?.(data);
    this.reply.push(...data);
    // An empty packet acknowledges a request that sends nothing back.
    if (this.wanted === 0 || data.length < 64 || this.reply.length >= this.wanted) this.next();
  }

  open(port, onData) {
    this.onData[port.in] = onData;
    this.control(0x21, SETUP.lineState, 3, port.interface, 0);
  }

  close(port) {
    this.control(0x21, SETUP.lineState, 0, port.interface, 0);
  }

  send(port, text) {
    this.queue.push({ endpoint: port.out, data: Uint8Array.from(Buffer.from(text)) });
    this.flush();
  }

  flush() {
    const [first] = this.queue;
    if (!first || !this.listening.has(first.endpoint)) return;
    this.queue.shift();
    this.listening.delete(first.endpoint);
    this.usb.endpointReadDone(first.endpoint, first.data);
  }
}
