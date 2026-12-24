#!/usr/bin/env python3
"""TH-D74 updater firmware extract / repack tool.

Based on DD4CR's analysis in https://github.com/cr/thd74 (GPL-3.0); this file is GPL-3.0 too.

  thd74fw.py extract  <updater.exe> <outdir>       decrypt sections to raw .bin + manifest.json
  thd74fw.py repack   <updater.exe> <indir> <out.exe>  re-encrypt (possibly modified) .bin into a new updater
  thd74fw.py selftest <updater.exe>                extract+repack in memory, require byte-identical exe

Repacking only rewrites existing records in place (same addresses, lengths, line layout), so the
.bin files must keep their size and only bytes covered by existing records can change.
"""
import json
import re
import struct
import sys
from binascii import unhexlify
from pathlib import Path

MARKER = b"TH-D74 Firmware Updater"

# name, permute_offset, end_offset, flash address (from DD4CR binary.py)
SECTIONS = [
    ("FIRMWARE", 0, 49, 0x00200000),
    ("IMAGE_DATA", 233, 49, 0x00600000),
    ("DATA_00E0", 52, 49, 0x00E00000),
    ("DATA_0100", 191, 49, 0x01000000),
    ("FONT_DATA", 79, 49, 0x01500000),
    ("CHECKBYTES", 9, 49, 0x00200062),
    ("FINAL_ZZZ", 131, 51, 0x00200040),
]


# ---------------------------------------------------------------- obfuscation

def z_ij(i, j):
    mj = 51 * (1 - 2 * (j % 2))
    bj = 212 + 56 * j + 10 * (j >> 1)
    return (mj * (i + bj)) % 256


def _keystream(n, i):
    i -= 11
    jd = 22 - n
    return [z_ij(i, j + jd) for j in range(n)]


def decrypt_line(line: str, i: int) -> str:
    odd = len(line) % 2 == 1
    data = unhexlify("0" + line if odd else line)
    z = _keystream(len(data), i)
    out = bytes(((z[j] - x) if j % 2 else (x - z[j])) % 256 for j, x in enumerate(data))
    return out.hex()[1:] if odd else out.hex()


def encrypt_line(plain: str, i: int, upper=True) -> str:
    odd = len(plain) % 2 == 1
    if odd:
        n = (len(plain) + 1) // 2
        z = _keystream(n, i)
        lo = int(plain[0], 16)
        # ciphertext's first byte has high nibble 0 (it was a lone hex digit); find the
        # unique plaintext high nibble that makes that true.
        for h in range(16):
            x0 = ((h << 4 | lo) + z[0]) % 256
            if x0 < 16:
                break
        else:
            raise ValueError("no nibble solution")
        y = bytes([h << 4 | lo]) + unhexlify(plain[1:])
    else:
        y = unhexlify(plain)
        z = _keystream(len(y), i)
    x = bytes(((z[j] - v) if j % 2 else (v + z[j])) % 256 for j, v in enumerate(y))
    s = x.hex()[1:] if odd else x.hex()
    return s.upper() if upper else s


# ---------------------------------------------------------------- container

def load_blob(exe: bytes):
    o = exe.index(MARKER) + len(MARKER) + 1
    n = struct.unpack("<L", exe[o:o + 4])[0]
    start = o + 4
    return start, n


def tokens(exe: bytes, start: int, n: int):
    """[(abs_offset, text)] for every whitespace-separated token in the blob."""
    text = exe[start:start + n]
    return [(start + m.start(), m.group().decode("ascii")) for m in re.finditer(rb"\S+", text)]


def split_blobs(toks):
    """Group non-$ tokens into flash blobs, as DD4CR's get_flash_blobs()."""
    blobs, blob = [], []
    for off, t in toks:
        if t.startswith("$"):
            continue
        if len(t) == 15 and len(blob) % 4097 == 0:
            blob.append((off, t))
        elif len(t) == 11:
            blob.append((off, t))
            blobs.append(blob)
            blob = []
        else:
            blob.append((off, t))
    if blob:
        raise ValueError(f"trailing unterminated blob of {len(blob)} lines")
    return blobs


def line_indices(blob, start_offset, end_offset):
    """The i parameter for each line (decrypt_blob logic)."""
    block, i, out = -1, 0, []
    for _, t in blob:
        if len(t) == 15:
            block += 1
            i = (171 * block + start_offset) % 256
        if len(t) == 11:
            i = (171 * block + start_offset + end_offset) % 256
        out.append(i)
        i += 1
    return out


def identify(blob):
    for name, perm, end, addr in SECTIONS:
        if "020000040000" in decrypt_line(blob[0][1], perm):
            return name, perm, end, addr
    return None


def parse_record(plain: str):
    # plain = pad nibble + Intel-HEX-like record: LL AAAA TT DATA CC
    ln = int(plain[1:3], 16)
    rec = unhexlify(plain[1:])
    if len(rec) != 5 + ln:
        raise ValueError(f"bad record length: {plain}")
    # residue is 0 for every record of the big sections; the tiny CHECKBYTES/FINAL_ZZZ
    # blobs have a few records whose checksum byte is off by a constant (Kenwood quirk).
    return plain[0], int(plain[3:7], 16), int(plain[7:9], 16), rec[4:4 + ln], sum(rec) % 256


def build_record(pad, noun, verb, payload, residue=0):
    body = bytes([len(payload), noun >> 8, noun & 255, verb]) + payload
    cs = (residue - sum(body)) % 256
    return pad + (body + bytes([cs])).hex().upper()


def decode_section(blob, perm, end, base, name_small=False):
    idx = line_indices(blob, perm, end)
    recs, block_addr = [], base
    for (off, t), i in zip(blob, idx):
        pad, noun, verb, payload, residue = parse_record(decrypt_line(t, i))
        if residue and name_small is False:
            raise ValueError(f"record checksum error at exe offset {off:#x}: {t}")
        if verb == 4:
            block_addr = int(payload.hex(), 16) * 65536 + base
            addr = None
        elif verb == 0:
            addr = block_addr + noun
        elif verb == 1:
            addr = None
        else:
            raise ValueError(f"unknown verb {verb}")
        recs.append(dict(off=off, tok=t, i=i, pad=pad, noun=noun, verb=verb, payload=payload, addr=addr,
                         residue=residue))
    return recs


def analyse(exe: bytes):
    start, n = load_blob(exe)
    toks = tokens(exe, start, n)
    out = []
    for k, blob in enumerate(split_blobs(toks)):
        ident = identify(blob)
        if ident is None:
            raise ValueError(f"blob {k} not identified")
        name, perm, end, base = ident
        recs = decode_section(blob, perm, end, base, name_small=name in ("CHECKBYTES", "FINAL_ZZZ"))
        data = [r for r in recs if r["verb"] == 0]
        lo = min(r["addr"] for r in data)
        hi = max(r["addr"] + len(r["payload"]) for r in data)
        img = bytearray(b"\xff" * (hi - lo))
        covered = 0
        for r in data:
            img[r["addr"] - lo:r["addr"] - lo + len(r["payload"])] = r["payload"]
            covered += len(r["payload"])
        out.append(dict(index=k, name=name, perm=perm, end=end, base=base, lo=lo, hi=hi,
                        covered=covered, recs=recs, img=img))
    return out, toks


def repack(exe: bytes, sections, images):
    """images: {name: bytes}. Returns new exe bytes."""
    new = bytearray(exe)
    for s in sections:
        img = images.get(s["name"], s["img"])
        if len(img) != len(s["img"]):
            raise ValueError(f"{s['name']}: size changed ({len(img)} != {len(s['img'])})")
        for r in s["recs"]:
            payload = r["payload"]
            if r["verb"] == 0:
                a = r["addr"] - s["lo"]
                payload = bytes(img[a:a + len(payload)])
                if payload == r["payload"]:
                    continue
            else:
                continue
            plain = build_record(r["pad"], r["noun"], r["verb"], payload, r["residue"])
            enc = encrypt_line(plain, r["i"], upper=r["tok"].isupper() or not r["tok"].islower())
            assert len(enc) == len(r["tok"])
            new[r["off"]:r["off"] + len(enc)] = enc.encode("ascii")
    return bytes(new)


# ---------------------------------------------------------------- commands

def cmd_extract(exe_path, outdir):
    exe = Path(exe_path).read_bytes()
    sections, toks = analyse(exe)
    outdir = Path(outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    manifest = []
    for s in sections:
        fn = f"{s['index']:02d}_{s['name']}_{s['lo']:08x}.bin"
        (outdir / fn).write_bytes(s["img"])
        manifest.append(dict(index=s["index"], name=s["name"], file=fn, flash_addr=hex(s["lo"]),
                             end_addr=hex(s["hi"]), size=s["hi"] - s["lo"], bytes_covered=s["covered"],
                             records=len(s["recs"])))
        print(f"[{s['index']}] {s['name']:<11} 0x{s['lo']:08x}-0x{s['hi']:08x} "
              f"size 0x{s['hi'] - s['lo']:x} covered {s['covered']} records {len(s['recs'])} -> {fn}")
    dollar = [t for _, t in toks if t.startswith("$")]
    (outdir / "dollar_lines.txt").write_text("\n".join(dollar) + "\n")
    (outdir / "manifest.json").write_text(json.dumps(dict(source=str(exe_path), sections=manifest), indent=2))
    print(f"{len(dollar)} '$' lines saved (not decoded)")


def cmd_repack(exe_path, indir, out_path):
    exe = Path(exe_path).read_bytes()
    sections, _ = analyse(exe)
    indir = Path(indir)
    m = json.loads((indir / "manifest.json").read_text())
    images = {e["name"]: (indir / e["file"]).read_bytes() for e in m["sections"]}
    new = repack(exe, sections, images)
    # verify by re-decoding
    s2, _ = analyse(new)
    for a in s2:
        if bytes(a["img"]) != images[a["name"]]:
            raise SystemExit(f"verify failed for {a['name']}")
    Path(out_path).write_bytes(new)
    diff = sum(1 for x, y in zip(exe, new) if x != y)
    print(f"wrote {out_path} ({diff} bytes differ from input exe); re-decode verified")


def cmd_selftest(exe_path):
    exe = Path(exe_path).read_bytes()
    sections, toks = analyse(exe)
    n_lines = 0
    for s in sections:
        for r in s["recs"]:
            plain = build_record(r["pad"], r["noun"], r["verb"], r["payload"], r["residue"])
            if encrypt_line(plain, r["i"]) != r["tok"].upper():
                raise SystemExit(f"line round-trip failed in {s['name']}: {r['tok']}")
            n_lines += 1
    print(f"line round-trip OK for {n_lines} records")
    # force full rewrite of every record, then compare whole exe
    new = bytearray(exe)
    for s in sections:
        for r in s["recs"]:
            enc = encrypt_line(build_record(r["pad"], r["noun"], r["verb"], r["payload"], r["residue"]), r["i"])
            if r["tok"].islower():
                enc = enc.lower()
            new[r["off"]:r["off"] + len(enc)] = enc.encode()
    print("full exe rebuild identical:", bytes(new) == exe)
    if bytes(new) != exe:
        raise SystemExit(1)


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["extract"] and len(a) == 3:
        cmd_extract(a[1], a[2])
    elif a[:1] == ["repack"] and len(a) == 4:
        cmd_repack(a[1], a[2], a[3])
    elif a[:1] == ["selftest"] and len(a) == 2:
        cmd_selftest(a[1])
    else:
        print(__doc__)
        sys.exit(2)
