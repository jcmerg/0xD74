#!/usr/bin/env python3
"""0xD74 patch files: our changes to Kenwood's V1.11 firmware, without Kenwood's code.

  od74patch.py make <stock dir> <built ARM image> <built DSP image> <out.patch>     (developers: make patch)

A patch rebuilds both images from the user's own stock segments. Everything that is Kenwood's is a "copy from stock"
instruction; only bytes of our own are stored. "make" refuses to write a file whose stored bytes still contain a piece
of stock firmware, and checks that the result is byte-identical to the built images.

Format: MAGIC, one JSON line (version, sha256 of stock and results), then a zlib stream with, for each image,
  u8 0, u32 source offset, u32 length   copy from source (stock FIRMWARE followed by stock DATA_00E0)
  u8 1, u32 length, bytes               our bytes
  u8 2, u8 value, u32 length            fill
  u8 255                                end of image
"""
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"OpenD74 patch 1\n"                # file-format magic: kept as is, so existing patch files stay readable
PARTS = ("FIRMWARE", "DATA_00E0")           # the order of the images, and of the stock segments in the source
W = 8                                       # shortest piece of stock that is copied instead of stored


def sha(b):
    return hashlib.sha256(b).hexdigest()


def read(path):
    """(info, payload) of a patch file."""
    d = Path(path).read_bytes()
    if not d.startswith(MAGIC):
        raise ValueError(f"{path} is not a 0xD74 patch")
    end = d.index(b"\n", len(MAGIC))
    return json.loads(d[len(MAGIC):end]), zlib.decompress(d[end + 1:])


def apply(path, stock):
    """Build both images from the stock segments {name: bytes}. Returns {name: image}."""
    info, p = read(path)
    for n in PARTS:
        if sha(stock[n]) != info["stock"][n]:
            raise ValueError(f"the stock {n} segment is not the one from TH-D74 V1.11")
    src = b"".join(stock[n] for n in PARTS)
    out, i = {}, 0
    for n in PARTS:
        img = bytearray()
        while p[i] != 255:
            if p[i] == 0:
                a, size = struct.unpack_from("<II", p, i + 1)
                img += src[a:a + size]
                i += 9
            elif p[i] == 1:
                size, = struct.unpack_from("<I", p, i + 1)
                img += p[i + 5:i + 5 + size]
                i += 5 + size
            elif p[i] == 2:
                v, size = struct.unpack_from("<BI", p, i + 1)
                img += bytes([v]) * size
                i += 6
            else:
                raise ValueError("damaged patch file")
        i += 1
        if sha(img) != info["result"][n]:
            raise ValueError(f"the finished {n} image is wrong (damaged patch file?)")
        out[n] = bytes(img)
    return out


def _plain(w):
    return len(set(w)) <= 2                 # fill patterns, not anyone's code


def _ops(new, base, src, idx):
    """Copy / store / fill instructions for one image; base = offset of its own stock segment in src."""
    ops, lit, i, n = [], bytearray(), 0, len(new)

    def flush():
        if lit:
            ops.append(struct.pack("<BI", 1, len(lit)) + bytes(lit))
            lit.clear()
    while i < n:
        size = 0
        while i + size < n and base + i + size < len(src) and src[base + i + size] == new[i + size]:
            size += 1
        a = base + i
        if size < W:
            q = idx.get(new[i:i + W])
            if q is not None:
                k = W
                while i + k < n and q + k < len(src) and src[q + k] == new[i + k]:
                    k += 1
                a, size = q, k
        run = 1
        while i + run < n and new[i + run] == new[i]:
            run += 1
        if run >= 16 and run >= size:
            flush()
            ops.append(struct.pack("<BBI", 2, new[i], run))
            i += run
        elif size >= W:
            flush()
            ops.append(struct.pack("<BII", 0, a, size))
            i += size
        else:
            lit.append(new[i])
            i += 1
    flush()
    return ops + [b"\xff"]


def make(stock, images, version, out):
    src = b"".join(stock[n] for n in PARTS)
    idx = {}
    for k in range(len(src) - W + 1):
        w = src[k:k + W]
        if not _plain(w):
            idx.setdefault(w, k)
    ops = _ops(images["FIRMWARE"], 0, src, idx) + _ops(images["DATA_00E0"], len(stock["FIRMWARE"]), src, idx)
    stored = 0
    for o in ops:
        if o[0] == 1:
            lit = o[5:]
            stored += len(lit)
            for k in range(len(lit) - W + 1):
                if lit[k:k + W] in idx:
                    raise SystemExit("a stored piece still contains stock firmware")
    info = dict(version=version, stock={n: sha(stock[n]) for n in PARTS}, result={n: sha(images[n]) for n in PARTS})
    Path(out).write_bytes(MAGIC + json.dumps(info).encode() + b"\n" + zlib.compress(b"".join(ops), 9))
    assert apply(out, stock) == images
    print(f"{out}: {version}, {stored:,} bytes of ours, {Path(out).stat().st_size:,} bytes compressed, no stock firmware inside")


def main():
    if len(sys.argv) != 6 or sys.argv[1] != "make":
        raise SystemExit(__doc__)
    d = Path(sys.argv[2])
    stock = {n: next(d.glob(f"*_{n}_*.bin")).read_bytes() for n in PARTS}
    fw, dsp = Path(sys.argv[3]).read_bytes(), Path(sys.argv[4]).read_bytes()
    make(stock, {"FIRMWARE": fw, "DATA_00E0": dsp}, fw[0xA0:0xAF].decode("ascii").strip(), sys.argv[5])


if __name__ == "__main__":
    main()
