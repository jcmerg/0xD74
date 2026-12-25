// Writes editor/web/0xd74-editor.html: the editor in one file that also works when opened from disk (file://), where
// browsers refuse to load the separate modules. The modules are wrapped in functions in import order; nothing else
// changes. The page's CSP allows only this one inline script, by its hash.
//
//   node editor/web/make_single.mjs
import { createHash } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const HERE = dirname(fileURLToPath(import.meta.url));
const OUT = join(HERE, '0xd74-editor.html');
const ORDER = ['menu', 'codeplug', 'radio', 'editor', 'databases', 'app'];       // each after the modules it imports

function wrap(name, src, names) {
  const body = src.split('\n').map(line => {
    let m;
    if ((m = line.match(/^import \* as (\w+) from '\.\/(\w+)\.js';$/))) return `const ${m[1]} = M.${m[2]};`;
    if ((m = line.match(/^import \{([^}]*)\} from '\.\/(\w+)\.js';$/))) return `const {${m[1]}} = M.${m[2]};`;
    if ((m = line.match(/^import (\w+) from '\.\/(\w+)\.js';$/))) return `const ${m[1]} = M.${m[2]}.default;`;
    if (/^\s*import\b/.test(line)) throw Error(`${name}.js: import not understood: ${line}`);
    if (line.startsWith('export default ')) return 'const __default = ' + line.slice(15);
    if (/^export (async function|function\*?|class|const) /.test(line)) return line.slice(7);
    if (/^\s*export\b/.test(line)) throw Error(`${name}.js: export not understood: ${line}`);
    return line;
  }).join('\n');
  const ret = names.map(n => (n === 'default' ? 'default: __default' : n)).join(', ');
  return `M.${name} = (() => {\n${body}\nreturn { ${ret} };\n})();\n`;
}

// app.js touches the page when imported: only the other modules are imported here, for their export lists
const names = {};
for (const n of ORDER) {
  if (n === 'app') { names[n] = []; continue; }
  names[n] = Object.keys(await import(pathToFileURL(join(HERE, `${n}.js`)).href));
}
let js = '"use strict";\nconst M = {};\n';
for (const n of ORDER) js += `// ---- ${n}.js\n` + wrap(n, readFileSync(join(HERE, `${n}.js`), 'utf-8'), names[n]);
if (js.includes('</script')) throw Error('a module contains </script');

const hash = createHash('sha256').update('\n' + js).digest('base64');
let html = readFileSync(join(HERE, 'index.html'), 'utf-8');
const tag = '<script type="module" src="app.js"></script>';
if (!html.includes(tag) || !html.includes("script-src 'self'")) throw Error('index.html: script tag or CSP not found');
html = html.replace("script-src 'self'", `script-src 'sha256-${hash}'`)
           .replace(tag, () => `<script>\n${js}</script>`)
           .replace('<head>', '<head>\n<!-- Made by make_single.mjs from index.html and the modules next to it: do not edit here. -->');
writeFileSync(OUT, html);
console.log(`${OUT}: ${html.length.toLocaleString('en')} bytes`);
