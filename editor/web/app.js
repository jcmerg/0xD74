// The 0xD74 codeplug editor's page: the former Python editor's page script, with its server replaced by editor.js.
import { State } from './editor.js';
import { NXDN_URL, USERS_URL, copyToCard, fetchTgs, idsDb } from './databases.js';

const NOSERIAL = 'This browser cannot reach the radio over USB. Use Chrome or Edge on a desktop computer, with this page opened ' +
  'over https, from localhost, or as the file 0xd74-editor.html. You can still open, edit and save codeplug files here.';
function download(name, data, type) {
  const url = URL.createObjectURL(new Blob([data], { type }));
  const a = document.createElement('a');
  a.href = url; a.download = name; a.hidden = true;
  document.body.append(a); a.click(); a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 60_000);
}
// backups made before writing, kept in this browser (IndexedDB, the newest KEEP): they never leave the computer
const KEEP = 10;
function db() {
  return new Promise((ok, no) => {
    const r = indexedDB.open('0xd74-editor', 1);
    r.onupgradeneeded = () => r.result.createObjectStore('backups', { keyPath: 'name' });
    r.onsuccess = () => ok(r.result); r.onerror = () => no(r.error);
  });
}
async function backups(fn) {
  const d = await db();
  try {
    return await new Promise((ok, no) => {
      const t = d.transaction('backups', 'readwrite'), s = t.objectStore('backups');
      let out; Promise.resolve(fn(s)).then(v => { out = v; }, e => { no(e); try { t.abort(); } catch { /* already over */ } });
      t.oncomplete = () => ok(out); t.onerror = t.onabort = () => no(t.error);
    });
  } finally { d.close(); }
}
const req = r => new Promise((ok, no) => { r.onsuccess = () => ok(r.result); r.onerror = () => no(r.error); });
function keep(name, data) {                                 // rejects when the browser did not store it
  const copy = Uint8Array.from(data);
  return backups(async s => {
    s.put({ name, time: Date.now(), data: copy });
    const keys = (await req(s.getAllKeys())).sort();        // names sort by time: before-write-YYYY-MM-DD-HHMMSS
    for (const k of keys.slice(0, Math.max(0, keys.length - KEEP))) s.delete(k);
  });
}
const ED = new State({ serial: ('serial' in navigator && window.isSecureContext) ? navigator.serial : null, download,
                       keep: window.indexedDB ? keep : null });
const $ = id => document.getElementById(id);
let S = null;
const OWN = ['DMR', 'YSF', 'NXDN', 'M17', 'P25'];
const el = (t, txt, cls) => { const e = document.createElement(t); if (txt != null) e.textContent = txt; if (cls) e.className = cls; return e; };
const mhz = f => { const s = (f / 1e6).toFixed(6); return s.replace(/(\.\d{3}\d*?)0+$/, '$1'); };
const say = (t, good) => { $('again').hidden = $('nobak').hidden = true; $('msg').textContent = t || ''; $('msg').hidden = !t; $('msg').className = good ? 'good' : ''; };
// The Python editor's /api/... endpoints, answered in this page by editor.js (no server: the radio is reached with Web Serial)
async function api(path, opt) { return opt ? ED.post(path, opt.body) : ED.get(path); }
const chg = (sec, n) => S.changes.some(x => x.section === sec && x.n === n);
const post = (p, body) => api(p, { method: 'POST', body });
function calls(c) {
  if (c.rxonly) return 'Receive only';
  if (c.mode === 'DMR' || c.mode === 'P25') return (c.private ? (c.mode === 'P25' ? 'Unit ' : 'Private ') : 'TG ') + c.target;
  if (c.mode === 'NXDN') return (c.private ? 'Unit ' : 'TG ') + c.target + ', RAN ' + c.ran;
  if (c.mode === 'YSF') return c.dgid ? 'DG-ID ' + c.dgid : 'All';
  if (c.mode === 'M17') return c.target;
  return c.ur;
}
function rows() {
  const q = $('q').value.trim().toLowerCase(), m = $('fmode').value, g = $('fgroup').value, w = $('fwarn').checked;
  const list = S.channels.filter(c => (!m || c.mode === m) && (!g || String(c.group) === g) && (!w || c.warn.length) &&
    (!q || [c.name, mhz(c.freq), c.ur, calls(c), String(c.n).padStart(3, '0')].some(v => v.toLowerCase().includes(q))));
  $('rows').replaceChildren(...list.map(c => {
    const tr = el('tr', null, (OWN.includes(c.mode) ? 'own' : '') + (chg('channel', c.n) ? ' edited' : '')); tr.dataset.n = c.n;
    const chb = el('button', String(c.n).padStart(3, '0'), 'ch'); chb.setAttribute('aria-label', `Edit channel ${c.n}, ${c.name}`); const cht = el('td', null, 'num'); cht.append(chb);
    const cc = el('td', c.cc ?? ''); if (c.cc_from === 'menu 992') cc.append(el('span', ' (menu)', 'dim'));
    tr.append(cht, el('td', c.name), el('td', mhz(c.freq), 'num'),
      el('td', c.rxonly ? '' : c.tx === c.freq ? 'same' : mhz(c.tx), 'num' + (c.tx === c.freq ? ' dim' : '')),
      el('td', c.mode, 'mode'), el('td', calls(c)), el('td', c.slot ?? ''), cc, el('td', c.tone),
      el('td', c.group == null ? '' : S.groups[c.group], 'dim'), el('td', c.skip ? 'Skip' : '', 'dim'), el('td', c.warn.join(' '), c.warn.length ? 'note' : ''));
    return tr; }));
  if (!list.length) { const td = el('td', 'No channels match. Clear the search or filters to see them all.', 'dim'); td.colSpan = 12; const tr = el('tr'); tr.append(td); $('rows').append(tr); }
  $('count').textContent = list.length === S.channels.length ? `${list.length} channels` : `${list.length} of ${S.channels.length} channels`;
}
function options(sel, first, items) { const v = sel.value; sel.replaceChildren(new Option(first, ''), ...items.map(([t, x]) => new Option(t, x))); sel.value = items.some(i => i[1] === v) ? v : ''; }
const PRIVATE = ['500', '993', '994'];
const TRIM = Array.from({ length: 41 }, (_, n) => { const v = -1000 + 50 * n; return (v > 0 ? '+' : '') + v + ' Hz'; });
const OD74 = { '650': [[0, 'Off'], [1, 'Low'], [2, 'Normal'], [3, 'High']], '651': [[0, 'TG Filter'], [1, 'TS Filter'], [2, 'TG+TS Filter'], [3, 'Monitor']], '652': [[0, 'Off'], [1, 'On']], '653': [[0, 'DN'], [1, 'VW']], '654': [[0, 'Off'], [2, 'Manual'], [1, 'On']], '660': [[0, '512'], [1, '1200'], [2, '2400']], '661': [[0, 'Off'], [1, 'On']],
  '662': [[0, 'Off'], [1, 'On'], [2, 'Named'], [3, 'Monitor']], '663': [[0, 'Off'], [1, 'On']],
  ...Object.fromEntries(Array.from({ length: 10 }, (_, k) => [String(670 + k), Array.from({ length: 96 }, (_, i) => [i, i ? String(i) : 'Off'])])), '992': Array.from({ length: 16 }, (_, i) => [i, String(i)]), '996': TRIM.map((t, i) => [i, t]),
  '997': ['Off', 'Terminal', 'Hotspot'].map((t, i) => [i, t]) };
function control(d, v, set) {
  const sel = opts => { const x = el('select'); opts.forEach(([k, t]) => x.add(new Option(t, k))); x.value = v; if (x.value !== String(v)) { x.add(new Option(`(stored ${v})`, v)); x.value = v; } x.onchange = () => set(Number(x.value)); return x; };
  if (d.type === 'choice') return sel(d.options);
  if (d.type === 'od74' && OD74[d.id]) return sel(OD74[d.id]);
  if (d.type === 'number' && Object.keys(d.display || {}).length) { const o = []; for (let n = d.min; n <= d.max; n += d.step) o.push([n, d.display[n] ?? String(n)]); return sel(o); }
  if (d.type === 'number') { const x = el('input', null, 'cell'); x.type = 'number'; x.min = d.min; x.max = d.max; x.step = d.step; x.value = v; x.style.width = '8em'; x.onchange = () => set(x.value); return x; }
  if (d.type === 'flags') { const box = el('span'); d.options.forEach(([b, t]) => { const l = el('label'), c = el('input'); c.type = 'checkbox'; c.checked = v.includes(b); l.style.marginRight = '14px';
    c.onchange = () => set([...box.querySelectorAll('input')].map((x, i) => x.checked ? d.options[i][0] : null).filter(x => x !== null)); l.append(c, ' ' + t); box.append(l); }); return box; }
  if (d.type === 'vfo') { const box = el('span'), a = el('input', null, 'cell'), b = el('input', null, 'cell'); [a, b].forEach((x, i) => { x.value = v[i]; x.style.width = '5em'; x.inputMode = 'numeric'; x.onchange = () => set([a.value, b.value]); });
    box.append(a, ' to ', b, ' MHz'); return box; }
  const x = el('input', null, 'cell' + ((d.max || 0) > 20 ? ' wide' : '')); x.value = v; x.maxLength = d.max || 8; x.onchange = () => set(x.value);
  if (d.id === '655') x.placeholder = 'Auto, or an ID'; if (d.id === '998') x.placeholder = 'Auto, or 3 hex digits'; if (['993', '994', '995'].includes(d.id)) x.placeholder = 'Not set';
  return x;
}
function settings() {
  if (!S.menu) return;
  const q = $('sq').value.trim().toLowerCase(), only = $('schg').checked, hide = !$('show').checked, val = Object.fromEntries(S.menu.map(m => [m.id, m]));
  const box = $('setl'); box.replaceChildren(); let head = '', tb = null, shown = 0;
  for (const d of S.menu_defs) {
    const cur = val[d.id], ch = chg('setting', d.id);
    if (only && !ch) continue;
    if (q && !(String(d.menu).startsWith(q) || `${d.label} ${d.group} ${d.sub} ${cur.text}`.toLowerCase().includes(q))) continue;
    const h = `${d.group}: ${d.sub}`;
    if (h !== head) { head = h; box.append(el('h3', h)); const t = el('table'); tb = el('tbody'); t.append(tb); const w = el('div', null, 'wrap'); w.append(t); box.append(w); }
    const tr = el('tr', null, ch ? 'edited' : ''), tc = el('td');
    const set = async value => { try { await json('/api/setting', { id: d.id, value }); await refresh(); } catch (x) { say(x.message); settings(); } };
    if (hide && PRIVATE.includes(d.id) && cur.value) tc.append(showButton());
    else tc.append(control(d, cur.value, set));
    if (d.conf === 'M' || d.note) tc.append(el('span', ' ' + [d.note, d.conf === 'M' ? 'not fully verified' : ''].filter(Boolean).join('; '), 'dim'));
    const tu = el('td'), undo = el('button', 'Undo'); undo.hidden = !ch; undo.onclick = async () => { try { await json('/api/revert', { setting: d.id }); await refresh(); } catch (x) { say(x.message); } };
    tu.append(undo); tr.append(el('td', String(d.menu), 'num dim'), el('td', d.label), tc, tu); tb.append(tr); shown++;
  }
  if (!shown) box.append(el('p', only ? 'No settings changed yet.' : 'No settings match.', 'dim'));
}
function special() {
  $('srows').replaceChildren(...S.special.map(c => {
    const tr = el('tr', null, chg('channel', c.n) ? 'edited' : ''), wx = c.n >= 1101 && c.n < 1131;
    const b = el('button', wx ? '' : c.empty ? 'Set' : 'Edit'); b.hidden = wx; b.onclick = () => openChannel(c);
    const tb = el('td'); tb.append(b);
    tr.append(el('td', c.label), el('td', c.empty ? '' : c.name), el('td', c.empty ? 'Not set' : mhz(c.freq), 'num' + (c.empty ? ' dim' : '')),
      el('td', c.empty ? '' : c.mode, 'mode'), tb);
    return tr; }));
}
function groups() {
  $('grows').replaceChildren(...S.groups.map((g, i) => {
    const tr = el('tr', null, chg('group', i) ? 'edited' : ''), inp = el('input', null, 'cell');
    inp.value = g; inp.maxLength = 16; inp.setAttribute('aria-label', `Name of group ${i}`);
    inp.onchange = async () => { try { await json('/api/group', { g: i, name: inp.value }); await refresh(); } catch (x) { say(x.message); inp.value = g; } };
    const undo = el('button', 'Undo'); undo.hidden = !chg('group', i);
    undo.onclick = async () => { try { await json('/api/revert', { group: i }); await refresh(); } catch (x) { say(x.message); } };
    const td = el('td'); td.append(inp); const tu = el('td'); tu.append(undo);
    tr.append(el('td', String(i), 'num'), td, el('td', String(S.channels.filter(c => c.group === i).length), 'num dim'), tu);
    return tr; }));
}
const listChg = (sec, i) => S.changes.some(x => x.section === 'list' && x.list === sec && x.n === i);
function showButton() {
  const b = el('button', 'Show'); b.title = 'Your callsign and IDs are hidden so they don’t end up in screenshots. Show them to edit.';
  b.onclick = () => { $('show').checked = true; settings(); lists(); }; return b;
}
function lists() {
  const hide = !$('show').checked;
  document.querySelectorAll('[data-lists]').forEach(box => {
    box.className = 'lists'; box.replaceChildren();
    for (const [sec, L] of Object.entries(S.lists)) {
      if (L.tab !== box.dataset.lists) continue;
      box.append(el('h3', L.title));
      const notes = L.fields.filter(f => f.chars).map(f => `${f.label}: up to ${f.max}, ${f.chars}.`);
      if ('pick' in L) notes.unshift('The radio uses the one marked In use.');
      box.append(el('p', notes.join(' '), 'dim lnote'));
      const head = el('tr'); head.append(el('th', '#', 'num'));
      if ('pick' in L) head.append(el('th', 'In use'));
      L.fields.forEach(f => head.append(el('th', f.label))); head.append(el('th'));
      const tb = el('tbody');
      const pick = async v => { try { await json('/api/list', { list: sec, key: 'pick', value: v }); await refresh(); } catch (x) { say(x.message); } };
      if (L.off) { const tr = el('tr'), td = el('td'), r = el('input'); r.type = 'radio'; r.name = 'pick-' + sec; r.checked = L.pick == null; r.onchange = () => pick(null);
        r.setAttribute('aria-label', 'None in use'); td.append(r); tr.append(el('td', '', 'num'), td, el('td', 'None', 'dim')); L.fields.slice(1).forEach(() => tr.append(el('td'))); tr.append(el('td')); tb.append(tr); }
      for (const r of L.rows) {
        const tr = el('tr', null, listChg(sec, r.i) ? 'edited' : ''); tr.append(el('td', r.row, 'num'));
        if ('pick' in L) { const td = el('td'), x = el('input'); x.type = 'radio'; x.name = 'pick-' + sec; x.checked = L.pick === r.i; x.onchange = () => pick(r.i);
          x.setAttribute('aria-label', `Use ${L.title} ${r.row}`); td.append(x); tr.append(td); }
        for (const f of L.fields) {
          const td = el('td'), inp = el('input', null, 'cell' + (f.max > 20 ? ' wide' : ''));
          const secret = hide && sec === 'mycall' && r.call;
          if (secret) { td.append(showButton()); tr.append(td); continue; }
          inp.value = secret ? '' : r[f.key]; inp.placeholder = secret ? 'Hidden' : ''; inp.maxLength = f.kind === 'fm' ? 7 : f.max;
          inp.setAttribute('aria-label', `${L.title} ${r.row} ${f.label}`); if (f.kind === 'fm') inp.inputMode = 'decimal';
          if (r.locked.includes(f.key)) { inp.disabled = true; inp.title = 'The radio keeps other data in this slot, so the editor leaves it alone.'; }
          if (secret) inp.disabled = true;
          inp.onchange = async () => { try { await json('/api/list', { list: sec, i: r.i, key: f.key, value: inp.value }); await refresh(); } catch (x) { say(x.message); inp.value = r[f.key]; } };
          td.append(inp); tr.append(td);
        }
        const tu = el('td'), undo = el('button', 'Undo'); undo.hidden = !listChg(sec, r.i);
        undo.onclick = async () => { try { await json('/api/revert', { list: sec, i: r.i }); await refresh(); } catch (x) { say(x.message); } };
        tu.append(undo); tr.append(tu); tb.append(tr);
      }
      const t = el('table'), th = el('thead'); th.append(head); t.append(th, tb); const w = el('div', null, 'wrap'); w.append(t); box.append(w);
    }
  });
}
const dchg = (sec, i) => S.changes.some(x => x.section === sec && x.n === i);
const dpost = async (p, o) => { try { await json(p, o); await refresh(); } catch (x) { say(x.message); } };
function callsigns() {
  $('cslerr').textContent = S.csl_error; $('cslerr').hidden = !S.csl_error;
  $('cundo').hidden = !S.changes.some(x => x.section === 'csl');
  $('crows').replaceChildren(...S.callsigns.map((c, k) => {
    const tr = el('tr', null, dchg('csl', c.i) ? 'edited' : ''); tr.append(el('td', String(k + 1), 'num'));
    for (const [f, n] of [['name', 16], ['call', 8], ['comment', 32]]) {
      const td = el('td'), x = el('input', null, 'cell' + (n > 20 ? ' wide' : '')); x.value = c[f]; x.maxLength = n; x.setAttribute('aria-label', `Callsign list ${k + 1} ${f}`);
      x.onchange = () => dpost('/api/callsign', { i: c.i, form: { ...c, [f]: x.value } }); td.append(x); tr.append(td);
    }
    const td = el('td'); for (const [t, op] of [['↑', 'up'], ['↓', 'down'], ['Delete', 'delete']]) { const b = el('button', t); b.setAttribute('aria-label', `${op} ${c.call}`); b.onclick = () => dpost('/api/dlist', { kind: 'csl', op, i: c.i }); td.append(b, ' '); }
    tr.append(td); return tr; }));
}
const DUP = ['Off', 'Minus', 'Plus'];
function repeaters() {
  $('rpterr').textContent = S.rpt_error; $('rpterr').hidden = !S.rpt_error;
  $('rundo').hidden = !S.changes.some(x => x.section === 'rpt'); $('nundo').hidden = !S.changes.some(x => x.section === 'rptnames');
  const q = $('rq').value.trim().toLowerCase(), N = S.rpt_names;
  const list = S.repeaters.map((r, k) => [r, k]).filter(([r]) => !q || [r.name, r.sub, r.call, r.gw, mhz(r.freq), N.area[r.area], N.country[r.country]].some(v => (v || '').toLowerCase().includes(q)));
  const shown = list.slice(0, 300);
  $('rrows').replaceChildren(...shown.map(([r, k]) => {
    const tr = el('tr', null, dchg('rpt', r.i) ? 'edited' : ''), b = el('button', 'Edit'); b.onclick = () => openRpt(r);
    const tb = el('td'); tb.append(b);
    tr.append(el('td', String(k + 1), 'num'), el('td', r.name), el('td', r.sub, 'dim'), el('td', r.call), el('td', r.gw, 'dim'), el('td', mhz(r.freq), 'num'),
      el('td', r.duplex ? `${r.duplex === 1 ? '−' : '+'}${mhz(r.offset)}` : 'Off', 'dim'), el('td', `${N.area[r.area] || ''}, ${N.country[r.country] || ''}`, 'dim'), el('td', r.skip ? 'Skip' : '', 'dim'), tb);
    return tr; }));
  $('rcount').textContent = `${list.length} of ${S.repeaters.length} repeaters` + (list.length > shown.length ? `, first ${shown.length} shown: search to narrow` : '');
  $('rnames').replaceChildren(...['continent', 'country', 'area'].flatMap(kind => N[kind].map((n, j) => [n, j]).filter(([n, j]) => n || S.repeaters.some(r => r[kind] === j)).map(([n, j]) => {
    const l = el('label', `${kind[0].toUpperCase() + kind.slice(1)} ${j}`), x = el('input'); x.value = n; x.maxLength = 16;
    x.onchange = () => dpost('/api/rptname', { kind, j, name: x.value }); l.append(x); return l; })));
}
const RF = $('rf'); let rcur = null;
function rfields() { RF.querySelector('[data-dup]').hidden = RF.duplex.value === '0'; RF.querySelectorAll('[data-pos]').forEach(x => x.hidden = RF.acc.value === '0'); }
function openRpt(r) {
  rcur = r; RF.reset(); $('rerr').hidden = true; $('rt').textContent = r ? `Repeater ${r.call}` : 'Add repeater';
  const N = S.rpt_names, named = kind => N[kind].map((n, j) => [n, j]).filter(([n]) => n);
  for (const kind of ['continent', 'country', 'area']) RF[kind].replaceChildren(...named(kind).map(([n, j]) => new Option(n, j)));
  RF.utc.replaceChildren(...Array.from({ length: 113 }, (_, k) => { const v = k - 56, h = Math.floor(Math.abs(v) / 4), m = Math.abs(v) % 4 * 15; return new Option(`UTC ${v < 0 ? '−' : '+'}${h}:${String(m).padStart(2, '0')}`, v); }));
  const v = r || { name: '', sub: '', call: '', gw: '', freq: 0, duplex: 0, offset: 0, acc: 0, lat: '', lon: '', utc: 0, skip: false, ...(S.repeaters.at(-1) ? { continent: S.repeaters.at(-1).continent, country: S.repeaters.at(-1).country, area: S.repeaters.at(-1).area } : {}) };
  for (const k of ['name', 'sub', 'call', 'gw', 'lat', 'lon']) RF[k].value = v[k].trim ? v[k].trimEnd() : v[k];
  RF.freq.value = v.freq ? mhz(v.freq) : ''; RF.offset.value = v.duplex ? mhz(v.offset) : ''; RF.duplex.value = v.duplex; RF.acc.value = v.acc; RF.utc.value = v.utc; RF.skip.checked = v.skip;
  for (const k of ['continent', 'country', 'area']) if (v[k] != null) RF[k].value = v[k];
  ['rdel', 'rup', 'rdown'].forEach(id => $(id).hidden = !r); rfields(); $('rdlg').showModal(); RF.name.focus();
}
RF.duplex.oninput = RF.acc.oninput = rfields; $('rcancel').onclick = () => $('rdlg').close();
RF.onsubmit = async e => { e.preventDefault(); const form = point(Object.fromEntries(new FormData(RF))); form.skip = RF.skip.checked;
  if (rcur) { form.call = form.call.toUpperCase() === rcur.call.trimEnd() ? rcur.call : form.call; form.gw = form.gw.toUpperCase() === rcur.gw.trimEnd() ? rcur.gw : form.gw; }
  try { await json('/api/repeater', { i: rcur ? rcur.i : null, form }); $('rdlg').close(); await refresh(); } catch (x) { $('rerr').textContent = x.message; $('rerr').hidden = false; } };
$('rdel').onclick = async () => { $('rdlg').close(); await dpost('/api/dlist', { kind: 'rpt', op: 'delete', i: rcur.i }); };
$('rup').onclick = async () => { $('rdlg').close(); await dpost('/api/dlist', { kind: 'rpt', op: 'up', i: rcur.i }); };
$('rdown').onclick = async () => { $('rdlg').close(); await dpost('/api/dlist', { kind: 'rpt', op: 'down', i: rcur.i }); };
$('radd').onclick = () => openRpt(null); $('rq').oninput = repeaters;
$('cadd').onclick = () => { const call = prompt('Callsign to add (UR call, up to 8 characters):'); if (call) dpost('/api/callsign', { i: null, form: { name: '', call, comment: '' } }); };
$('cundo').onclick = () => dpost('/api/revert', { list: 'csl' }); $('rundo').onclick = () => dpost('/api/revert', { list: 'rpt' }); $('nundo').onclick = () => dpost('/api/revert', { list: 'rptnames' });
async function refresh() {
  S = await api('/api/state');
  $('start').hidden = S.loaded; $('data').hidden = !S.loaded; $('lshow').hidden = !S.loaded; $('save').disabled = $('csv').disabled = !S.loaded;
  const nc = S.loaded ? S.changes.length : 0; $('write').disabled = !S.loaded || !S.from_radio; $('write').textContent = nc ? `Write to radio (${nc})` : 'Write to radio';
  $('write').title = S.loaded && !S.from_radio ? 'Only a codeplug read from the radio can be written. Choose Read radio first.'
    : S.loaded && !nc ? 'Nothing to write yet: change something first.' : '';
  $('source').textContent = S.loaded ? S.source : '';
  if (S.loaded) {
    options($('fmode'), 'All modes', [...new Set(S.channels.map(c => c.mode))].sort().map(m => [m, m]));
    options($('fgroup'), 'All groups', S.groups.map((g, i) => [g, String(i)]).filter(([, i]) => S.channels.some(c => String(c.group) === i)));
    $('lwarn').hidden = !S.channels.some(c => c.warn.length); if ($('lwarn').hidden) $('fwarn').checked = false;
    rows(); special(); groups(); lists(); callsigns(); repeaters(); settings();
  }
  if (S.job.state !== 'idle') watch();
}
let watching = false;
async function watch() {
  if (watching) return; watching = true; const w = ['read', 'open', 'write', 'add']; w.forEach(i => $(i).disabled = true); $('prog').hidden = false;
  try {
    let j; while ((j = await api('/api/job')).state !== 'idle') { $('prog').value = j.done; await new Promise(r => setTimeout(r, 250)); }
    watching = false; say(j.error || j.note, !j.error); $('again').hidden = !j.stale; $('nobak').hidden = !j.nobackup; await refresh();
  } catch (e) { say(e.message); }
  watching = false; $('read').disabled = $('open').disabled = $('add').disabled = false; $('prog').hidden = true; $('prog').value = 0;
}
const read = async keep => { say(); if (!ED.serial) return say(NOSERIAL); try { await post('/api/read', JSON.stringify({ keep })); watch(); } catch (e) { say(e.message); } };
$('read').onclick = () => read(true);
$('keep').onclick = () => read(true);
$('bakwrite').onclick = async () => { say(); try { await post('/api/write', JSON.stringify({ file: true })); watch(); } catch (e) { say(e.message); } };
$('open').onclick = () => $('file').click();
$('file').onchange = async e => { const f = e.target.files[0]; e.target.value = ''; if (!f) return; say(); try { if (f.size > 1.3e6) throw Error('That file is too large to be a codeplug.'); await post('/api/open', await f.arrayBuffer()); await refresh(); $('source').textContent = f.name; } catch (x) { say(x.message); } };
const fetchFile = async p => { try { const f = await api(p); download(f.name, f.data, f.type); } catch (e) { say(e.message); } };
$('save').onclick = () => fetchFile('/api/file'); $('csv').onclick = () => fetchFile('/api/csv');
const showBackups = async () => {
  const ul = $('blist'); ul.replaceChildren();
  let all = [];
  try { all = await backups(s => req(s.getAll())); } catch { /* none, or the browser keeps no data for this page */ }
  all.sort((a, b) => b.name.localeCompare(a.name));
  if (!all.length) ul.append(el('li', 'None yet. The editor keeps one here each time it writes to the radio.'));
  for (const b of all) {
    const li = el('li', new Date(b.time).toLocaleString() + ' '), get = el('button', 'Download');
    get.onclick = () => download(b.name, b.data, 'application/octet-stream');
    const del = el('button', 'Delete'); del.setAttribute('aria-label', `Delete the backup of ${new Date(b.time).toLocaleString()}`);
    del.onclick = () => forget(`Delete the backup of ${new Date(b.time).toLocaleString()}? It cannot be restored.`, s => s.delete(b.name));
    li.append(get, ' ', del); ul.append(li);
  }
  $('bdel').hidden = !all.length;
};
const forget = async (question, fn) => {
  if (!confirm(question)) return;
  try { await backups(s => { fn(s); }); } catch { alert('The browser did not delete it.'); }
  await showBackups();
};
$('backups').onclick = async () => { await showBackups(); $('bdlg').showModal(); };
$('bdel').onclick = () => forget('Delete all backups in this browser? They cannot be restored.', s => s.clear());
$('bclose').onclick = () => $('bdlg').close();

// DMR.DB and TGS.DB for the radio's card (databases.js); independent of the codeplug
const NAMES = {};
let nbusy = false;
const num = n => n.toLocaleString('en');
function namesShow() {
  $('ntg').disabled = $('nusr').disabled = nbusy;
  $('nsave').disabled = $('ncopy').disabled = nbusy || !Object.keys(NAMES).length;
}
async function namesDo(out, busy, fn) {                                       // one at a time; out shows the result
  if (nbusy) return;
  nbusy = true; $('nerr').hidden = true; $('ncops').textContent = ''; $(out).textContent = busy; namesShow();
  try { $(out).textContent = await fn(); } catch (e) {
    $(out).textContent = '';
    if (e.name !== 'AbortError') {
      $('nerr').textContent = e.name === 'DatabaseError' ? e.message : e.name === 'QuotaExceededError' ? 'The card is full.' :
        e.name === 'NotAllowedError' ? 'The browser may not write to this folder. Allow it when it asks, and check that the card is not locked.' :
        `That did not work: ${e.message} Is the card still connected?`;
      $('nerr').hidden = false;
    }
  } finally { nbusy = false; namesShow(); }
}
const IDS = { 'DMR.DB': 'DMR', 'NXDN.DB': 'NXDN' }, idCount = {};
const idsReady = () => Object.keys(idCount).map(k => `${num(idCount[k])} ${IDS[k]} callsigns ready`).join(', ');
async function idFiles(files) {                                               // user.csv, nxdn.csv or both
  for (const f of [...files]) {
    await namesDo('nusrs', 'Reading the list …', async () => { const d = idsDb(await f.text()); NAMES[d.name] = d.bytes; idCount[d.name] = d.count; return idsReady(); });
    if (!$('nerr').hidden) { $('nusrs').textContent = idsReady(); return; }
  }
}
$('nurl').href = USERS_URL; $('nxurl').href = NXDN_URL;
$('names').onclick = () => { namesShow(); $('ndlg').showModal(); };
$('nclose').onclick = () => $('ndlg').close();
$('ntg').onclick = () => namesDo('ntgs', 'Downloading …', async () => { const d = await fetchTgs(); NAMES['TGS.DB'] = d.bytes; return `${num(d.count)} talkgroups ready`; });
$('nusr').onclick = () => $('nfile').click();
$('nfile').onchange = async () => { await idFiles($('nfile').files); $('nfile').value = ''; };
const over = on => ['ndrop', 'ncard'].forEach(x => $(x).classList.toggle('over', on));
$('ndlg').ondragover = e => { e.preventDefault(); over(true); };
$('ndlg').ondragleave = () => over(false);
$('ndlg').ondrop = async e => {                                               // the ID lists, or the card's icon
  e.preventDefault(); over(false);
  const it = [...e.dataTransfer.items].find(x => x.kind === 'file'), f = [...e.dataTransfer.files];      // both only valid until the first await
  if (!it) return;
  const h = it.getAsFileSystemHandle ? await it.getAsFileSystemHandle().catch(() => null) : null;
  if (h?.kind !== 'directory') return idFiles(f);
  if (!Object.keys(NAMES).length) { $('nerr').textContent = 'That is the card. Get the talkgroups or the callsigns first, then drag it here again.'; $('nerr').hidden = false; return; }
  copyNames(async () => {
    if (await h.requestPermission({ mode: 'readwrite' }) !== 'granted') throw new DOMException('', 'NotAllowedError');
    return h;
  });
};
$('nsave').onclick = () => { for (const [name, b] of Object.entries(NAMES)) download(name, b, 'application/octet-stream');
  $('ncops').textContent = 'Saved. Put them into KENWOOD/TH-D74/0XD74 on the card.'; };
$('ncopy').hidden = !window.showDirectoryPicker;
$('nmac').hidden = !/Mac/.test(navigator.platform) || !window.showDirectoryPicker;
const copyNames = pickCard => namesDo('ncops', 'Choose the card …', async () => {
  await copyToCard(await pickCard(), NAMES, (name, what) => { $('ncops').textContent = `${what} ${name} …`; });
  return 'Copied and checked. Eject the card on this computer, set menu 980 back, and turn the radio off and on.';
});
$('ncopy').onclick = () => copyNames(() => showDirectoryPicker({ id: 'card', mode: 'readwrite' }));
// MHz typed with a decimal comma (438,725 as on a German keyboard) is the same as with a point
const point = form => { for (const k of ['freq', 'offset']) if (typeof form[k] === 'string') form[k] = form[k].replace(',', '.'); return form; };
const F = $('f'), json = (p, o) => post(p, JSON.stringify(o));
let cur = null;
function fields() {
  const m = F.mode.value, pr = F.private.value;
  F.querySelectorAll('[data-m]').forEach(x => x.hidden = !x.dataset.m.split(' ').includes(m));
  F.querySelectorAll('[data-rpt]').forEach(x => x.hidden = m !== 'D-STAR' || F.path.value !== 'repeater');
  F.querySelector('[data-if=shift]').hidden = !['+', '-'].includes(F.shift.value);
  $('tl').textContent = m === 'M17' ? 'Destination' : pr ? (m === 'DMR' ? 'DMR ID' : 'Unit ID') : 'Talkgroup';
}
function openChannel(c) {
  const fixed = c?.empty ? c : null; if (fixed) c = null; const sp = (c || fixed)?.n >= 1000;
  cur = c; F.reset(); $('ferr').hidden = true;
  const used = new Set(S.channels.map(x => x.n)); let free = 0; while (used.has(free)) free++;
  if (!c && !fixed && free > 999) return say('All 1000 channels are in use. Delete one first.');
  $('dt').textContent = c ? (sp ? c.label : `Channel ${String(c.n).padStart(3, '0')}`) : fixed ? `Set ${fixed.label}` : 'Add channel';
  F.n.value = c ? c.n : fixed ? fixed.n : free; F.n.readOnly = !!c || !!fixed; $('lnum').hidden = sp;
  F.querySelectorAll('[data-mem]').forEach(x => x.hidden = sp);
  F.cc.replaceChildren(new Option(`Radio setting (now ${S.settings.dmr_cc})`, ''), ...Array.from({ length: 16 }, (_, i) => new Option(i, i)));
  F.group.replaceChildren(...S.groups.map((g, i) => new Option(g, i)));
  F.tone.replaceChildren(new Option('None', ''), ...S.tones.map(t => new Option(`Tone ${t.toFixed(1)}`)), ...S.tones.map(t => new Option(`CTCSS ${t.toFixed(1)}`)), ...S.dcs.map(d => new Option(`DCS ${String(d).padStart(3, '0')}`)));
  [...F.shift.options].filter(o => o.value === 'split').forEach(o => o.remove());
  if (c) {
    if (c.shift === 'split') F.shift.add(new Option(`Separate transmit frequency (${mhz(c.tx)})`, 'split'));
    if (c.tone && ![...F.tone.options].some(o => o.value === c.tone)) F.tone.add(new Option(c.tone));
    F.name.value = c.name; F.freq.value = mhz(c.freq); F.shift.value = c.shift; F.offset.value = c.shift && c.shift !== 'split' ? mhz(c.offset) : '';
    F.mode.value = c.rxonly ? c.stock : c.mode; F.private.value = c.private ? '1' : ''; F.target.value = c.target ?? ''; F.slot.value = c.slot ?? 2;
    F.cc.value = c.cc_from === 'name' ? c.cc : ''; F.ran.value = c.ran ?? 1; F.dgid.value = c.dgid ?? 0; F.ur.value = c.mode === 'D-STAR' ? c.ur : 'CQCQCQ';
    F.tone.value = c.tone; F.group.value = c.group ?? 0; F.skip.checked = c.skip;
  } else { F.mode.value = sp ? 'FM' : 'DMR'; F.ran.value = 1; F.dgid.value = 0; F.ur.value = 'CQCQCQ'; }
  const own = k => (S.settings.my_call || '').padEnd(7).slice(0, 7) + k, rp = (v, k) => v && v !== 'DIRECT' ? v : S.settings.my_call ? own(k) : '';
  F.path.value = c?.mode === 'D-STAR' && c.stock === 'DV' ? 'direct' : 'repeater'; F.rpt1.value = rp(c?.rpt1, 'B'); F.rpt2.value = rp(c?.rpt2, 'G');
  $('del').hidden = !c || c.n >= 1131; $('undo').hidden = !c || !chg('channel', c.n); fields(); $('dlg').showModal(); (c ? F.name : F.name).focus();
}
const fail = e => { $('ferr').textContent = e.message; $('ferr').hidden = false; };
F.onsubmit = async e => {
  e.preventDefault(); const form = point(Object.fromEntries(new FormData(F))); form.skip = F.skip.checked; form.private = !!form.private; const n = form.n; delete form.n;
  if (!cur && S.channels.some(c => c.n === Number(n))) return fail(Error(`Channel ${n} is already in use. Choose another number.`));
  try { await json('/api/channel', { n, form }); $('dlg').close(); await refresh(); } catch (x) { fail(x); } };
F.mode.oninput = F.shift.oninput = F.private.oninput = F.path.oninput = fields; $('cancel').onclick = () => $('dlg').close();
$('del').onclick = async () => { try { await json('/api/channel', { n: cur.n, form: null }); $('dlg').close(); await refresh(); } catch (x) { fail(x); } };
$('undo').onclick = async () => { try { await json('/api/revert', { n: cur.n }); $('dlg').close(); await refresh(); } catch (x) { fail(x); } };
$('add').onclick = () => openChannel(null);
$('rows').onclick = e => { const tr = e.target.closest('tr[data-n]'); if (tr) openChannel(S.channels.find(c => c.n === Number(tr.dataset.n))); };
$('write').onclick = () => {
  if (!S.changes.length) return say('Nothing to write yet. Change something first; the button then counts your changes.');
  $('wlist').replaceChildren(...S.changes.map(c => el('li', `${c.kind} ${c.label}` + (c.was ? ` (was ${c.was})` : '')))); $('wdlg').showModal(); };
$('wno').onclick = () => $('wdlg').close();
$('wall').onclick = async () => { $('wdlg').close(); try { await json('/api/revert', {}); await refresh(); } catch (e) { say(e.message); } };
$('wyes').onclick = async () => { $('wdlg').close(); say(); if (!ED.serial) return say(NOSERIAL); try { await json('/api/write', {}); watch(); } catch (e) { say(e.message); } };
$('connect').onclick = async () => { say(); if (!ED.serial) return say(NOSERIAL); if (await ED.connect()) say('Radio connected. Choose Read radio.', true); };
addEventListener('beforeunload', e => { if (S?.changes?.length || ED.job.state !== 'idle' || nbusy) e.preventDefault(); });
for (const id of ['q', 'fmode', 'fgroup', 'fwarn']) $(id).oninput = rows; $('sq').oninput = $('schg').onchange = settings; $('show').onchange = () => { settings(); lists(); };
const tabs = [...document.querySelectorAll('[role=tab]')];
const pick = t => tabs.forEach(x => { const on = x === t; x.setAttribute('aria-selected', on); x.tabIndex = on ? 0 : -1; $(x.getAttribute('aria-controls')).hidden = !on; });
tabs.forEach((t, i) => { t.onclick = () => pick(t); t.onkeydown = e => { const d = { ArrowRight: 1, ArrowLeft: -1 }[e.key]; if (d) { const n = tabs[(i + d + tabs.length) % tabs.length]; pick(n); n.focus(); } }; });
tabs.forEach(t => t.addEventListener('click', () => history.replaceState(null, '', '#' + t.id)));
refresh().then(() => { const t = $(location.hash.slice(1)); if (t && tabs.includes(t)) pick(t); if (!ED.serial) say(NOSERIAL); }).catch(e => say(e.message));
