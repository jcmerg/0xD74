// The name files on the radio's microSD card, which src/arm/sdlook.c reads: USERS.DB (DMR ID -> callsign, first name),
// NXDN.DB (the same for NXDN IDs, from V2.12 on) and TGS.DB (talkgroup -> name). The same bytes as tools/dmrdb.py makes.
// Format (little-endian): 16-byte header ("DMRU" / "DMRN" / "DMRT", u32 count, u32 record size 24, u32 0), then records sorted
// by ID: u32 ID + 20 bytes ASCII, space padded (users: callsign 8 + first name 12; talkgroups: name 20).

export const USERS_URL = 'https://radioid.net/static/user.csv';                    // no CORS: the browser must download it
export const NXDN_URL = 'https://radioid.net/static/nxdn.csv';                     // the same
export const TGS_URL = 'https://api.brandmeister.network/v2/talkgroup';            // {"91": "World-wide", ...}, with CORS
export const CARD_PATH = ['KENWOOD', 'TH-D74', '0XD74'];

export class DatabaseError extends Error { constructor(m) { super(m); this.name = 'DatabaseError'; } }

const MAX_ID = 0xFFFFFF;
function put(b, at, text, n) {                                                     // ASCII, '?' for anything else, padded
  const s = [...text.trim()];
  for (let i = 0; i < n; i++) { const c = i < s.length ? s[i].codePointAt(0) : 32; b[at + i] = c >= 32 && c < 127 ? c : 63; }
}
function build(magic, recs, fields) {                                              // recs: Map of ID -> texts
  const ids = [...recs.keys()].sort((a, b) => a - b), b = new Uint8Array(16 + 24 * ids.length), v = new DataView(b.buffer);
  put(b, 0, magic, 4); v.setUint32(4, ids.length, true); v.setUint32(8, 24, true);
  ids.forEach((id, i) => {
    let at = 16 + 24 * i;
    v.setUint32(at, id, true); at += 4;
    fields.forEach((n, k) => { put(b, at, recs.get(id)[k], n); at += n; });
  });
  return { bytes: b, count: ids.length };
}

/** One line after the other of a CSV text, as arrays; quoted fields may hold commas, quotes ("") and line breaks */
export function* csvRows(text) {
  const n = text.length;
  let i = 0;
  while (i < n) {
    const row = [];
    for (;;) {
      let f = '';
      if (text[i] === '"') {
        for (i++; i < n; i++) {
          if (text[i] !== '"') { f += text[i]; continue; }
          if (text[i + 1] !== '"') { i++; break; }
          f += '"'; i++;
        }
      }
      let e = i;
      while (e < n && text[e] !== ',' && text[e] !== '\n' && text[e] !== '\r') e++;
      row.push(f + text.slice(i, e)); i = e;
      if (text[i] !== ',') break;
      i++;
    }
    if (text[i] === '\r') i++;
    if (text[i] === '\n') i++;
    if (row.length > 1 || row[0] !== '') yield row;
  }
}

/** RadioID.net's user.csv -> USERS.DB, or its nxdn.csv -> NXDN.DB: both look the same, but NXDN IDs end at 65535 and
 *  almost every DMR ID is far above. Returns { name, bytes, count } */
export function idsDb(text) {
  let col = null, top = 0;
  const recs = new Map();
  for (const r of csvRows(text.replace(/^\uFEFF/, ''))) {
    if (!col) {
      col = ['RADIO_ID', 'CALLSIGN', 'FIRST_NAME'].map(k => r.indexOf(k));
      if (col.includes(-1)) throw new DatabaseError("This is not one of RadioID.net's lists: it must begin with RADIO_ID,CALLSIGN,FIRST_NAME.");
      continue;
    }
    const s = (r[col[0]] ?? '').trim(), id = /^\d+$/.test(s) ? Number(s) : 0;
    if (id < 1 || id > MAX_ID) continue;
    recs.set(id, [(r[col[1]] ?? '').toUpperCase(), r[col[2]] ?? '']);
    if (id > top) top = id;
  }
  if (!recs.size) throw new DatabaseError('There are no IDs in this file.');
  const nxdn = top <= 0xFFFF;
  return { name: nxdn ? 'NXDN.DB' : 'USERS.DB', ...build(nxdn ? 'DMRN' : 'DMRU', recs, [8, 12]) };
}

/** BrandMeister's talkgroup list (parsed JSON) -> TGS.DB */
export function tgsDb(data) {
  const recs = new Map();
  for (const [k, name] of Object.entries(data && typeof data === 'object' && !Array.isArray(data) ? data : {})) {
    const id = /^\d+$/.test(k) ? Number(k) : 0;
    if (id >= 1 && id <= MAX_ID && typeof name === 'string' && name.trim()) recs.set(id, [name]);
  }
  if (!recs.size) throw new DatabaseError('BrandMeister sent no talkgroups. Try again later.');
  return build('DMRT', recs, [20]);
}

export async function fetchTgs(get = fetch) {
  let r;
  try { r = await get(TGS_URL, { credentials: 'omit', cache: 'no-store', referrerPolicy: 'no-referrer' }); }
  catch { throw new DatabaseError('BrandMeister could not be reached. Is this computer online?'); }
  if (!r.ok) throw new DatabaseError(`BrandMeister answered with an error (${r.status}). Try again later.`);
  let data;
  try { data = await r.json(); } catch { throw new DatabaseError("BrandMeister's answer is not a talkgroup list. Try again later."); }
  return tgsDb(data);
}

const missing = e => e.name === 'NotFoundError' || e.name === 'TypeMismatchError';
/** The radio's folder on the card, from the folder the user chose: the card itself, KENWOOD, TH-D74 or 0XD74 */
export async function cardFolder(root) {
  const at = CARD_PATH.indexOf(root.name.toUpperCase());
  let d = root;
  for (const name of CARD_PATH.slice(at + 1)) {
    try { d = await d.getDirectoryHandle(name, { create: name === '0XD74' }); }
    catch (e) {
      if (!missing(e)) throw e;
      throw new DatabaseError(`"${root.name}" is not the radio's card: it has no folder KENWOOD/TH-D74. Choose the card itself. ` +
        'If it is new, put it in the radio once and let the radio format it.');
    }
  }
  return d;
}

/** Writes {name: bytes} to the card and reads each file back. step(name, what) reports progress. */
export async function copyToCard(root, files, step = () => {}) {
  const dir = await cardFolder(root);
  for (const [name, bytes] of Object.entries(files)) {
    step(name, 'Copying');
    const h = await dir.getFileHandle(name, { create: true }), w = await h.createWritable();     // replaces the file on close
    try { await w.write(bytes); } catch (e) { try { await w.abort(); } catch { /* already closed */ } throw e; }
    await w.close();
    step(name, 'Checking');
    const back = new Uint8Array(await (await h.getFile()).arrayBuffer());
    if (back.length !== bytes.length || back.some((x, i) => x !== bytes[i])) throw new DatabaseError(`${name} on the card is not what was written. Copy it again.`);
  }
}
