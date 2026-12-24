// A TH-D74 on the other end, as FakeSerial in editor/test_codeplug.py: text commands, then programming mode as the
// firmware does it. It has the interface of radio.js's SerialLink.
const cat = (a, b) => { const o = new Uint8Array(a.length + b.length); o.set(a); o.set(b, a.length); return o; };
const bytes = s => Uint8Array.from(s, c => c.charCodeAt(0));
const check = (ok, what) => { if (!ok) throw new Error(`FakeSerial: ${what}`); };

export class FakeSerial {
  constructor(mem, { fail = null, answers = null } = {}) {
    this.mem = Uint8Array.from(mem);
    this.out = new Uint8Array(0);
    this.mode = 'cat';
    this.wait = false;
    this.log = [];
    this.fail = fail;
    this.timeout = 1;
    this.answers = answers;            // text commands other than 0M PROGRAM: command -> answer (for reads)
    this.closed = false;
  }

  resetInput() { this.out = new Uint8Array(0); }
  async close() { this.closed = true; }

  async write(b) {
    b = Uint8Array.from(b);
    if (this.mode === 'cat') {
      const t = String.fromCharCode(...b);
      if (t === '0M PROGRAM\r') { this.mode = 'prog'; this.out = cat(this.out, bytes('0M\r')); return; }
      check(this.answers, `unexpected ${JSON.stringify(t)}`);
      const c = t.slice(0, -1);
      this.log.push(c.slice(0, 2));
      const a = typeof this.answers === 'function' ? this.answers(c, this) : this.answers[c];
      if (a !== undefined && a !== null) this.out = cat(this.out, bytes(a + '\r'));
      return;
    }
    check(this.mode === 'prog', 'not in programming mode');
    if (b.length === 1 && b[0] === 0x06) { check(this.wait, 'ACK not expected'); this.wait = false; this.out = cat(this.out, [0x06]); return; }
    if (b.length === 1 && b[0] === 0x45) { this.mode = 'restarted'; this.out = cat(this.out, [0x06]); this.log.push('E'); return; }
    check(!this.wait && b[4] === 0, 'bad command');
    const a = b[1] << 16 | b[2] << 8 | b[3];
    if (b[0] === 0x52 && b.length === 5) {
      this.out = cat(this.out, cat(b.slice(0, 5).map((x, i) => i ? x : 0x57), this.mem.slice(a, a + 256)));
      this.wait = true;
      this.log.push(['R', a]);
    } else if (b[0] === 0x57 && b.length === 261) {
      const n = this.log.filter(x => x[0] === 'W').length;
      this.log.push(['W', a]);
      if (this.fail === n) { this.out = cat(this.out, [0x15]); return; }
      this.mem.set(b.slice(5), a);
      this.out = cat(this.out, [0x06]);
    } else {
      check(false, `unknown ${b.slice(0, 8)}`);
    }
  }

  async read(n) { const r = this.out.slice(0, n); this.out = this.out.slice(n); return r; }

  async readUntil(e) {
    const i = this.out.indexOf(e);
    return this.read(i < 0 ? this.out.length : i + 1);
  }
}
