#!/usr/bin/env python3
"""L1P conflict check for the DSP image (src/dsp/Makefile (image) runs it after the link).

The C674x L1P program cache is direct-mapped, 32 KB: two functions whose addresses meet modulo 32 KB evict each
other. When one calls the other inside a loop, every call misses (measured 2026-12-22: xombe's kern_error_at and
kern_line_fit ran 1.4x to 3x slower while they shared lines with __c6xabi_divf). This lists every call from a
function of the given objects (by default the vocoders') to a callee that shares L1P lines with it, and fails
(exit 1) when such a call sits inside a loop: between a label and a later branch back to it in the compiler's listing.
A call made once per function call only costs one miss and is listed as a note.

  l1p_check.py <dir with d74_hook.map and asm/*.asm> [object prefix ...]
"""
import os
import re
import sys

L1P = 0x8000


def sections(mapfile):
    sec = {}
    text = open(mapfile).read()
    for addr, size, obj, name in re.findall(
            r'^\s+([0-9a-f]{8})\s+([0-9a-f]{8})\s+(\S+)\s+(?::\s+\S+\s+)?\(\.text:(\S+)\)\s*$', text, re.M):
        sec[name] = (int(addr, 16), int(size, 16), obj)
    return sec


def overlap(a, b):
    (a0, an, _), (b0, bn, _) = a, b
    a0 %= L1P
    b0 %= L1P
    for shift in (0, L1P, -L1P):
        if a0 < b0 + shift + bn and b0 + shift < a0 + an:
            return True
    return False


def calls(asmdir):
    """{function: {callee: in_loop}}"""
    out = {}

    def finish(fn, cl, labels, back):
        if not fn:
            return
        loops = [(labels[t], j) for j, t in back if t in labels and labels[t] < j]
        d = out.setdefault(fn, {})
        for i, c in cl:
            d[c] = d.get(c, False) or any(a < i < b for a, b in loops)

    for f in os.listdir(asmdir):
        if not f.endswith('.asm'):
            continue
        fn, cl, labels, back = None, [], {}, []
        for i, line in enumerate(open(os.path.join(asmdir, f), errors='replace')):
            m = re.match(r';\* FUNCTION NAME: (\S+)', line)
            if m:
                finish(fn, cl, labels, back)
                fn, cl, labels, back = m.group(1), [], {}, []
                continue
            m = re.match(r'(\$C\$L\d+):', line)
            if m:
                labels[m.group(1)] = i
            m = re.search(r'BRANCH(?:CC)? OCCURS \{(\$C\$L\d+)\}', line)
            if m and not line.startswith(';*'):
                back.append((i, m.group(1)))
            m = re.search(r'CALL OCCURS \{(\S+?)\}', line) or \
                re.match(r'\s+(?:\[!?[AB]\d+\]\s+)?(?:CALLP|CALL|CALLNOP|BNOP|B)\s+\.S[12]X?\s+([A-Za-z_]\w*)', line)
            if m and fn and not re.fullmatch(r'[AB]\d+|IRP|NRP', m.group(1)) and not m.group(1).startswith('$C$'):
                cl.append((i, m.group(1)))   # (cl6x 8.x lists some calls only as the instruction)
        finish(fn, cl, labels, back)
    return out


def main():
    d = sys.argv[1]
    prefixes = tuple(sys.argv[2:]) or ('xo_', 'xe.obj', 'voc.obj', 'agc.obj', 'imbe', 'c2_')
    sec = sections(os.path.join(d, 'd74_hook.map'))
    bad = 0
    for fn, callees in sorted(calls(os.path.join(d, 'asm')).items()):
        if fn not in sec or not sec[fn][2].startswith(prefixes):
            continue
        for c, loop in sorted(callees.items()):
            if c != fn and c in sec and overlap(sec[fn], sec[c]):
                print('L1P %s: %s (%08x) calls %s (%08x), the same cache lines' %
                      ('ERROR, in a loop' if loop else 'note, not in a loop', fn, sec[fn][0], c, sec[c][0]))
                bad += loop
    if bad:
        print('L1P: %d call(s) in a loop share cache lines with the caller: inline the callee or move one of them'
              % bad)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
