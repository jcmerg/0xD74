// TH-D74 settings memory (320 KB, RAM mirror 0xC0C00000 on the radio) -> memory channels and 0xD74 settings.
//
// A port of editor/codeplug.py: same format, same rules, same messages. Codeplugs are Uint8Arrays; every editing
// function returns a new one and leaves its input alone. CodeplugError stands for Python's ValueError: a message for
// the user. Anything else thrown (TypeError) is a request the editor does not understand.
// editor/web/test/ replays the Python version's results through this file.
import MENU_JSON from './menu.js';

export class CodeplugError extends Error {
  constructor(message) { super(message); this.name = 'CodeplugError'; }
}
const fail = m => { throw new CodeplugError(m); };
const keyError = k => { throw new TypeError(`KeyError: ${k}`); };

// ---------------------------------------------------------------- Python semantics the rules depend on

// str.isspace() / re's \s in Python
const WS_CHARS = '\t\n\x0b\x0c\r\x1c\x1d\x1e\x1f \x85\xa0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008' +
  '\u2009\u200a\u2028\u2029\u202f\u205f\u3000';
const WS = new Set(WS_CHARS);
const WSC = '[\\t\\n\\x0b\\x0c\\r\\x1c-\\x1f \\x85\\xa0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000]';
export function strip(s) { return rstrip(lstrip(s)); }
export function lstrip(s) { let i = 0; while (i < s.length && WS.has(s[i])) i++; return s.slice(i); }
export function rstrip(s) { let i = s.length; while (i > 0 && WS.has(s[i - 1])) i--; return s.slice(0, i); }
const cpLen = s => { let n = 0; for (const _ of s) n++; return n; };   // len() counts code points
const hasOwn = (o, k) => Object.prototype.hasOwnProperty.call(o, k);

function floatRepr(x) {
  if (Number.isNaN(x)) return 'nan';
  if (!Number.isFinite(x)) return x > 0 ? 'inf' : '-inf';
  if (x === 0) return Object.is(x, -0) ? '-0.0' : '0.0';
  const [mant, ex] = Math.abs(x).toExponential().split('e');
  const e = Number(ex), d = mant.replace('.', '');
  let s;
  if (e < -4 || e >= 16) s = d[0] + (d.length > 1 ? '.' + d.slice(1) : '') + 'e' + (e < 0 ? '-' : '+') + String(Math.abs(e)).padStart(2, '0');
  else if (e >= d.length - 1) s = d + '0'.repeat(e - d.length + 1) + '.0';
  else if (e >= 0) s = d.slice(0, e + 1) + '.' + d.slice(e + 1);
  else s = '0.' + '0'.repeat(-e - 1) + d;
  return (x < 0 ? '-' : '') + s;
}

/** Python's repr() of a string */
export function pyRepr(s) {
  const q = s.includes("'") && !s.includes('"') ? '"' : "'";
  let out = q;
  for (const ch of s) {
    const c = ch.codePointAt(0);
    if (ch === '\\' || ch === q) out += '\\' + ch;
    else if (ch === '\t') out += '\\t';
    else if (ch === '\n') out += '\\n';
    else if (ch === '\r') out += '\\r';
    else if (c < 0x20 || c === 0x7F) out += '\\x' + c.toString(16).padStart(2, '0');
    else if (c < 0x7F || (ch !== ' ' && !/[\p{Cc}\p{Cf}\p{Cs}\p{Co}\p{Cn}\p{Zl}\p{Zp}\p{Zs}]/u.test(ch))) out += ch;
    else if (c <= 0xFF) out += '\\x' + c.toString(16).padStart(2, '0');
    else if (c <= 0xFFFF) out += '\\u' + c.toString(16).padStart(4, '0');
    else out += '\\U' + c.toString(16).padStart(8, '0');
  }
  return out + q;
}

/** Python's str() of a value from a form (JSON): None, True, 12, 1.5, 'x', [...] */
export function pyStr(v) {
  if (v === null || v === undefined) return 'None';
  if (v === true) return 'True';
  if (v === false) return 'False';
  if (typeof v === 'string') return v;
  if (typeof v === 'number') return Number.isInteger(v) && Math.abs(v) < 1e21 ? BigInt(v).toString() : floatRepr(v);
  if (Array.isArray(v)) return '[' + v.map(pyReprAny).join(', ') + ']';
  if (typeof v === 'object') return '{' + Object.entries(v).map(([k, x]) => pyRepr(k) + ': ' + pyReprAny(x)).join(', ') + '}';
  return String(v);
}
const pyReprAny = v => typeof v === 'string' ? pyRepr(v) : pyStr(v);

/** Python's truth value */
export function truthy(v) {
  if (v === null || v === undefined || v === false || v === 0 || v === '') return false;
  if (Array.isArray(v)) return v.length > 0;
  if (typeof v === 'object') return Object.keys(v).length > 0;
  return true;
}
const or = (a, b) => truthy(a) ? a : b;
/** dict.get(k, default) on a form; a form that is not a dict has no .get */
function get(s, k, dflt = null) {
  if (s === null || typeof s !== 'object' || Array.isArray(s)) throw new TypeError('not a form');
  return hasOwn(s, k) && s[k] !== undefined ? s[k] : dflt;
}
/** iterating a value as Python does: a string by characters, a dict by keys */
function pyIter(v) {
  if (typeof v === 'string') return [...v];
  if (Array.isArray(v)) return v;
  if (v !== null && typeof v === 'object') return Object.keys(v);
  throw new TypeError('not iterable');
}

const ND = /^\p{Nd}$/u;
function digit(ch) {                       // any Unicode decimal digit, as int() and float() take them
  const c = ch.codePointAt(0);
  if (c >= 48 && c <= 57) return c - 48;
  let s = c;
  while (ND.test(String.fromCodePoint(s - 1))) s--;
  return (c - s) % 10;
}
const asciiDigits = s => [...s].map(ch => ND.test(ch) ? String(digit(ch)) : ch).join('');

/** int(s) for a string: a BigInt, or null where Python raises ValueError */
export function pyInt(s) {
  const m = /^([+-]?)(\p{Nd}+(?:_\p{Nd}+)*)$/u.exec(strip(s));
  if (!m) return null;
  const ds = asciiDigits(m[2].replaceAll('_', ''));
  if (ds.length > 4300) return null;      // Python's limit for int(str)
  const v = BigInt(ds);
  return m[1] === '-' ? -v : v;
}

/** float(s) for a string: a number, or null where Python raises ValueError */
export function pyFloat(s) {
  s = strip(s);
  const sp = /^([+-]?)(inf|infinity|nan)$/i.exec(s);
  if (sp) return sp[2].toLowerCase() === 'nan' ? NaN : sp[1] === '-' ? -Infinity : Infinity;
  const D = '\\p{Nd}(?:_?\\p{Nd})*';
  const m = new RegExp(`^([+-]?)(${D})?(?:\\.(${D})?)?(?:[eE]([+-]?${D}))?$`, 'u').exec(s);
  if (!m || (m[2] === undefined && m[3] === undefined) || (!s.includes('.') && m[2] === undefined)) return null;
  const t = asciiDigits(s.replaceAll('_', ''));
  return Number(t);
}

/** f'{x:.{d}f}': correctly rounded, ties to even, as Python does */
export function pyFixed(x, d) {
  const neg = x < 0 || Object.is(x, -0);
  const dv = new DataView(new ArrayBuffer(8));
  dv.setFloat64(0, Math.abs(x));
  const hi = dv.getUint32(0), lo = dv.getUint32(4), ex = hi >>> 20 & 0x7FF;
  let mant = BigInt(hi & 0xFFFFF) << 32n | BigInt(lo), e;
  if (ex === 0) e = -1074; else { mant |= 1n << 52n; e = ex - 1075; }
  let num = mant * 10n ** BigInt(d), den = 1n;
  if (e >= 0) num <<= BigInt(e); else den <<= BigInt(-e);
  let q = num / den;
  const r2 = 2n * (num % den);
  if (r2 > den || (r2 === den && q % 2n === 1n)) q++;
  let s = q.toString().padStart(d + 1, '0');
  if (d) s = s.slice(0, s.length - d) + '.' + s.slice(s.length - d);
  return (neg ? '-' : '') + s;
}

/** round(x): ties to even */
function pyRound(x) {
  const f = Math.floor(x), d = x - f;
  return d > 0.5 ? f + 1 : d < 0.5 ? f : f % 2 === 0 ? f : f + 1;
}

const hex = (v, w) => v.toString(16).toUpperCase().padStart(w, '0');
const comma = v => String(v).replace(/\B(?=(\d{3})+(?!\d))/g, ',');
const plus = v => (v >= 0 ? '+' : '') + v;                  // f'{v:+d}'
const u16 = (b, a) => b[a] | b[a + 1] << 8;
const i16 = (b, a) => (b[a] | b[a + 1] << 8) << 16 >> 16;
const u32 = (b, a) => (b[a] | b[a + 1] << 8 | b[a + 2] << 16 | b[a + 3] << 24) >>> 0;
const put16 = (b, a, v) => { b[a] = v & 255; b[a + 1] = v >>> 8 & 255; };
const put32 = (b, a, v) => { b[a] = v & 255; b[a + 1] = v >>> 8 & 255; b[a + 2] = v >>> 16 & 255; b[a + 3] = v >>> 24 & 255; };
const utf8 = s => new TextEncoder().encode(s);
const latin1 = s => Uint8Array.from(s, c => c.charCodeAt(0));
function ljust(b, n, fill = 0) {
  if (b.length >= n) return b;
  const o = new Uint8Array(n).fill(fill);
  o.set(b);
  return o;
}
export function sameBytes(a, b, ao = 0, bo = 0, n = null) {
  if (n === null) { if (a.length !== b.length) return false; n = a.length; }
  for (let j = 0; j < n; j++) if (a[ao + j] !== b[bo + j]) return false;
  return true;
}
const copy = img => Uint8Array.from(img);

// ---------------------------------------------------------------- the image

export const IMAGE_SIZE = 0x50000;
export const CHANNELS = 1000;            // ordinary memories; above them: scan limits, priority, WX, call channels
export const ALL = 1137;                 // 1000..1099 program scan L0/U0..L49/U49, 1100 priority, 1101..1110 weather (K),
                                         // 1131..1136 call channels
export const CALL_NAMES = 0x14700;       // call channel k's name: 0x14700 + 16k, not in the name array
export const SPECIAL_GROUP = [[1000, 1100, 0x1E], [1100, 1101, 0x1F], [1131, 1137, 0x22]];   // [first, end, group]
export const CALL_LABELS = ['Call 144 FM', 'Call 144 DV', 'Call 220 FM', 'Call 220 DV', 'Call 430 FM', 'Call 430 DV'];
export const FLAGS = 0x2000, RECORDS = 0x4000, NAMES = 0x10000, GROUP_NAMES = 0x10000 + 1152 * 16;
export const GROUPS = 30;

export function label(n) {
  if (n < CHANNELS) return String(n).padStart(3, '0');
  if (n < 1100) return 'LU'[n % 2] + Math.floor((n - 1000) / 2);
  if (n === 1100) return 'Priority';
  if (n < 1131) return `WX ${n - 1100}`;
  return CALL_LABELS[n - 1131];
}

export function editable(n) {
  // memories, scan limits, priority and call channels; not the weather channels (factory data)
  return (0 <= n && n < 1101) || (1131 <= n && n < ALL);
}

export function name_addr(n) { return n >= 1131 ? CALL_NAMES + 16 * (n - 1131) : NAMES + 16 * n; }
const rec = n => RECORDS + Math.floor(n / 6) * 256 + n % 6 * 40;

export const STEPS = ['5', '6.25', '8.33', '9', '10', '12.5', '15', '20', '25', '30', '50', '100'];
export const MODES = ['FM', 'DV', 'AM', 'LSB', 'USB', 'CW', 'NFM', 'DR'];
export const DIGITAL = ['DMR', 'YSF', 'NXDN', 'M17', 'P25'];
export const TONES = [67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5, 94.8, 97.4, 100.0, 103.5, 107.2, 110.9, 114.8,
  118.8, 123.0, 127.3, 131.8, 136.5, 141.3, 146.2, 151.4, 156.7, 162.2, 167.9, 173.8, 179.9, 186.2, 192.8,
  203.5, 206.5, 210.7, 218.1, 225.7, 229.1, 233.6, 241.8, 250.3, 254.1];
export const DCS = `023 025 026 031 032 036 043 047 051 053 054 065 071 072 073 074 114 115 116 122 125 131 132
  134 143 145 152 155 156 162 165 172 174 205 212 223 225 226 243 244 245 246 251 252 255 261 263 265 266 271 274 306
  311 315 325 331 332 343 346 351 356 364 365 371 411 412 413 423 431 432 445 446 452 454 455 462 464 465 466 503 506
  516 523 526 532 546 565 606 612 624 627 631 632 654 662 664 703 712 723 731 732 734 743 754`.split(/\s+/).map(Number);
export const CROSS = ['DCS/Off', 'Tone/DCS', 'DCS/CTCSS', 'Tone/CTCSS'];
const tone1 = t => t.toFixed(1);                 // str() of a tone: 67.0, 131.8

/** a fixed-length radio string: up to NUL or erased flash */
export function text(b) {
  let s = '';
  for (const c of b) {
    if (c === 0 || c === 0xFF) break;
    s += String.fromCharCode(c);
  }
  return rstrip(s);
}

// (?<![0-9A-Za-z])(?i:KEY)[0-9]{1,3}(?![0-9A-Za-z]); the names are plain ASCII or Latin-1 here
const ci = key => [...key].map(c => `[${c.toLowerCase()}${c.toUpperCase()}]`).join('');
const wordRe = (key, cap, flags) => new RegExp(`(?<![0-9A-Za-z])${ci(key)}(${cap ? '' : '?:'}[0-9]{1,3})(?![0-9A-Za-z])`, flags);

/** the number of a word like CC7 / TS1 in a memory name; null = none (firmware: name_word) */
export function name_word(name, key, top) {
  const re = wordRe(key, true, 'g');
  let m;
  while ((m = re.exec(name))) {
    if (Number(m[1]) <= top) return Number(m[1]);
  }
  return null;
}

/** what a DV / DR channel with this UR call is (firmware: parse_ur). mode 'D-STAR' = no target of ours */
export function parse_ur(ur, name = '') {
  const dstar = { mode: 'D-STAR' };
  if (ur.length > 3 && ur.startsWith('M17')) return { mode: 'M17', target: ur.slice(3, 8) };
  if (ur.length >= 2 && ur[0] === 'U') {
    if (/^[0-9]+$/.test(ur.slice(1)) && 1 <= Number(ur.slice(1)) && Number(ur.slice(1)) <= 16777215)
      return { mode: 'P25', private: true, target: String(Number(ur.slice(1))) };
    return dstar;
  }
  if (ur.length > 3 && ur.startsWith('P25')) {
    if (/^[0-9]+$/.test(ur.slice(3)) && Number(ur.slice(3)) <= 65535)
      return { mode: 'P25', private: false, target: String(Number(ur.slice(3))) };
    return dstar;
  }
  if (ur.startsWith('YSF')) {
    if (/^[0-9]*$/.test(ur.slice(3)) && Number(ur.slice(3) || 0) < 100) return { mode: 'YSF', dgid: Number(ur.slice(3) || 0) };
    return dstar;
  }
  if (/^N[X0-9]/.test(ur)) {
    const m = /^N(?:X(PC?)?)?([0-9]+)(?:\/([0-9]+))?$/.exec(ur), ran = m?.[3] ? Number(m[3]) : name_word(name, 'RAN', 63) ?? 1;
    if (m && 1 <= Number(m[2]) && Number(m[2]) <= 65535 && ran <= 63)
      return { mode: 'NXDN', private: !!m[1], target: String(Number(m[2])), ran };
    return dstar;
  }
  const m = /^(TG?|PC?)([0-9]+)(?:\/([12]))?$/.exec(ur);
  if (m && 1 <= Number(m[2]) && Number(m[2]) <= 16777215) {
    const slot = m[3] ? Number(m[3]) : name_word(name, 'TS', 2) === 1 ? 1 : 2;
    return { mode: 'DMR', private: ur[0] === 'P', target: String(Number(m[2])), slot, cc: name_word(name, 'CC', 15) };
  }
  return dstar;
}

const firstDigital = name => DIGITAL.find(d => name.toUpperCase().startsWith(d)) ?? null;

export function channel(img, n) {
  const fa = FLAGS + 4 * n;
  if (img[fa] === 0xFF) return null;
  const o = rec(n), na = name_addr(n);
  const freq = u32(img, o), offs = u32(img, o + 4);
  const name = text(img.subarray(na, na + 16)), ur = text(img.subarray(o + 15, o + 23));
  const stock = MODES[img[o + 9] >> 4 & 7];
  const t = img[o + 10], shift = t & 3, split = !!(t & 4);
  const c = {
    n, name, freq, stock, step: img[o + 8] >> 4 < 12 ? STEPS[img[o + 8] >> 4] : '?',
    shift: split ? 'split' : ['', '+', '-', '?'][shift], offset: split || shift ? offs : 0,
    tx: split ? offs : shift === 1 ? freq + offs : shift === 2 ? freq - offs : freq,
    ur: '', group: img[fa + 2] < GROUPS && n < CHANNELS ? img[fa + 2] : null, skip: !!(img[fa + 1] & 1) && n < CHANNELS,
    tone: '', warn: [], label: label(n),
  };
  if (t & 0x80 && img[o + 11] < TONES.length) c.tone = `Tone ${tone1(TONES[img[o + 11]])}`;
  else if (t & 0x40 && img[o + 12] < TONES.length) c.tone = `CTCSS ${tone1(TONES[img[o + 12]])}`;
  else if (t & 0x20 && img[o + 13] < DCS.length) c.tone = `DCS ${String(DCS[img[o + 13]]).padStart(3, '0')}`;
  else if (t & 0x10) c.tone = `Cross ${CROSS[img[o + 14] >> 4 & 3]}`;
  if (stock === 'DV' || stock === 'DR') {
    Object.assign(c, parse_ur(ur, name), { ur, rpt1: text(img.subarray(o + 23, o + 31)), rpt2: text(img.subarray(o + 31, o + 39)), rxonly: false });
  } else {
    const own = firstDigital(name);                 // receive only, by the memory's name
    Object.assign(c, { mode: own || stock, rxonly: !!own });
    if (own === 'DMR') c.cc = name_word(name, 'CC', 15);
  }
  c.warn = warnings(c);
  return c;
}

export function warnings(c) {
  const w = [];
  if (c.mode === 'DMR') {
    const bad = /(?<![0-9A-Za-z])CC([0-9]+)(?![0-9A-Za-z])/i.exec(c.name);
    if (bad && c.cc == null) w.push(`Color code ${bad[1]} in the name is not 0 to 15, so the radio ignores it.`);
  }
  if ((c.stock === 'DV' || c.stock === 'DR') && c.mode === 'D-STAR') {
    const own = firstDigital(c.name);
    if (own) w.push(`Named ${own}, but its UR call is not a ${own} target: this channel is D-STAR.`);
    else if (/^(TG?[0-9]|PC?[0-9]|P25[0-9]|NX(PC)?[0-9]|YSF[0-9])/.test(c.ur))
      w.push(`UR call ${c.ur} looks like one of our modes but is not valid: this channel is D-STAR.`);
  }
  if (c.mode === 'D-STAR' && c.stock === 'DV' && c.shift)
    w.push('Direct call with a transmit shift: repeaters and duplex hotspots ignore it. ' +
      'Set it to go through a repeater or hotspot.');
  if (c.rxonly) w.push(`Receive only: to transmit ${c.mode}, set the channel to DV with a ${c.mode} UR call.`);
  return w;
}

/** a setting stored as {value, ~value}; null = never set */
export function pair(img, addr) {
  const v = u32(img, addr), n = u32(img, addr + 4);
  return v === (n ^ 0xFFFFFFFF) >>> 0 ? v : null;
}

export function settings(img) {
  const ric = pair(img, 0x10E4) || 0, ids = pair(img, 0x10F0) || 0, nx = pair(img, 0x10F8) || 0;
  let sel = img[0x10EC], learned = i16(img, 0x10EE);
  const nsel = img[0x10ED];
  if ((sel ^ nsel) !== 0xFF || (sel & 63) >= 42) { sel = 0; learned = 0x7FFF; }
  const trim = sel & 63, nac = nx >>> 16;
  const my = img[0x2B0] < 6 ? img[0x2B0] : 0;
  return {
    my_call: text(img.subarray(0x2B1 + 12 * my, 0x2B9 + 12 * my)),
    dmr_id: 1 <= ids && ids <= 16777215 ? ids : 0,
    dmr_cc: (ric >>> 24 & 15) ^ 1,
    nxdn_id: nx & 0xFFFF,
    p25_nac: nac & 0x8000 ? hex(nac & 0xFFF, 3) : 'Auto' + (nac & 0xFFF ? ` (heard ${hex(nac & 0xFFF, 3)})` : ''),
    pager_ric: ric & 0x1FFFFF,
    tx_trim: TRIM[trim ? trim - 1 : 20],
    mmdvm: ['Off', 'Terminal', 'Off', 'Hotspot'][sel >> 6],
  };
}

export function decode(img) {
  if (img.length !== IMAGE_SIZE) fail(`This file is ${comma(img.length)} bytes. An 0xD74 codeplug is ${comma(IMAGE_SIZE)} bytes.`);
  const ch = [];
  for (let n = 0; n < CHANNELS; n++) { const c = channel(img, n); if (c) ch.push(c); }
  if (ch.filter(c => !(100_000 <= c.freq && c.freq <= 524_000_000) || c.freq % 10 > 0).length > ch.length / 20)
    fail('This file does not look like a TH-D74 codeplug.');
  const s = settings(img);
  for (const c of ch) {
    if (c.mode === 'DMR') {
      c.cc_from = c.cc == null ? 'menu 992' : 'name';
      c.cc = c.cc == null ? s.dmr_cc : c.cc;
    }
  }
  const nums = [];
  for (let n = 1000; n < 1111; n++) nums.push(n);
  for (let n = 1131; n < ALL; n++) nums.push(n);
  const special = nums.map(n => channel(img, n) || { n, label: label(n), empty: true })
    .filter(c => c.n < 1101 || c.n >= 1131 || !c.empty);
  const groups = [];
  for (let g = 0; g < GROUPS; g++) groups.push(group_name(img, g) || `GRP-${g}`);
  return { channels: ch, settings: s, lists: lists(img), menu: menu(img), special, ...dstar_lists(img), groups };
}

// ---------------------------------------------------------------- editing

/** the memory name with its CC / TS / RAN word set to value (null: removed); keeps its place in the name */
export function set_word(name, key, value) {
  const nw = value === null || value === undefined ? '' : `${key}${value}`;
  let out;
  if (nw && wordRe(key, false, '').test(name)) {
    const first = name.replace(wordRe(key, false, ''), () => '\0');
    out = first.replace(wordRe(key, false, 'g'), '').split('\0').join(nw);
  } else {
    out = name.replace(wordRe(key, false, 'g'), '') + (nw ? ' ' + nw : '');
  }
  return strip(out.replace(/ {2,}/g, ' '));
}

export function number(v, what, low, high) {
  const n = pyInt(pyStr(v));
  if (n === null) fail(`${what} must be a number from ${low} to ${high}.`);
  if (n < BigInt(low) || n > BigInt(high)) fail(`${what} must be from ${low} to ${high}.`);
  return Number(n);
}

/** [UR call, memory name] for one of our modes */
export function make_ur(s, name) {
  const mode = s.mode, priv = truthy(get(s, 'private'));
  if (mode === 'DMR') {
    const dst = number(get(s, 'target'), priv ? 'DMR ID' : 'Talkgroup', 1, 16777215);
    const slot = number(get(s, 'slot', 2), 'Timeslot', 1, 2);
    const cc = get(s, 'cc');
    name = set_word(name, 'CC', cc === null || cc === '' ? null : number(cc, 'Color code', 0, 15));
    const tail = slot === 1 ? '/1' : '';
    const forms = (priv ? ['PC', 'P'] : ['TG', 'T']).map(p => p + dst);
    const want = { mode: 'DMR', private: priv, target: String(dst), slot };
    const tries = forms.map(f => [f + tail, set_word(name, 'TS', null)]);
    if (slot === 1) tries.push(...forms.map(f => [f, set_word(name, 'TS', 1)]));   // no room in the UR call: the timeslot goes into the name
    for (const [ur, nm] of tries) {
      const p = parse_ur(ur, nm);
      if (ur.length <= 8 && Object.entries(want).every(([k, v]) => p[k] === v)) return [ur, nm];
    }
    fail(`${priv ? 'Private call to' : 'Talkgroup'} ${dst} does not fit in the radio's 8-character UR call.`);
  }
  if (mode === 'P25') {
    const dst = number(get(s, 'target'), priv ? 'Unit ID' : 'Talkgroup', priv ? 1 : 0, priv ? 16777215 : 65535);
    return [(priv ? 'U' : 'P25') + dst, name];
  }
  if (mode === 'NXDN') {
    const dst = number(get(s, 'target'), priv ? 'Unit ID' : 'Talkgroup', 1, 65535);
    const ran = number(get(s, 'ran', 1), 'RAN', 0, 63);
    const forms = (priv ? ['NXPC', 'NXP'] : ['NX', 'N']).map(p => p + dst), bare = set_word(name, 'RAN', null);
    const tries = forms.map(f => [f + (ran !== 1 ? `/${ran}` : ''), bare]);
    if (ran !== 1) tries.push(...forms.map(f => [f, set_word(name, 'RAN', ran)]));   // no room in the UR call: the RAN goes into the name
    return tries.find(t => t[0].length <= 8);
  }
  if (mode === 'YSF') {
    const d = get(s, 'dgid');
    const none = d === null || d === '' || d === 0 || d === false || d === '0';       // Python: False == 0
    if (!none && !hasOwn(s, 'dgid')) keyError('dgid');
    return ['YSF' + (none ? '' : String(number(s.dgid, 'DG-ID', 0, 99))), name];
  }
  if (mode === 'M17') {
    const t = strip(pyStr(or(get(s, 'target'), ''))).toUpperCase();
    if (!/^[A-Z0-9]{1,5}$/.test(t)) fail('An M17 destination is 1 to 5 letters and digits, such as ECHO, ALL or 672E.');
    return ['M17' + t, name];
  }
  fail(`Unknown mode ${pyStr(mode)}.`);
}

/** a repeater callsign with its module letter as the 8th character */
export function rpt_call(v, what) {
  const m = /^(?:([A-Z0-9/]{3,6}) +([A-Z])|([A-Z0-9/]{7})([A-Z]))$/.exec(strip(pyStr(v).toUpperCase()));
  const [call, module] = m ? [m[1] || m[3], m[2] || m[4]] : ['', ''];
  if (!/[0-9]/.test(call)) fail(`${what} must be a callsign and a module letter, such as N0CALL B.`);
  return call.padEnd(7) + module;
}

/** 'in use' byte of the channel flags: the radio's band number (firmware table 0xC0027E54) */
export function band_flag(freq) {
  for (const [top, v] of [[1_710_000, 3], [29_700_000, 4], [76_000_000, 5], [108_000_000, 6], [136_000_000, 7],
    [174_000_000, 0], [216_000_000, 9], [410_000_000, 1], [470_000_000, 2]]) {
    if (freq < top) return v;
  }
  return 12;
}

const MHZ = new RegExp(`^${WSC}*([0-9]{1,4})(?:\\.([0-9]{1,6}))?${WSC}*$`);
export function mhz(v, what) {
  const m = MHZ.exec(pyStr(v));
  if (!m) fail(`${what} must be in MHz, such as 438.725.`);
  return Number(m[1]) * 1_000_000 + Number((m[2] || '').padEnd(6, '0'));
}

/** [flags, record, name] for channel n from the form s. Fields the form does not change keep their bytes. */
export function channel_bytes(img, n, s) {
  const old = channel(img, n);
  const o = rec(n);
  const mode = get(s, 'mode');
  let stock = DIGITAL.includes(mode) || mode === 'D-STAR' ? 'DV' : mode;
  if (!MODES.includes(stock)) fail('Choose a mode.');
  let name = strip(pyStr(or(get(s, 'name'), '')));
  if (!/^[ -~]*$/.test(name)) fail('The name can use only plain letters, digits and punctuation.');
  if (!name && !(old && !old.name) && n < CHANNELS) fail('Give the channel a name.');
  const sp = SPECIAL_GROUP.find(([a, b]) => a <= n && n < b);
  const special = sp ? sp[2] : null;
  let f, r;
  if (old) {
    f = img.slice(FLAGS + 4 * n, FLAGS + 4 * n + 4);
    r = img.slice(o, o + 40);
  } else {
    f = Uint8Array.from([0, 0, special || 0, 0xFF]);
    r = new Uint8Array(40);
    r.set([0, 0x01, 0, 8, 8, 0, 0x0C], 8);
    r.set(latin1('CQCQCQ\0\0DIRECT\0\0DIRECT\0\0\0'), 15);
  }
  let rpts = null, ur;
  // mode, UR call
  if (DIGITAL.includes(mode)) {
    [ur, name] = make_ur(s, name);
  } else if (mode === 'D-STAR') {
    ur = rstrip(pyStr(or(get(s, 'ur'), 'CQCQCQ')).toUpperCase());    // leading spaces count: '       U' = unlink
    if (!/^[A-Z0-9/ ]{1,8}$/.test(ur) || !strip(ur)) fail('A UR call is 1 to 8 letters, digits, spaces or /.');
    if (parse_ur(ur, name).mode !== 'D-STAR')
      fail(`UR call ${ur} would make this a ${parse_ur(ur, name).mode} channel. Choose that mode instead.`);
    // through a repeater or (duplex) hotspot the channel must be DR with RPT1 / RPT2: only then does the radio set the
    // header's repeater flag, and they ignore a call without it. DV is direct, radio to radio.
    const path = or(get(s, 'path'), old && old.stock === 'DR' ? 'repeater' : 'direct');
    if (path === 'repeater') {
      stock = 'DR';
      rpts = [['rpt1', 'RPT1'], ['rpt2', 'RPT2']].map(([k, w]) => rpt_call(or(get(s, k), or(old ? (old[k] ?? null) : null, '')), w));
    } else if (path !== 'direct') {
      fail('Choose how the call goes out.');
    }
  } else {
    ur = null;
  }
  if (ur !== null && ur.length > 8) fail(`This call needs the UR call ${ur}, which is longer than the radio's 8 characters.`);
  if (cpLen(name) > 16) fail(`The name becomes "${name}", which is ${cpLen(name)} characters. Shorten it to fit 16.`);
  if (ur !== null && (!old || ur !== old.ur)) r.set(ljust(utf8(ur), 8), 15);
  if (rpts) {
    for (const [k, a] of [['rpt1', 23], ['rpt2', 31]]) {
      const v = rpts[k === 'rpt2' ? 1 : 0];
      if (!old || v !== old[k]) r.set(utf8(v), a);
    }
  }
  if (!old || stock !== old.stock) {
    const digital = stock === 'DV' || stock === 'DR';
    r[9] = r[9] & 0x07 | MODES.indexOf(stock) << 4 | (stock === 'NFM' ? 0x08 : 0);
    if (!old || digital !== (old.stock === 'DV' || old.stock === 'DR')) {
      r[14] = r[14] & 0xF0 | (digital ? 0x08 : 0x0C);
      if (digital) r[10] &= 0x0F;                      // no tones on a digital channel
    }
  }
  // frequency, step, shift
  const freq = mhz(get(s, 'freq'), 'The receive frequency');
  if (!(100_000 <= freq && freq < 524_000_000)) fail('The receive frequency must be from 0.1 to 524 MHz.');
  if (!old || freq !== old.freq) {
    if (freq % 5000 && freq % 6250) fail('The receive frequency must be on a 5 or 6.25 kHz step.');
    const step = r[8] >> 4 < 12 ? STEPS[r[8] >> 4] : '?';
    if (!old || ['?', '8.33', '9'].includes(step) || freq % Math.trunc(Number(step) * 1000))
      r[8] = r[8] & 0x0F | (freq % 5000 === 0 ? 0x00 : 0x10);
    put32(r, 0, freq);
    f[0] = band_flag(freq);
  }
  const shift = or(get(s, 'shift'), '');
  if (!['', '+', '-', 'split'].includes(shift) || (shift === 'split' && !(old && old.shift === 'split'))) fail('Choose a shift.');
  if (shift !== 'split') {
    const offs = shift ? mhz(or(get(s, 'offset'), 0), 'The offset') : 0;
    if (shift && !(0 < offs && offs < 30_000_000)) fail('The offset must be above 0 and below 30 MHz.');
    if (!old || shift !== old.shift || offs !== old.offset) {
      r[10] = r[10] & 0xF8 | ['', '+', '-'].indexOf(shift);
      put32(r, 4, offs);
    }
  }
  // tone
  let tone = or(get(s, 'tone'), '');
  if (stock === 'DV' || stock === 'DR') tone = '';
  if (tone !== (old ? old.tone : '')) {
    if (typeof tone !== 'string') throw new TypeError('tone');
    const sp1 = tone.indexOf(' ');
    const kind = sp1 < 0 ? tone : tone.slice(0, sp1), val = sp1 < 0 ? '' : tone.slice(sp1 + 1);
    r[10] &= 0x0F;
    let k = -1;
    if (kind === 'Tone') { r[10] |= 0x80; const x = pyFloat(val); k = x === null ? -1 : TONES.indexOf(x); if (k >= 0) r[11] = k; }
    else if (kind === 'CTCSS') { r[10] |= 0x40; const x = pyFloat(val); k = x === null ? -1 : TONES.indexOf(x); if (k >= 0) r[12] = k; }
    else if (kind === 'DCS') {
      r[10] |= 0x20; const x = pyInt(val);
      k = x === null || x > 9999n || x < -9999n ? -1 : DCS.indexOf(Number(x)); if (k >= 0) r[13] = k;
    } else if (!kind) k = 0;
    if (k < 0) fail(`${tone} is not a tone this radio has.`);
  }
  // group, scan skip
  if (special === null) {                              // scan limits, priority and call channels keep their own group byte
    const g = get(s, 'group');
    if (g !== null && g !== '') f[2] = number(g, 'Group', 0, GROUPS - 1);
    f[1] = f[1] & 0xFE | (truthy(get(s, 'skip')) ? 1 : 0);
  } else {
    f[2] = special;
  }
  return [f, r, ljust(utf8(name), 16)];
}

/** a copy of the codeplug with channel n set from the form s, or deleted (s null) */
export function edit(img, n, s) {
  n = number(n, 'Channel', 0, ALL - 1);
  if (!editable(n)) fail('The weather channels are set at the factory; the editor leaves them alone.');
  const out = copy(img), o = rec(n), na = name_addr(n);
  if (s === null || s === undefined) {
    if (n >= 1131) fail('A call channel can be changed but not deleted.');
    out[FLAGS + 4 * n] = 0xFF; out[FLAGS + 4 * n + 1] = 0;
    out.fill(0xFF, o, o + 40);
    out.fill(0, na, na + 16);
    return out;
  }
  const [f, r, name] = channel_bytes(img, n, s);
  out.set(f, FLAGS + 4 * n); out.set(r, o); out.set(name, na);
  const c = channel(out, n);                           // what the radio will make of it
  // (an FM channel named DMR..., YSF... receives that mode: c.mode is then that one)
  if ((c.rxonly ? c.stock : c.mode) !== s.mode || c.freq !== mhz(s.freq, 'The receive frequency'))
    fail(`The radio would treat this as ${c.mode}, not ${pyStr(s.mode)}.`);
  if (s.mode === 'DMR') {
    const cc = get(s, 'cc');
    if (c.cc !== (cc === null || cc === '' ? null : Number(pyInt(pyStr(s.cc)))))
      fail('The name has another word that looks like a color code. Remove it from the name.');
  }
  return out;
}

/** [address, length] of channel n's flags, record and name */
export function parts(n) { return [[FLAGS + 4 * n, 4], [rec(n), 40], [name_addr(n), 16]]; }

/** channels that differ between two codeplugs */
export function changed(a, b) {
  const out = [];
  for (let n = 0; n < ALL; n++) {
    if (editable(n) && parts(n).some(([p, k]) => !sameBytes(a, b, p, p, k))) out.push(n);
  }
  return out;
}

/** dst with those channels taken from src */
export function copy_channels(src, dst, numbers) {
  const out = copy(dst);
  for (const n of numbers) for (const [p, k] of parts(n)) out.set(src.subarray(p, p + k), p);
  return out;
}

// ---------------------------------------------------------------- group names

export function group_name(img, g) { return text(img.subarray(GROUP_NAMES + 16 * g, GROUP_NAMES + 16 * g + 16)); }

/** a copy with group g renamed. Empty = the radio's default name, GRP-n (firmware setter 0xC006076C) */
export function set_group(img, g, name) {
  g = number(g, 'Group', 0, GROUPS - 1);
  name = strip(pyStr(or(name, ''))) || `GRP-${g}`;
  if (!/^[ -~]{1,16}$/.test(name)) fail('A group name is up to 16 plain letters, digits and punctuation.');
  const out = copy(img);
  out.set(ljust(utf8(name), 16), GROUP_NAMES + 16 * g);
  return out;
}

// ---------------------------------------------------------------- lists: DTMF, EchoLink, D-STAR texts, APRS phrases ...
// Lengths and characters are the firmware's own text editor's (descriptor table 0xC0060240, DTMF digit sets
// 0xC0148F90).

export const UPPER = '0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ';
const range = (a, b) => { const o = []; for (let i = a; i < b; i++) o.push(i); return o; };
export const CS = {
  text: String.fromCharCode(...range(0x20, 0x7F)),
  latin: String.fromCharCode(...range(0x20, 0x7F), ...range(0xA0, 0x100)),   // the radio's font has Latin-1
  msg: UPPER + 'abcdefghijklmnopqrstuvwxyz !"#$%&\'()*+,-./:;<=>?@[\\]^_`}',
  dstar: UPPER + '/ ',
  echo: UPPER + '-/@ ',
  dtmf: '0123456789ABCD*# ',
  node: '0123456789ABCD*#',
  call: UPPER + '-', callstar: UPPER + '-*', calls: UPPER + '-,', callsstar: UPPER + '-,*',
  upper: UPPER, digits: '0123456789',
};
export const CS_TEXT = {
  text: 'letters, digits, spaces and punctuation', latin: 'letters (also accented), digits, spaces and punctuation',
  msg: 'letters, digits, spaces and most punctuation',
  dstar: 'capital letters, digits, / and spaces', echo: 'capital letters, digits, -, /, @ and spaces',
  dtmf: '0-9, A-D, * and #, and spaces for pauses', node: '0-9, A-D, * and #',
  call: 'capital letters, digits and -', callstar: 'capital letters, digits, - and *',
  calls: 'capital letters, digits, - and commas', callsstar: 'capital letters, digits, -, * and commas',
  upper: 'capital letters and digits', digits: 'digits',
};
export const CALL_CHANNELS = ['144 MHz FM', '144 MHz DV', '220 MHz FM', '220 MHz DV', '430 MHz FM', '430 MHz DV'];
export const STATUS = [0x1230, 0x1260, 0x1290, 0x12C0, 0x1300];

export function F(key, label, addr, size, cs = 'text', maxlen = null, kind = 'text') {
  return { key, label, addr, size, cs, max: maxlen || size, kind };
}

export const LISTS = {
  dtmf: { title: 'DTMF memories', tab: 'DTMF', count: 10, row: i => String(i),
    fields: [F('name', 'Name', i => 0x100 + 16 * i, 16), F('code', 'Code', i => 0x40 + 16 * i, 16, 'dtmf')] },
  echolink: { title: 'EchoLink memories', tab: 'DTMF', count: 10, row: i => `EL${i}`,
    fields: [F('name', 'Name', i => 0x250 + 8 * i, 8, 'echo'), F('code', 'Node', i => 0x200 + 8 * i, 8, 'node')] },
  mycall: { title: 'MY callsign: your own callsign', tab: 'D-STAR', count: 6, row: i => String(i + 1), pick: [0x2B0, 0],
    fields: [F('call', 'Callsign', i => 0x2B1 + 12 * i, 8, 'dstar'), F('ext', 'Extension', i => 0x2B9 + 12 * i, 4)] },
  txmsg: { title: 'TX message', tab: 'D-STAR', count: 5, row: i => String(i + 1), pick: [0x1A60, 1],
    fields: [F('text', 'Message', i => 0x1A61 + 20 * i, 20)] },
  phrases: { title: 'APRS user phrases', tab: 'APRS', count: 20, row: i => String(i + 1),
    fields: [F('text', 'Phrase', i => 0x1500 + 32 * i, 32, 'msg')] },
  status: { title: 'APRS status texts', tab: 'APRS', count: 5, row: i => String(i + 1),
    fields: [F('text', 'Status text', i => STATUS.at(i), 42)] },
  fm: { title: 'FM radio memories', tab: 'FM radio', count: 10, row: i => String(i),
    fields: [F('freq', 'MHz', i => 0x4CD00 + 24 * i, 4, 'text', null, 'fm'), F('name', 'Name', i => 0x4CD05 + 24 * i, 16)] },
};

function hashable(k) { if (k !== null && typeof k === 'object') throw new TypeError('unhashable'); return k; }
const inDict = (d, k) => typeof hashable(k) === 'string' && hasOwn(d, k);

/** bytes the radio keeps for something else: DTMF memory 0's code (0x40) holds stray system bytes on some radios,
 * which the radio itself shows as symbols. Codes and names are stored as plain characters (table 0xC0052B94:
 * {code, name}; the name setter 0xC0052B60 writes the second address). */
export function list_locked(img, sec, i, key) {
  if (sec === 'dtmf' && key === 'code' && i === 0) {
    for (let a = 0x40; a < 0x50 && img[a] !== 0; a++) if (!(0x20 <= img[a] && img[a] < 0x7F)) return true;
  }
  return false;
}

export function list_value(img, sec, i, f) {
  const a = f.addr(i);
  if (f.kind === 'fm') {
    const v = u32(img, a);
    return v === 0xFFFFFFFF ? '' : v % 10000 === 0 ? pyFixed(v / 1e6, 2).replace(/0+$/, '').replace(/\.+$/, '') : pyFixed(v / 1e6, 3);
  }
  if (list_locked(img, sec, i, f.key)) return '';
  return text(img.subarray(a, a + f.size));
}

export function lists(img) {
  const out = {};
  for (const [sec, d] of Object.entries(LISTS)) {
    const rows = range(0, d.count).map(i => {
      const row = { i, row: d.row(i) };
      for (const f of d.fields) row[f.key] = list_value(img, sec, i, f);
      row.locked = d.fields.filter(f => list_locked(img, sec, i, f.key)).map(f => f.key);
      return row;
    });
    out[sec] = { title: d.title, tab: d.tab, rows,
      fields: d.fields.map(f => ({ key: f.key, label: f.label, max: f.max, kind: f.kind, chars: CS_TEXT[f.cs] ?? '' })) };
    if (d.pick) {
      const [a, first] = d.pick;
      out[sec].pick = first <= img[a] && img[a] < first + d.count ? img[a] - first : null;
      out[sec].off = first === 1;                      // selector 0 = none
    }
  }
  return out;
}

const badChars = (v, cs) => [...new Set(v)].filter(c => !CS[cs].includes(c)).sort((x, y) => x.codePointAt(0) - y.codePointAt(0));

/** a copy with one field of one list entry set; key 'pick' chooses the entry in use (value null = none) */
export function set_list(img, sec, i, key, value) {
  if (!inDict(LISTS, sec)) fail('Unknown list.');
  const d = LISTS[sec];
  const out = copy(img);
  if (key === 'pick') {
    if (!d.pick) keyError('pick');
    const [a, first] = d.pick;
    if ((value === null || value === undefined) && first === 1) out[a] = 0;
    else out[a] = first + number(value, 'Entry', 0, d.count - 1);
    return out;
  }
  i = number(i, 'Entry', 0, d.count - 1);
  const f = d.fields.find(x => x.key === key);
  if (!f) fail('Unknown field.');
  const a = f.addr(i);
  let v = pyStr(or(value, ''));
  if (f.kind === 'fm') {
    if (!strip(v)) {                                   // cleared as the radio does (0xC001E890)
      const fn = d.fields.find(x => x.key === 'name').addr(i);
      out.set([0xFF, 0xFF, 0xFF, 0xFF, 0], a);
      out.fill(0, fn, fn + 16);
      return out;
    }
    const hz = mhz(v, 'The frequency');
    if (!(76_000_000 <= hz && hz <= 108_000_000) || hz % 50_000) fail('An FM radio frequency is from 76 to 108 MHz, on a 50 kHz step, such as 101.1.');
    put32(out, a, hz); out[a + 4] = 0;
    return out;
  }
  if (list_locked(img, sec, i, key)) fail('The radio keeps other data in this slot, so the editor leaves it alone.');
  if (['dstar', 'node', 'dtmf', 'echo'].includes(f.cs)) v = v.toUpperCase();
  v = rstrip(v);
  if (cpLen(v) > f.max) fail(`${f.label} is up to ${f.max} characters.`);
  const bad = badChars(v, f.cs);
  if (bad.length) fail(`${f.label} can use ${CS_TEXT[f.cs]}, not ${pyRepr(bad.join(''))}.`);
  out.set(ljust(utf8(v), f.size), a);
  if (sec === 'fm' && key === 'name' && u32(img, d.fields[0].addr(i)) === 0xFFFFFFFF && v) fail('Give the memory a frequency first.');
  return out;
}

export function list_areas() {
  const out = [];
  for (const d of Object.values(LISTS)) {
    for (let i = 0; i < d.count; i++) {
      for (const f of d.fields) { const a = f.addr(i); out.push([a, a + (f.kind === 'fm' ? 5 : f.size), false]); }
    }
    if (d.pick) out.push([d.pick[0], d.pick[0] + 1, false]);
  }
  return out;
}

// ---------------------------------------------------------------- menu settings (editor/menu.json)

export const MENU = MENU_JSON;
export const MENU_BY_ID = new Map(MENU.map(m => [m.id, m]));
export const VFO_BANDS = [[136, 174], [216, 260], [410, 470]];   // the K model's factory limits, whole MHz
export const TRIM = range(0, 41).map(n => `${plus(-1000 + 50 * n)} Hz`.replace('+0 Hz', '0 Hz'));   // 996: stored n + 1; 0 (Auto up to V2.07) = 0 Hz
export const AGC = ['Off', 'Low', 'Normal', 'High'];               // 650 Voice AGC (src/arm/menu.c agc_get)
export const DMRRX = ['TG Filter', 'TS Filter', 'TG+TS Filter', 'Monitor'];   // 651 DMR RX (src/arm/menu.c dmrmon_get)
export const DMRRX_BITS = [0x80000000, 0x00800000, 0x80800000, 0];        // bit 31 TG filter, bit 23 TS filter (0: Monitor)
export const OVCM = ['Off', 'On'];                                          // 652 DMR OVCM (src/arm/menu.c ovcm_get): bit 22
export const YSFTX = ['DN', 'VW'];                                          // 653 YSF TX (src/arm/menu.c ysftx_get): bit 21
export const YSFPOS = ['Off', 'On'];                                        // 654 YSF/M17 Position (src/arm/menu.c pos_get): 0x1780 bit 5
export const PGRATE = ['512', '1200', '2400'];                              // 660 Pager TX Rate (src/arm/menu.c pgrate_get)
export const PGRATE_F = [1, 0, 2];                                          // 0x10F8 bits 28-29 per option (0: an erased word, 1200)
export const PGCALL = ['Off', 'On'];                                        // 661 Pager TX Call: 0x10F8 bit 30 = Off
export const PGRX = ['Off', 'On', 'Named', 'Monitor'];                      // 662 Pager RX: 0x1780 bits 0-1 stored 1, 0, 2; Monitor bit 4
export const PGRX_F = [1, 0, 2, 16];                                       // stored 3 was Skyper (up to V2.07): On
export const PGCLOCK = ['Off', 'On'];                                       // 663 Pager Clock: 0x1780 bit 2
export const RUBRIC = ['Off', ...range(1, 96).map(String)];                 // 670-679 Rubric 1-10: 0x1788 r[10], 0xD7, XOR ^ 0x5A
export const RUBRIC_IDS = range(670, 680).map(String);
export const PGRX_IDS = ['662', '663', ...RUBRIC_IDS];
export function _rubrics(img) {
  const r = Array.from(img.subarray(0x1788, 0x1792));
  const x = r.reduce((a, v) => a ^ v, 0x5A);
  if (img[0x1792] !== 0xD7 || img[0x1793] !== x) return Array(10).fill(0);
  return r.map(v => v <= 95 ? v : 0);
}
export const HOTSPOT = ['Off', 'Terminal', 'Hotspot'];
export const HS_BITS = [0x00, 0x40, 0xC0];                      // 0x80 (DMR Simplex up to V2.10) reads as Off
const opts = m => new Map(m.options.map(([k, t]) => [k, t]));        // dict(m['options']): the last one wins

export function _pair(img, a) { return pair(img, a); }
export function _put_pair(out, a, v) { put32(out, a, v >>> 0); put32(out, a + 4, ~v >>> 0); }
export function _trim(img) {
  const sel = img[0x10EC], nsel = img[0x10ED], learned = i16(img, 0x10EE);
  if ((sel ^ nsel) !== 0xFF || (sel & 63) >= 42) return [0, 0x7FFF];
  return [sel, learned];
}

/** the value the form shows: int, list of ints (flags), str or [lo, hi] */
export function menu_value(img, m) {
  const t = m.type, a = m.addr ?? null;
  if (t === 'choice') {
    const v = img[a] & m.mask;
    return opts(m).has(v) || !hasOwn(m, 'fallback') ? v : m.fallback;
  }
  if (t === 'flags') return m.options.filter(([b]) => img[a] >> b & 1).map(([b]) => b);
  if (t === 'number') {
    const v = (m.size === 1 ? img[a] : u16(img, a)) + m.off;
    return v > m.max && hasOwn(m, 'fallback') ? m.fallback : v;
  }
  if (t === 'text') return text(img.subarray(a, a + m.size));
  if (t === 'aprscall') return text(img.subarray(0x1200, 0x1206)) + text(img.subarray(0x1206, 0x1209));
  if (t === 'vfo') return [Math.floor(u32(img, a) / 1_000_000), Math.floor(u32(img, a + 4) / 1_000_000) - 1];
  const ric = pair(img, 0x10E4) || 0, ids = pair(img, 0x10F0), nx = pair(img, 0x10F8) || 0;
  const [sel] = _trim(img);
  if (PGRX_IDS.includes(m.id)) {
    const w = pair(img, 0x1780) || 0;
    if (RUBRIC_IDS.includes(m.id)) return _rubrics(img)[Number(m.id) - 670];
    return { 662: w & 16 ? 3 : [1, 0, 2, 1][w & 3], 663: w >>> 2 & 1 }[m.id];
  }
  const v = {
    650: ric >>> 28 & 1 ? 0 : ({ 1: 1, 2: 3 })[ric >>> 29 & 3] ?? 2,
    651: DMRRX_BITS.indexOf((ric & 0x80800000) >>> 0),
    652: ric >>> 22 & 1,
    653: ric >>> 21 & 1,
    654: (pair(img, 0x1780) || 0) >>> 5 & 1,
    660: ({ 1: 0, 2: 2 })[nx >>> 28 & 3] ?? 1,
    661: nx >>> 30 & 1 ? 0 : 1,
    992: (ric >>> 24 & 15) ^ 1,
    993: ids && 1 <= ids && ids <= 16777215 ? String(ids) : '',
    994: nx & 0xFFFF ? String(nx & 0xFFFF) : '',
    995: ric & 0x1FFFFF ? String(ric & 0x1FFFFF) : '',
    996: (sel & 63 || 21) - 1, 997: HS_BITS.indexOf(sel & 0x40 ? sel & 0xC0 : 0),
    998: nx >>> 16 & 0x8000 ? hex(nx >>> 16 & 0xFFF, 3) : 'Auto',
  };
  if (!hasOwn(v, m.id)) keyError(m.id);
  return v[m.id];
}

/** what the radio shows for it */
export function menu_text(img, m) {
  const v = menu_value(img, m), t = m.type;
  if (t === 'choice' || ['650', '651', '652', '653', '654', '660', '661', '992', '996', '997', ...PGRX_IDS].includes(m.id)) {
    let o;
    if (t === 'choice') o = opts(m);
    else {
      const l = { 650: AGC, 651: DMRRX, 652: OVCM, 653: YSFTX, 654: YSFPOS, 660: PGRATE, 661: PGCALL, 662: PGRX, 663: PGCLOCK, ...Object.fromEntries(RUBRIC_IDS.map(i => [i, RUBRIC])), 992: range(0, 16).map(String), 996: TRIM, 997: HOTSPOT }[m.id];
      o = new Map(l.map((x, i) => [i, x]));
    }
    return o.has(v) ? o.get(v) : `stored ${v}`;
  }
  if (t === 'flags') return m.options.filter(([b]) => v.includes(b)).map(([, x]) => x).join(', ') || 'None';
  if (t === 'number') { const d = m.display || {}; return hasOwn(d, String(v)) ? d[String(v)] : String(v); }
  if (t === 'vfo') return `${v[0]} - ${v[1]} MHz`;
  return v || (t === 'od74' ? 'Not set' : '');
}

export function menu_ranges(m) {
  const t = m.type, a = m.addr ?? null;
  if (t === 'aprscall') return [[0x1200, 0x1209]];
  if (t === 'od74') return m.id === '996' || m.id === '997' ? [[0x10EC, 0x10EE]] : [[a, a + 8]];
  return [[a, a + m.size]];
}

/** a copy with the menu setting sid set from the form's value */
export function set_menu(img, sid, value) {
  const m = MENU_BY_ID.get(pyStr(sid));
  if (!m) fail('Unknown setting.');
  const out = copy(img), t = m.type, a = m.addr ?? null, what = `${m.menu} ${m.label}`;
  if (t === 'choice') {
    const v = number(value, what, 0, 255);
    if (!opts(m).has(v)) fail(`${what}: not one of its choices.`);
    out[a] = out[a] & ~m.mask & 0xFF | v;
  } else if (t === 'flags') {
    const bits = new Set(pyIter(truthy(value) ? value : []).map(b => number(b, what, 0, 7)));
    const known = new Set(m.options.map(([b]) => b));
    if ([...bits].some(b => !known.has(b))) fail(`${what}: not one of its choices.`);
    const mask = m.options.reduce((s, [b]) => s + (1 << b), 0);
    out[a] = out[a] & ~mask & 0xFF | [...bits].reduce((s, b) => s + (1 << b), 0);
  } else if (t === 'number') {
    const v = number(value, what, m.min, m.max);
    if ((v - m.min) % m.step) fail(`${what} goes in steps of ${m.step}.`);
    const raw = v - m.off;
    if (raw < 0 || raw >= 256 ** m.size) throw new RangeError('int too big to convert');   // OverflowError
    if (m.size === 1) out[a] = raw; else put16(out, a, raw);
  } else if (t === 'text' || t === 'aprscall') {
    let v = rstrip(pyStr(or(value, '')));
    const cs = CS[m.cs] ?? '';
    if (t === 'aprscall' || cs.toUpperCase() === cs) v = v.toUpperCase();
    if (cpLen(v) > m.max) fail(`${what} is up to ${m.max} characters.`);
    if (!hasOwn(CS, m.cs)) keyError(m.cs);
    const bad = badChars(v, m.cs);
    if (bad.length) fail(`${what} can use ${CS_TEXT[m.cs]}, not ${pyRepr(bad.join(''))}.`);
    if (t === 'aprscall') {                            // as the radio's setter: callsign + "-SSID" text
      const k = v.indexOf('-');
      const call = k < 0 ? v : v.slice(0, k), dash = k < 0 ? '' : '-', ssid = k < 0 ? '' : v.slice(k + 1);
      if (!/^[A-Z0-9]{1,6}$/.test(call) || (dash && !/^[0-9]{1,2}$/.test(ssid)) || (dash && Number(ssid) > 15))
        fail('APRS My Callsign is a callsign of up to 6 characters, with -1 to -15 if you use an SSID.');
      out.set(ljust(utf8(call), 6), 0x1200);
      out.set(ssid && Number(ssid) ? ljust(utf8(dash + ssid), 3) : new Uint8Array(3), 0x1206);
    } else {
      if (m.id === '598' && !v) v = 'TEMP';             // as on the radio (digi.c dgtalias_set)
      out.set(ljust(utf8(v), m.size), a);
    }
  } else if (t === 'vfo') {
    const got = [];
    for (const x of pyIter(value)) {
      got.push(number(x, what, 1, 999));
      if (got.length > 2) fail('too many values to unpack (expected 2)');
    }
    if (got.length < 2) fail(`not enough values to unpack (expected 2, got ${got.length})`);
    const [lo, hi] = got;
    const band = VFO_BANDS[parseInt(m.id.at(-1), 36) - 10];
    if (!(band[0] <= lo && lo <= hi && hi < band[1])) fail(`${m.label}: from ${band[0]} to ${band[1] - 1} MHz, lower first.`);
    put32(out, a, lo * 1_000_000); put32(out, a + 4, (hi + 1) * 1_000_000);
  } else {                                             // 0xD74, as src/arm/menu.c and trim.c do it
    const id = m.id;
    const ric = pair(img, 0x10E4) || 0, nx = pair(img, 0x10F8) || 0;
    const filled = x => strip(pyStr(x)) !== '';
    if (id === '992') {
      _put_pair(out, 0x10E4, ric & 0xF0FFFFFF | (number(value, what, 0, 15) ^ 1) << 24);
    } else if (id === '650') {
      const v = number(value, what, 0, 3);             // Off, Low, Normal, High: bit 28 off, bits 29-30 level
      _put_pair(out, 0x10E4, ric & ~0x70000000 | (v === 0 ? 1 << 28 : ({ 1: 1, 2: 0, 3: 2 })[v] << 29));
    } else if (id === '651') {
      const v = number(value, what, 0, 3);             // TG / TS / TG+TS Filter, Monitor: bits 31, 23
      _put_pair(out, 0x10E4, ric & ~0x80800000 | DMRRX_BITS[v]);
    } else if (id === '652') {
      const v = number(value, what, 0, 1);             // Off, On: bit 22
      _put_pair(out, 0x10E4, ric & ~0x00400000 | v << 22);
    } else if (id === '653') {
      const v = number(value, what, 0, 1);             // DN, VW: bit 21
      _put_pair(out, 0x10E4, ric & ~0x00200000 | v << 21);
    } else if (id === '654') {
      const v = number(value, what, 0, 1);             // Off, On: 0x1780 bit 5
      _put_pair(out, 0x1780, (pair(img, 0x1780) || 0) & ~0x20 | v << 5);
    } else if (RUBRIC_IDS.includes(id)) {
      const r = _rubrics(img);
      r[Number(id) - 670] = number(value, what, 0, 95);
      out.set([...r, 0xD7, r.reduce((a, v) => a ^ v, 0x5A)], 0x1788);
    } else if (PGRX_IDS.includes(id)) {
      let w = pair(img, 0x1780) || 0;
      if (id === '662') w = w & ~19 | PGRX_F[number(value, what, 0, 3)];
      else w = w & ~4 | number(value, what, 0, 1) << 2;
      _put_pair(out, 0x1780, w);
    } else if (id === '660') {
      const v = number(value, what, 0, 2);             // 512, 1200, 2400: 0x10F8 bits 28-29
      _put_pair(out, 0x10F8, nx & ~0x30000000 | PGRATE_F[v] << 28);
    } else if (id === '661') {
      const v = number(value, what, 0, 1);             // Off, On: 0x10F8 bit 30 = Off
      _put_pair(out, 0x10F8, nx & ~0x40000000 | (1 - v) << 30);
    } else if (id === '995') {
      const v = filled(value) ? number(value, what, 1, 2097151) : 0;
      _put_pair(out, 0x10E4, ric & 0xFFE00000 | v);
    } else if (id === '993') {
      if (filled(value)) _put_pair(out, 0x10F0, number(value, what, 1, 16777215));
      else out.fill(0xFF, 0x10F0, 0x10F8);
    } else if (id === '994') {
      const v = filled(value) ? number(value, what, 1, 65535) : 0;
      _put_pair(out, 0x10F8, nx & 0xFFFF0000 | v);
    } else if (id === '998') {
      const v = strip(pyStr(or(value, ''))).toUpperCase();
      let w;
      if (v === '' || v === 'AUTO') w = !(nx >>> 16 & 0x8000) ? nx >>> 16 & 0xFFF : 0;
      else if (/^[0-9A-F]{1,3}$/.test(v)) w = 0x8000 | parseInt(v, 16);
      else fail('P25 NAC is Auto or 1 to 3 hex digits, 000 to FFF.');
      _put_pair(out, 0x10F8, nx & 0x7000FFFF | w << 16);   // bits 28-30: 660 / 661
    } else {
      let [sel, learned] = _trim(img);
      if (id === '996') sel = sel & 0xC0 | number(value, what, 0, 40) + 1;
      else sel = sel & 0x3F | HS_BITS[number(value, what, 0, 2)];
      out[0x10EC] = sel; out[0x10ED] = sel ^ 0xFF; put16(out, 0x10EE, learned & 0xFFFF);
    }
  }
  return out;
}

export function menu(img) { return MENU.map(m => ({ id: m.id, value: menu_value(img, m), text: menu_text(img, m) })); }

export function menu_areas() {
  return [...MENU.flatMap(m => menu_ranges(m).map(([a, b]) => [a, b, false])), [0x10EE, 0x10F0, false]];
}

// ---------------------------------------------------------------- D-STAR repeater list and callsign list
// Both are doubly linked lists in display order. The radio rebuilds them at power-on and
// shows an empty repeater list, or ERASES the whole callsign list, if a link is out of range or the chain loops; check()
// runs before every write. Edits keep entries in their slots, as the radio's own add / delete / move do.

export const RPT = 0x2A000, RPT_N = 1500, RPT_HT = 0x493F0;
export const CSL = 0x25000, CSL_N = 300, CSL_HT = 0x493F4;
export const RPT_NAMES = { continent: [0x4A000, 6], country: [0x4A100, 150], area: [0x4AB00, 300] };
export const RPT_FREE = Uint8Array.from([...new Array(0x30).fill(0), ...new Array(8).fill(0xFF), ...new Array(8).fill(0), 0xFB,
  ...new Array(9).fill(0xFF), 0x00, 0xF0, ...new Array(4).fill(0xFF)]);
export const CSL_FREE = Uint8Array.from([...new Array(0x3B).fill(0), ...new Array(5).fill(0xFF)]);

export function rpt_addr(i) { return RPT + Math.floor(i / 3) * 0x100 + i % 3 * 0x50; }
export function csl_addr(i) { return CSL + 0x40 * i; }

export const KINDS = {
  rpt: [rpt_addr, RPT_N, 0x50, RPT_HT, r => !(r[0x4B] & 0x10), RPT_FREE],
  csl: [csl_addr, CSL_N, 0x40, CSL_HT, r => r[0x3B] === 0, CSL_FREE],
};
const kindOf = kind => inDict(KINDS, kind) ? KINDS[kind] : keyError(kind);

/** the entries in display order; throws CodeplugError if the radio would reject the list */
export function chain(img, kind) {
  const [addr, n, size, ht, used] = kindOf(kind);
  const head = u16(img, ht), tail = u16(img, ht + 2);
  const want = new Set();
  for (let i = 0; i < n; i++) if (used(img.subarray(addr(i), addr(i) + size))) want.add(i);
  const order = [], seen = new Set();
  const what = kind === 'rpt' ? 'repeater list' : 'callsign list';
  let i = head, prev = 0xFFFF;
  while (i !== 0xFFFF) {
    if (i >= n || order.length >= n || seen.has(i)) fail(`The ${what} links are broken at entry ${i}.`);
    const a = addr(i);
    const p = u16(img, a + size - 4), nx = u16(img, a + size - 2);
    if (p !== prev || !want.has(i)) fail(`The ${what} links are broken at entry ${i}.`);
    order.push(i); seen.add(i);
    prev = i; i = nx;
  }
  if (seen.size !== want.size || [...want].some(x => !seen.has(x)) || (order.length && tail !== order.at(-1)) ||
      (!order.length && tail !== 0xFFFF)) fail(`The ${what} has entries that are not linked in.`);
  return order;
}

export function check(img) {
  for (const k of Object.keys(KINDS)) chain(img, k);
  const calls = chain(img, 'csl').map(i => text(img.subarray(csl_addr(i) + 0x10, csl_addr(i) + 0x18)));
  if (new Set(calls).size !== calls.length) fail('Two callsign list entries have the same callsign; the radio does not allow that.');
}

export function _relink(out, kind, order) {
  const [addr, , size, ht] = kindOf(kind);
  order.forEach((i, k) => {
    const a = addr(i) + size - 4;
    put16(out, a, k ? order[k - 1] : 0xFFFF);
    put16(out, a + 2, k + 1 < order.length ? order[k + 1] : 0xFFFF);
  });
  if (order.length) { put16(out, ht, order[0]); put16(out, ht + 2, order.at(-1)); }
  else out.fill(0xFF, ht, ht + 4);
}

export function _latlon(deg, mins, frac, neg, pos_c, neg_c) {
  return `${deg} ${String(mins).padStart(2, '0')}.${String(frac).padStart(4, '0')} ${truthy(neg) ? neg_c : pos_c}`;
}

export function repeater(img, i) {
  const a = rpt_addr(i), r = img.subarray(a, a + 0x50);
  const acc = r[0x41], pos = acc === 1 || acc === 2;
  return {
    i, name: text(r.subarray(0, 16)), sub: text(r.subarray(16, 32)), call: text(r.subarray(32, 40)), gw: text(r.subarray(40, 48)),
    freq: u32(r, 0x30), offset: u32(r, 0x34), duplex: r[0x43] < 3 ? r[0x43] : 0,
    acc: acc < 3 ? acc : 0,
    lat: pos ? _latlon(r[0x38], r[0x39], u16(r, 0x3A), r[0x40] & 4, 'N', 'S') : '',
    lon: pos ? _latlon(r[0x3C], r[0x3D], u16(r, 0x3E), r[0x40] & 8, 'E', 'W') : '',
    utc: r[0x42] <= 0x70 ? r[0x42] - 0x38 : 0, continent: r[0x46], country: r[0x47],
    area: u16(r, 0x48), skip: !!(r[0x4B] & 1),
  };
}

export function callsign(img, i) {
  const a = csl_addr(i);
  return { i, name: text(img.subarray(a, a + 16)), call: text(img.subarray(a + 16, a + 24)), comment: text(img.subarray(a + 24, a + 56)) };
}

export function rpt_names(img) {
  const out = {};
  for (const [k, [a, n]] of Object.entries(RPT_NAMES)) out[k] = range(0, n).map(j => text(img.subarray(a + 16 * j, a + 16 * j + 16)));
  return out;
}

export function dstar_lists(img) {
  let r, rerr = '', c, cerr = '';
  try { r = chain(img, 'rpt').map(i => repeater(img, i)); } catch (e) { if (!(e instanceof CodeplugError)) throw e; r = []; rerr = e.message; }
  try { c = chain(img, 'csl').map(i => callsign(img, i)); } catch (e) { if (!(e instanceof CodeplugError)) throw e; c = []; cerr = e.message; }
  return { repeaters: r, rpt_error: rerr, rpt_names: rpt_names(img), callsigns: c, csl_error: cerr };
}

export function _str(v, what, n, cs, upper = false, need = false) {
  v = rstrip(pyStr(or(v, '')));
  if (upper) v = v.toUpperCase();
  if (cpLen(v) > n) fail(`${what} is up to ${n} characters.`);
  const bad = badChars(v, cs);
  if (bad.length) fail(`${what} can use ${CS_TEXT[cs]}, not ${pyRepr(bad.join(''))}.`);
  if (need && !strip(v)) fail(`Give the ${what.toLowerCase()}.`);
  return v;
}

/** '40 26.7670 N' (degrees, minutes with 4 decimals, hemisphere) or decimal degrees '-40.4461' */
export function _pos(v, what, top) {
  v = strip(pyStr(or(v, ''))).toUpperCase();
  let deg, mins, frac, neg;
  let m = new RegExp(`^(\\p{Nd}{1,3})${WSC}+(\\p{Nd}{1,2})(?:\\.(\\p{Nd}{1,4}))?${WSC}*([NSEW])$`, 'u').exec(v);
  if (m) {
    deg = Number(pyInt(m[1])); mins = Number(pyInt(m[2])); frac = Number(pyInt((m[3] || '').padEnd(4, '0')));
    neg = m[4] === 'S' || m[4] === 'W';
  } else {
    m = /^(-?)(\p{Nd}{1,3}(?:\.\p{Nd}+)?)$/u.exec(v);
    if (!m) fail(`${what}: write it as degrees and minutes with N/S/E/W, such as 40 26.7670 N, or as decimal degrees.`);
    const x = pyFloat(m[2]);
    neg = !!m[1];
    deg = Math.trunc(x); mins = Math.trunc((x - Math.trunc(x)) * 60);
    frac = pyRound(((x - Math.trunc(x)) * 60 - mins) * 10000);
    if (frac === 10000) { mins += 1; frac = 0; }
    if (mins === 60) { deg += 1; mins = 0; }
  }
  if (deg > top || mins > 59 || (deg === top && (mins || frac))) fail(`${what} is out of range.`);
  return [deg, mins, frac, neg];
}

/** a copy with repeater entry i set from the form s (i null: a new entry at the end of the list) */
export function set_repeater(img, i, s) {
  const out = copy(img);
  let order = chain(img, 'rpt'), isNew;
  if (i === null || i === undefined) {
    const used = new Set(order), free = range(0, RPT_N).filter(j => !used.has(j));
    if (!free.length) fail('The repeater list is full (1500).');
    i = free[0]; isNew = true;
  } else {
    i = number(i, 'Entry', 0, RPT_N - 1);
    if (!order.includes(i)) fail('That repeater is not in the list.');
    isNew = false;
  }
  const a = rpt_addr(i);
  const r = isNew ? Uint8Array.from(RPT_FREE) : img.slice(a, a + 0x50);
  const old = isNew ? {} : repeater(img, i);
  const names = rpt_names(img);
  const same = k => !isNew && strip(pyStr(get(s, k, ''))) === strip(pyStr(hasOwn(old, k) ? old[k] : ''));   // keep its bytes
  if (!same('name')) r.set(ljust(latin1(_str(get(s, 'name'), 'Name', 16, 'latin')), 16), 0);
  if (!same('sub')) r.set(ljust(latin1(_str(get(s, 'sub'), 'Sub name', 16, 'latin')), 16), 16);
  if (!same('call')) r.set(utf8(_str(get(s, 'call'), 'Repeater callsign', 8, 'dstar', true, true).padEnd(8)), 32);
  if (!same('gw')) r.set(utf8(_str(get(s, 'gw'), 'Gateway', 8, 'dstar', true).padEnd(8)), 40);
  const freq = mhz(get(s, 'freq'), 'The frequency');
  const duplex = number(get(s, 'duplex', 0), 'Duplex', 0, 2);
  const offs = duplex ? mhz(or(get(s, 'offset'), 0), 'The offset') : 0;
  if (isNew || freq !== old.freq || duplex !== old.duplex || offs !== (old.duplex ? old.offset : 0)) {
    if (!(100_000 <= freq && freq < 1_300_000_000)) fail('The frequency must be from 0.1 to 1300 MHz.');
    if (duplex && !(0 < offs && offs < 1_000_000_000)) fail('Give the offset in MHz.');
    put32(r, 0x30, freq); put32(r, 0x34, offs);
    r[0x43] = duplex;
  }
  const acc = number(get(s, 'acc', 0), 'Position accuracy', 0, 2);
  if (same('acc') && same('lat') && same('lon')) {
    // unchanged
  } else if (acc) {
    r[0x41] = acc;
    const la = _pos(get(s, 'lat'), 'Latitude', 90), lo = _pos(get(s, 'lon'), 'Longitude', 180);
    r[0x38] = la[0]; r[0x39] = la[1]; put16(r, 0x3A, la[2]); r[0x3C] = lo[0]; r[0x3D] = lo[1]; put16(r, 0x3E, lo[2]);
    r[0x40] = 0xF3 | (la[3] ? 4 : 0) | (lo[3] ? 8 : 0);
  } else {
    r[0x41] = 0;
    r.set([0xFF, 0, 0, 0, 0, 0, 0, 0], 0x38);
    r[0x40] &= 0xF3;
  }
  if (!same('utc')) r[0x42] = 0x38 + number(get(s, 'utc', 0), 'UTC offset', -56, 56);
  for (const [k, top] of [['continent', 6], ['country', 150], ['area', 300]]) {
    if (same(k)) continue;
    const K = k[0].toUpperCase() + k.slice(1);
    const v = number(get(s, k), K, 0, top - 1);
    if (!names[k][v]) fail(`${K} ${v} has no name in the repeater groups. Choose a named one.`);
    if (k === 'area') put16(r, 0x48, v);
    else r[k === 'continent' ? 0x46 : 0x47] = v;
  }
  if (isNew) r[0x4B] = 0xEE;
  r[0x4B] = r[0x4B] & ~0x11 & 0xFF | (truthy(get(s, 'skip')) ? 1 : 0);
  if (isNew) { r[0x44] = 0xFF; r[0x45] = 0xFF; r[0x4A] = 0; }
  out.set(r, a);
  if (isNew) {
    order = [...order, i];
    _relink(out, 'rpt', order);
  }
  return out;
}

export function set_callsign(img, i, s) {
  const out = copy(img);
  const order = chain(img, 'csl');
  let isNew;
  if (i === null || i === undefined) {
    const used = new Set(order), free = range(0, CSL_N).filter(j => !used.has(j));
    if (!free.length) fail('The callsign list is full (300).');
    i = free[0]; isNew = true;
  } else {
    i = number(i, 'Entry', 0, CSL_N - 1);
    if (!order.includes(i)) fail('That callsign is not in the list.');
    isNew = false;
  }
  const a = csl_addr(i);
  const r = isNew ? Uint8Array.from(CSL_FREE) : img.slice(a, a + 0x40);
  const call = _str(get(s, 'call'), 'Callsign', 8, 'dstar', true, true);
  if (order.some(j => j !== i && callsign(img, j).call === rstrip(call))) fail(`${call} is already in the callsign list.`);
  const old = isNew ? {} : callsign(img, i);
  for (const [k, o, n, what] of [['name', 0, 16, 'Name'], ['comment', 24, 32, 'Comment']]) {
    if (isNew || rstrip(pyStr(get(s, k, ''))) !== old[k]) r.set(ljust(latin1(_str(get(s, k), what, n, 'latin')), n), o);
  }
  if (isNew || rstrip(call) !== old.call) r.set(utf8(call.padEnd(8)), 16);
  if (isNew) { r.set([0xFF, 0xFF, 0xFF], 0x38); r[0x3B] = 0; }
  out.set(r, a);
  if (isNew) _relink(out, 'csl', [...order, i]);
  return out;
}

export function list_delete(img, kind, i) {
  const [addr, n, size, , , free] = kindOf(kind);
  const order = chain(img, kind);
  i = number(i, 'Entry', 0, n - 1);
  if (!order.includes(i)) fail('That entry is not in the list.');
  const out = copy(img);
  out.set(free.subarray(0, size), addr(i));
  _relink(out, kind, order.filter(j => j !== i));
  return out;
}

/** move entry i up (-1) or down (+1) in the display order */
export function list_move(img, kind, i, step) {
  const order = chain(img, kind);
  i = number(i, 'Entry', 0, kindOf(kind)[1] - 1);
  if (!order.includes(i)) fail('That entry is not in the list.');
  const k = order.indexOf(i);
  const j = k + (step > 0 ? 1 : -1);
  if (!(0 <= j && j < order.length)) return img;
  [order[k], order[j]] = [order[j], order[k]];
  const out = copy(img);
  _relink(out, kind, order);
  return out;
}

export function set_rpt_name(img, kind, j, name) {
  if (!inDict(RPT_NAMES, kind)) keyError(kind);
  const [a, n] = RPT_NAMES[kind];
  j = number(j, 'Entry', 0, n - 1);
  const v = _str(name, 'Name', 16, 'latin');
  if (!v && dstar_lists(img).repeaters.some(r => r[kind] === j)) fail('Repeaters use this name, so it cannot be empty.');
  const out = copy(img);
  out.set(ljust(latin1(v), 16), a + 16 * j);
  return out;
}

// ---------------------------------------------------------------- what may be written

// [start, end, strict]. Strict blocks hold only codeplug data: the radio must still hold exactly what was read.
// Other blocks also hold values the radio changes by itself (current frequency, menu position ...): only the bytes
// that were edited are written, and only if the radio still holds their old value.
export const CHANNEL_AREAS = [[NAMES, NAMES + 16 * 1101, true], [RECORDS, RECORDS + Math.floor((ALL + 5) / 6) * 256, true],
  [CALL_NAMES, CALL_NAMES + 16 * 6, false]];
export const FLAG_AREA = [FLAGS, FLAGS + 4 * ALL, true];
export const AREAS = [...CHANNEL_AREAS, [GROUP_NAMES, GROUP_NAMES + 16 * GROUPS, false], ...list_areas(), ...menu_areas(),
  [CSL, CSL + 0x40 * CSL_N, true], [RPT, RPT_HT, true], [0x4A000, 0x4A060, false], [0x4A100, 0x4AA60, false],
  [0x4AB00, 0x4BDC0, false], FLAG_AREA, [RPT_HT, RPT_HT + 8, true]];      // flags, then the list heads, last

const areaIndex = addr => AREAS.findIndex(x => x[0] <= addr && addr < x[1]);
export function area(addr) { const k = areaIndex(addr); return k < 0 ? null : AREAS[k]; }

/** the 256-byte block holds only data the editor owns */
export function strict(block) { return [area(block), area(block + 255)].every(a => a && a[2]); }

/** 256-byte blocks to write, in a safe order: names, records and settings first, the in-use flags last */
export function blocks(a, b) {
  const diff = [];
  for (let i = 0; i < IMAGE_SIZE; i += 256) if (!sameBytes(a, b, i, i, 256)) diff.push(i);
  for (const i of diff) {
    for (let j = 0; j < 256; j++) {
      if (a[i + j] !== b[i + j] && !area(i + j)) fail(`This codeplug has changes at 0x${hex(i, 5)}, which the editor does not write.`);
    }
  }
  if (!sameBytes(a, b, CSL, CSL, 0x40 * CSL_N) || !sameBytes(a, b, RPT, RPT, RPT_HT - RPT + 8)) check(b);   // never write lists the radio would empty or erase
  const key = new Map(diff.map(i => {
    let j = 0;
    while (a[i + j] === b[i + j]) j++;
    let last = false;
    for (let x = RPT_HT; x < RPT_HT + 8; x++) if (i <= x && x < i + 256 && a[x] !== b[x]) last = true;
    return [i, [last ? 1 : 0, areaIndex(i + j), i]];
  }));
  return diff.sort((x, y) => { const p = key.get(x), q = key.get(y); return p[0] - q[0] || p[1] - q[1] || p[2] - q[2]; });
}

/** what to write into one block: new, if the radio (cur) still holds base where it matters; null = conflict */
export function merge(block, base, nw, cur) {
  if (strict(block)) return sameBytes(cur, base) ? nw : null;
  const out = Uint8Array.from(cur);
  for (let j = 0; j < 256; j++) {
    if (base[j] !== nw[j]) {
      if (cur[j] !== base[j]) return null;
      out[j] = nw[j];
    }
  }
  return out;
}
