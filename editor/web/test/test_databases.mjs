// databases.js: the name files for the radio's card, against tools/dmrdb.py, and copying them to a folder.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { cardFolder, copyToCard, csvRows, fetchTgs, tgsDb, idsDb, TGS_URL } from '../databases.js';

const DMRDB = join(dirname(fileURLToPath(import.meta.url)), '../../../tools/dmrdb.py');
const HEAD = 'RADIO_ID,CALLSIGN,FIRST_NAME,LAST_NAME,CITY,STATE,COUNTRY\n';
const LIST = HEAD + '9990002,n0call,"Ann, ""Annie""",X,Town,,Land\r\n9990001,N0CALLTOOLONG,Jörg-Maximilian,,"Two\nlines",,\n' +
  '0,BAD,,,,,\nabc,BAD,,,,,\n16777216,BAD,,,,,\n9990002,N0CALL,Last one wins,,,,\n\n9990003,N1CALL\n9990004,N2CALL,😀 Bo ,,,,';
const TGS = { 91: 'World-wide', 9: 'Local', 26299: 'Ελλάδα and a very long name', 0: 'no', x: 'no', 5: ' ', 6: 7, 16777216: 'no' };
const python = (args, input) => {
  const d = mkdtempSync(join(tmpdir(), 'dmrdb-'));
  try {
    writeFileSync(join(d, 'in'), input);
    execFileSync('python3', [DMRDB, ...args, join(d, 'in'), '--out', join(d, 'out')], { stdio: 'pipe' });
    return new Uint8Array(readFileSync(join(d, 'out')));
  } finally { rmSync(d, { recursive: true }); }
};
const err = m => e => e.name === 'DatabaseError' && e.message.includes(m);

test('USERS.DB as tools/dmrdb.py makes it', () => {
  const d = idsDb(LIST);
  assert.equal(d.count, 4);
  assert.deepEqual(d.bytes, python(['--csv'], LIST));
  assert.equal(new TextDecoder().decode(d.bytes.subarray(16 + 24 + 4, 16 + 48)), 'N0CALL  Last one win');
  assert.deepEqual(idsDb('\uFEFF' + LIST).bytes, d.bytes);
});
test('NXDN.DB as tools/dmrdb.py makes it', () => {
  const list = HEAD + '65535,N0CALL,A\n2,N1CALL,B\n', d = idsDb(list);
  assert.deepEqual([d.name, d.count], ['NXDN.DB', 2]);
  assert.deepEqual(d.bytes, python(['--nxdn', '--csv'], list));
  assert.equal(idsDb(HEAD + '2,N1CALL,B\n65536,N0CALL,A\n').name, 'USERS.DB');
});
test('the real lists, when at hand', { skip: !process.env.USER_CSV }, () => {
  const t = readFileSync(process.env.USER_CSV, 'utf-8');
  const d = idsDb(t);
  assert.ok(d.count > 100000);
  assert.deepEqual(d.bytes, python(['--csv'], t));
  const x = readFileSync(process.env.NXDN_CSV, 'utf-8'), nx = idsDb(x);
  assert.equal(nx.name, 'NXDN.DB'); assert.deepEqual(nx.bytes, python(['--nxdn', '--csv'], x));
  const g = readFileSync(process.env.TG_JSON, 'utf-8');
  assert.deepEqual(tgsDb(JSON.parse(g)).bytes, python(['--tg', '--json'], g));
});
test('TGS.DB as tools/dmrdb.py makes it', () => {
  const d = tgsDb(TGS);
  assert.equal(d.count, 3);
  assert.deepEqual(d.bytes, python(['--tg', '--json'], JSON.stringify(TGS)));
});
test('wrong files are refused', () => {
  assert.throws(() => idsDb('<html>'), err('must begin with'));
  assert.throws(() => idsDb(''), e => e.name === 'DatabaseError');
  assert.throws(() => idsDb(HEAD), err('no IDs'));
  for (const x of [null, [], {}, 'x', { error: { a: 1 } }]) assert.throws(() => tgsDb(x), err('no talkgroups'));
});
test('csvRows', () => assert.deepEqual([...csvRows('a,"b,""c""",\n\n"x\ny",z\r\n,')], [['a', 'b,"c"', ''], ['x\ny', 'z'], ['', '']]));
test('download of the talkgroups', async () => {
  let asked;
  const d = await fetchTgs(async (u, o) => { asked = [u, o.credentials]; return { ok: true, json: async () => TGS }; });
  assert.deepEqual(asked, [TGS_URL, 'omit']); assert.equal(d.count, 3);
  await assert.rejects(fetchTgs(async () => { throw new TypeError('x'); }), err('could not be reached'));
  await assert.rejects(fetchTgs(async () => ({ ok: false, status: 503 })), err('503'));
  await assert.rejects(fetchTgs(async () => ({ ok: true, json: async () => { throw new SyntaxError('x'); } })), err('not a talkgroup list'));
});

const named = n => Object.assign(new Error(n), { name: n });
class Dir {                                                                    // stands in for FileSystemDirectoryHandle
  constructor(name, kids = {}) { this.name = name; this.kids = kids; }
  async getDirectoryHandle(n, { create } = {}) {
    if (!this.kids[n] && create) this.kids[n] = new Dir(n);
    if (!this.kids[n]) throw named('NotFoundError');
    return this.kids[n];
  }
  async getFileHandle(n, { create } = {}) {
    if (!this.kids[n] && !create) throw named('NotFoundError');
    const f = this.kids[n] ??= { data: new Uint8Array() }, bad = this.bad;
    return {
      getFile: async () => new Blob([f.data]),
      createWritable: async () => { let b; return { write: async x => { if (bad === 'full') throw named('QuotaExceededError'); b = x.slice(); if (bad) b[20] ^= 1; }, close: async () => { f.data = b; }, abort: async () => {} }; },
    };
  }
}
test('copy to the card', async () => {
  const files = { 'USERS.DB': idsDb(LIST).bytes, 'TGS.DB': tgsDb(TGS).bytes };
  const other = { data: new Uint8Array([1]) }, radio = new Dir('TH-D74', { SETTINGS: other });
  const card = new Dir('NO NAME', { KENWOOD: new Dir('KENWOOD', { 'TH-D74': radio }) }), steps = [];
  await copyToCard(card, files, (n, w) => steps.push(`${w} ${n}`));
  assert.deepEqual(steps, ['Copying USERS.DB', 'Checking USERS.DB', 'Copying TGS.DB', 'Checking TGS.DB']);
  const dir = radio.kids['0XD74'];
  assert.deepEqual(dir.kids['USERS.DB'].data, files['USERS.DB']); assert.deepEqual(dir.kids['TGS.DB'].data, files['TGS.DB']);
  assert.equal(radio.kids.SETTINGS, other);
  for (const start of [card.kids.KENWOOD, radio, dir]) assert.equal(await cardFolder(start), dir);      // a folder on the way there
  const old = dir.kids['USERS.DB'].data;
  dir.bad = 'full';
  await assert.rejects(copyToCard(card, { 'USERS.DB': new Uint8Array(40) }), e => e.name === 'QuotaExceededError');
  assert.equal(dir.kids['USERS.DB'].data, old);
  dir.bad = 'flip';
  await assert.rejects(copyToCard(card, files), err('not what was written'));
  const wrong = new Dir('Documents');
  await assert.rejects(copyToCard(wrong, files), err('not the radio'));
  assert.deepEqual(wrong.kids, {});
});
