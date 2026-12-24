// Replays what editor/codeplug.py did (recorded by gen_fixtures.py) through the JavaScript port, and requires the same
// results: values, codeplug bytes and error messages. The Python editor's server is gone; editor.js has its own tests.
//
//   .venv/bin/python editor/web/test/gen_fixtures.py "$TMPDIR/editorjs/fixtures.json"
//   EDITORJS_FIXTURES="$TMPDIR/editorjs/fixtures.json" node --test editor/web/test/
//
// Fixtures made from local backups (backups/editor) hold personal data: failures then name only the call, not values.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { existsSync, readFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import * as cp from '../codeplug.js';

const PATH = process.env.EDITORJS_FIXTURES || join(tmpdir(), 'editorjs', 'fixtures.json');
const have = existsSync(PATH);
const fx = have ? JSON.parse(readFileSync(PATH, 'utf8')) : null;
const secret = fx && fx.private;

const sha = x => createHash('sha256').update(typeof x === 'string' ? Buffer.from(x, 'utf8') : x).digest('hex');
const b64 = s => new Uint8Array(Buffer.from(s, 'base64'));

function floatRepr(x) {                       // Python's repr(float), for json.dumps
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

/** gen_fixtures.py's enc() */
function enc(v) {
  if (v instanceof Uint8Array) return v.length <= 1024 ? { $b: Buffer.from(v).toString('base64') } : { $sha: sha(v) };
  if (Array.isArray(v)) return v.map(enc);
  if (typeof v === 'function') return '<function>';
  if (v === undefined) return null;
  if (v instanceof Map) return Object.fromEntries([...v].map(([k, x]) => [String(k), enc(x)]));
  if (v && typeof v === 'object') return Object.fromEntries(Object.entries(v).map(([k, x]) => [k, enc(x)]));
  return v;
}

/** json.dumps(enc(v), sort_keys=True, separators=(',', ':'), ensure_ascii=True) */
function canon(v) {
  const str = s => {
    let o = '"';
    for (let i = 0; i < s.length; i++) {
      const c = s.charCodeAt(i), ch = s[i];
      const short = { '"': '\\"', '\\': '\\\\', '\n': '\\n', '\r': '\\r', '\t': '\\t', '\b': '\\b', '\f': '\\f' }[ch];
      o += short ?? (c < 0x20 || c > 0x7E ? '\\u' + c.toString(16).padStart(4, '0') : ch);
    }
    return o + '"';
  };
  const go = x => {
    if (x === null) return 'null';
    if (x === true) return 'true';
    if (x === false) return 'false';
    if (typeof x === 'number') return Number.isInteger(x) ? String(x) : floatRepr(x);
    if (typeof x === 'string') return str(x);
    if (Array.isArray(x)) return '[' + x.map(go).join(',') + ']';
    return '{' + Object.keys(x).sort().map(k => str(k) + ':' + go(x[k])).join(',') + '}';
  };
  return go(enc(v));
}

const KEYS = new Set(['$img', '$b', '$field', '$menu']);
function resolver(images) {
  const r = a => {
    if (a && typeof a === 'object' && !Array.isArray(a)) {
      const k = Object.keys(a);
      if (k.length === 1 && KEYS.has(k[0])) {
        const v = a[k[0]];
        if (k[0] === '$img') { if (!images[v]) throw new Error(`no codeplug ${v}`); return images[v]; }
        if (k[0] === '$b') return b64(v);
        if (k[0] === '$field') return cp.LISTS[v[0]].fields[v[1]];
        return cp.MENU_BY_ID.get(v);
      }
      return Object.fromEntries(Object.entries(a).map(([kk, x]) => [kk, r(x)]));
    }
    return Array.isArray(a) ? a.map(r) : a;
  };
  return r;
}

const mutating = f => (im, ...a) => { const o = Uint8Array.from(im); f(o, ...a); return o; };
const PSEUDO = {
  _relink: mutating(cp._relink),
  _put_pair: mutating(cp._put_pair),
  const: name => { if (!(name in cp)) throw new Error(`codeplug.js has no ${name}`); return cp[name]; },
  area_scan: addrs => addrs.map(a => cp.area(a)),
  strict_all: () => { const o = []; for (let x = 0; x < cp.IMAGE_SIZE; x += 256) o.push(cp.strict(x)); return o; },
  lists_meta: () => Object.fromEntries(Object.entries(cp.LISTS).map(([sec, d]) => [sec, {
    title: d.title, tab: d.tab, count: d.count, pick: d.pick ?? null,
    rows: Array.from({ length: d.count }, (_, i) => d.row(i)),
    fields: d.fields.map(f => { const { addr, ...rest } = f; return { ...rest, addrs: Array.from({ length: d.count }, (_, i) => addr(i)) }; }),
  }])),
  kinds_meta: () => Object.fromEntries(Object.entries(cp.KINDS).map(([k, v]) => [k, [v[1], v[2], v[3], v[5], Array.from({ length: v[1] }, (_, i) => v[0](i))]])),
  special_group: () => cp.SPECIAL_GROUP,
};

function same(got, rec) {
  const c = canon(got);
  if ('v' in rec) {
    try { assert.deepStrictEqual(JSON.parse(c), rec.v); return true; } catch { return false; }
  }
  return sha(c) === rec.sha;
}

test('fixtures are there', { skip: have ? false : `no fixtures at ${PATH}: run gen_fixtures.py first` }, () => {
  assert.ok(fx.ops.length > 1000);
});

test('every function of codeplug.py exists in codeplug.js', { skip: !have }, () => {
  const missing = fx.functions.filter(f => typeof cp[f] !== 'function');
  assert.deepEqual(missing, []);
  const called = new Set(fx.ops.map(r => r.fn));
  assert.deepEqual(fx.functions.filter(f => !called.has(f)), []);
});

test('codeplug.js gives what codeplug.py gives', { skip: !have }, () => {
  const images = Object.fromEntries(Object.entries(fx.images).map(([k, v]) => [k, b64(v)]));
  const resolve = resolver(images);
  const bad = [];
  const counts = {};
  for (const [k, r] of fx.ops.entries()) {
    if (r.fn === '$alias') { images[r.args[0]] = images[r.args[1]]; continue; }
    counts[r.fn] = (counts[r.fn] || 0) + 1;
    const f = PSEUDO[r.fn] || cp[r.fn];
    let got, err, exc;
    try {
      got = f(...resolve(r.args));
    } catch (e) {
      if (e instanceof cp.CodeplugError) err = e.message; else exc = `${e.name}: ${e.message}`;
    }
    let ok;
    if ('err' in r) ok = err === r.err;
    else if ('exc' in r) ok = exc !== undefined;
    else ok = err === undefined && exc === undefined && same(got, r);
    if (ok && r.save) images[r.save] = got;
    if (!ok) {
      if (r.save && got instanceof Uint8Array) images[r.save] = got;
      bad.push(secret ? `#${k} ${r.fn}` : `#${k} ${r.fn}(${JSON.stringify(r.args).slice(0, 300)}) python: ` +
        `${JSON.stringify(r.err ?? r.exc ?? r.v ?? r.sha).slice(0, 300)} js: ${err ?? exc ?? canon(got).slice(0, 300)}`);
    }
  }
  console.log(`  ${fx.ops.length} calls replayed (${Object.keys(counts).length} functions), ${bad.length} differ`);
  assert.deepEqual(bad.slice(0, 15), []);
});
