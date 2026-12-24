#!/usr/bin/env python3
"""Writes editor/web/menu.js from editor/menu.json, so both editors share one table.

  python3 editor/web/make_menu_js.py
"""
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, '..', 'menu.json')
OUT = os.path.join(HERE, 'menu.js')

menu = json.load(open(SRC, encoding='utf-8'))
with open(OUT, 'w', encoding='utf-8') as f:
    f.write('// Made by make_menu_js.py from ../menu.json: do not edit here.\n')
    f.write('export default ' + json.dumps(menu, ensure_ascii=False, separators=(',', ':')) + ';\n')
print(f'{OUT}: {len(menu)} settings')
