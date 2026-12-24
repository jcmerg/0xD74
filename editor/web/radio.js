// The TH-D74 over USB with Web Serial (Chrome / Edge on a desktop computer). A port of the Radio and Programming
// classes of the former editor/editor.py. Reading uses ID and ZR (0xD74's memory read). Writing uses the radio's own PC
// programming mode, only for the parts of the codeplug the editor knows (codeplug.area).
import { area, strip, CodeplugError } from './codeplug.js';

export const USB_FILTER = { usbVendorId: 0x2166, usbProductId: 0x600B };   // the TH-D74 (as in install.py)

/** what Python's OSError was: a message for the user */
export class RadioError extends Error {
  constructor(message) { super(message); this.name = 'RadioError'; }
}
/** the radio no longer holds what was read */
export class Stale extends RadioError {
  constructor(message) { super(message); this.name = 'Stale'; }
}

export const sleep = ms => new Promise(r => setTimeout(r, ms));
const enc = s => Uint8Array.from(s, c => c.charCodeAt(0));
const latin1 = b => { let s = ''; for (const c of b) s += String.fromCharCode(c); return s; };

/** A Web Serial port with pyserial's behaviour: read(n) and readUntil() return what arrived before the timeout
 * (seconds, for the whole call); write() gives up after 3 seconds. */
export class SerialLink {
  constructor(port) {
    this.port = port;
    this.timeout = 1;
    this.buf = new Uint8Array(0);
    this.error = null;
    this.ended = false;
    this.wake = null;
    this.reader = port.readable.getReader();
    this.writer = port.writable.getWriter();
    this.pump = this.run();
  }

  static async open(port) {
    const options = { baudRate: 115200, dataBits: 8, stopBits: 1, parity: 'none', flowControl: 'none', bufferSize: 65536 };
    try {
      try {
        await port.open(options);
      } catch (e) {
        if (!e || e.name !== 'InvalidStateError') throw e;
        await port.close();               // still open from an earlier read or write in this page
        await port.open(options);
      }
    } catch (e) {
      if (e && e.name === 'InvalidStateError') throw new RadioError('Another program is using the radio. Close it and try again.');
      throw new RadioError("Can't open the radio's USB port. If another program is using the radio, close it; " +
        'otherwise check the cable and that the radio is on.');
    }
    try { await port.setSignals({ dataTerminalReady: true, requestToSend: true }); } catch { /* as pyserial on open */ }
    return new SerialLink(port);
  }

  async run() {
    try {
      for (;;) {
        const { value, done } = await this.reader.read();
        if (done) break;
        if (value && value.length) {
          const b = new Uint8Array(this.buf.length + value.length);
          b.set(this.buf); b.set(value, this.buf.length);
          this.buf = b;
          this.notify();
        }
      }
    } catch (e) {
      this.error = e;
    } finally {
      this.ended = true;
      this.notify();
    }
  }

  notify() { const w = this.wake; this.wake = null; if (w) w(); }

  async waitData(ms) {
    if (ms <= 0) return;
    let t;
    await Promise.race([new Promise(r => { this.wake = r; }), new Promise(r => { t = setTimeout(r, ms); })]);
    clearTimeout(t);
  }

  take(n) { const r = this.buf.slice(0, n); this.buf = this.buf.slice(n); return r; }

  failIfGone() {
    if (this.error) throw this.error;
    if (this.ended) { const e = new Error('The device disconnected.'); e.name = 'NetworkError'; throw e; }
  }

  async read(n) {
    const end = Date.now() + this.timeout * 1000;
    for (;;) {
      if (this.buf.length >= n) return this.take(n);
      if (this.ended && !this.buf.length) this.failIfGone();
      const left = end - Date.now();
      if (left <= 0 || this.ended) return this.take(n);
      await this.waitData(left);
    }
  }

  async readUntil(byte) {
    const end = Date.now() + this.timeout * 1000;
    for (;;) {
      const i = this.buf.indexOf(byte);
      if (i >= 0) return this.take(i + 1);
      if (this.ended && !this.buf.length) this.failIfGone();
      const left = end - Date.now();
      if (left <= 0 || this.ended) return this.take(this.buf.length);
      await this.waitData(left);
    }
  }

  async write(bytes) {
    this.failIfGone();
    let t;
    const timeout = new Promise((_, no) => { t = setTimeout(() => no(new RadioError('Write timeout')), 3000); });
    try { await Promise.race([this.writer.write(bytes), timeout]); } finally { clearTimeout(t); }
  }

  resetInput() { this.buf = new Uint8Array(0); }

  async close() {
    try { await this.reader.cancel(); } catch { /* gone */ }
    try { await this.pump; } catch { /* gone */ }
    try { this.reader.releaseLock(); } catch { /* gone */ }
    try { await Promise.race([this.writer.close(), sleep(1000).then(() => this.writer.abort())]); } catch { /* gone */ }
    try { this.writer.releaseLock(); } catch { /* gone */ }
    try { await this.port.close(); } catch { /* gone */ }
  }
}

export class Radio {
  /** link: a SerialLink, or anything with the same read / readUntil / write / resetInput / close / timeout */
  constructor(link) { this.s = link; }

  async close() { await this.s.close(); }

  async cmd(c) {
    await this.s.write(enc(c + '\r'));
    return strip(latin1(await this.s.readUntil(13)));
  }

  /** read twice: a link error must not end up in a codeplug */
  async block(addr, n) {
    const re = new RegExp(`^ZR [0-9A-Fa-f]{${2 * n}}$`);
    for (let k = 0; k < 5; k++) {
      const r = [];
      for (let j = 0; j < 2; j++) r.push(await this.cmd(`ZR ${addr.toString(16).toUpperCase().padStart(8, '0')},${n.toString(16).toUpperCase()}`));
      if (r[0] === r[1] && re.test(r[0])) {
        const h = r[0].slice(3), out = new Uint8Array(n);
        for (let i = 0; i < n; i++) out[i] = parseInt(h.substr(2 * i, 2), 16);
        return out;
      }
      await sleep(100);
      this.s.resetInput();
    }
    throw new RadioError('The radio stopped answering. Check the cable and read again.');
  }
}

/** the radio's PC programming mode (firmware 0xC00646E4..0xC0064A3C): after '0M PROGRAM', binary commands
 *     R a2 a1 a0 n          -> W a2 a1 a0 n + data; then ACK both ways
 *     W a2 a1 a0 n + data   -> ACK once it is stored           (n = 0: 256 bytes)
 *     E                     -> ACK, and the radio restarts
 * Nothing else is ever sent: that mode has other commands. */
export class Programming {
  static ACK = 0x06;
  static NAK = 0x15;

  constructor(radio) { this.s = radio.s; }

  static async enter(radio) {
    const a = await radio.cmd('0M PROGRAM');
    if (a !== '0M') throw new RadioError('The radio did not enter programming mode. Nothing was written.');
    await sleep(300);
    radio.s.resetInput();
    radio.s.timeout = 5;
    return new Programming(radio);
  }

  async read(addr) {
    const h = [addr >> 16 & 255, addr >> 8 & 255, addr & 255, 0];
    await this.s.write(Uint8Array.from([0x52, ...h]));                   // R
    const d = await this.s.read(5 + 256);
    if (d.length !== 261 || d[0] !== 0x57 || h.some((x, i) => d[1 + i] !== x))
      throw new RadioError('The radio gave an unexpected answer in programming mode.');
    await this.s.write(Uint8Array.from([Programming.ACK]));
    const a = await this.s.read(1);
    if (a.length !== 1 || a[0] !== Programming.ACK) throw new RadioError('The radio stopped answering in programming mode.');
    return d.slice(5);
  }

  async write(addr, data) {
    let known = false;
    for (let j = 0; j < 256 && !known; j++) known = !!area(addr + j);
    if (data.length !== 256 || addr % 256 || !known)
      throw new CodeplugError('Refused to write outside the parts of the codeplug the editor knows.');
    const b = new Uint8Array(261);
    b.set([0x57, addr >> 16 & 255, addr >> 8 & 255, addr & 255, 0]);  // W
    b.set(data, 5);
    await this.s.write(b);
    const a = await this.s.read(1);
    if (a.length !== 1 || a[0] !== Programming.ACK) throw new RadioError('The radio did not confirm a write.');
  }

  async leave() {
    await this.s.write(enc('E'));
    const a = await this.s.read(1);
    return a.length === 1 && a[0] === Programming.ACK;
  }
}
