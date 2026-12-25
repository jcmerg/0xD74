# 0xD74 codeplug editor in the browser

The 0xD74 codeplug editor, as a static page: no Python and no server of its own (it replaced the Python editor,
`editor/editor.py`). The page talks to the
TH-D74 over USB with Web Serial.

## Use

1. Open the page in **Chrome or Edge on a desktop computer** (Windows, macOS, Linux). Firefox and Safari have no Web
   Serial, and neither has any browser on a phone or tablet; there the page can still open, edit and save codeplug files.
2. Connect the radio with USB and turn it on normally. Choose **Read radio** (or first **Connect radio**): the browser
   asks which device to use, choose the TH-D74. It asks once per site.
3. Edit, then **Write to radio**. Before it writes, the browser keeps a backup of what it read: the last 10 are under
   **Backups**, each can be deleted or downloaded (`before-write-YYYY-MM-DD-HHMMSS.od74`).

Everything happens in the page. The codeplug is not sent anywhere.

**Names for the SD card** makes `USERS.DB`, `NXDN.DB` and `TGS.DB` and copies them to the radio's card. Its talkgroup download from
BrandMeister is the page's only connection to the internet (the page's CSP allows no other).

## Where to open it

- **As one file:** `0xd74-editor.html` holds the whole editor. Download it and open it with a double click in Chrome or
  Edge; nothing else is needed. (`index.html` does not work opened as a file: browsers do not load its modules from
  `file://`.)

- From GitHub Pages (or any static https host): publish this folder as it is.
- On your own computer, from this folder:

  ```sh
  cd editor/web
  python3 -m http.server 8000      # then open http://localhost:8000
  ```

## Files

| File | What it is |
|---|---|
| `index.html`, `app.js` | the page |
| `editor.js` | the editor's state, writing with checks, the page's API (was `editor.py`'s `State`) |
| `codeplug.js` | the codeplug format and every editing rule (a port of `editor/codeplug.py`) |
| `radio.js` | the radio over Web Serial: ID / ZR reads and the PC programming mode |
| `databases.js` | the name files for the SD card: the lists, the file format, copying (as `tools/dmrdb.py`) |
| `menu.js` | made from `../menu.json` by `make_menu_js.py`: run it after changing that file |
| `0xd74-editor.html` | the whole editor in one file, made by `make_single.mjs` (`node editor/web/make_single.mjs`): run it after changing any of the above |

## Tests

```sh
node --test editor/web/test/*.mjs                      # the checks of editor/test_codeplug.py, ported
.venv/bin/python editor/web/test/gen_fixtures.py "$TMPDIR/editorjs/fixtures.json"
EDITORJS_FIXTURES="$TMPDIR/editorjs/fixtures.json" node --test editor/web/test/*.mjs
```

`gen_fixtures.py` records what `editor/codeplug.py`, the format reference, does with made-up codeplugs (and with `backups/editor/*.od74`, if
there are any); the Node tests replay it through the JavaScript and require the same bytes, values and messages. Keep
that file outside the repository: made from backups, it holds your callsign and IDs.
