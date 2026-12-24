#!/usr/bin/env python3
"""TH-D74 firmware-programming-mode client (Linux/macOS), built from DD4CR's
flash_update_protocol.md. GPL-3.0 (derives from cr/thd74; the segment checksum and the transfer settings follow
swiftraccoon/thd75-fw, GPL-3.0).

SAFETY MODEL
  * Default action is a DRY RUN: frames are built and printed, the serial port is
    never opened. Validate everything offline first.
  * Touching the radio requires --execute AND typing the confirmation phrase.
  * Writes to flash addresses below 0x00200000 (Boot Program + FldmLoader) are
    REFUSED unconditionally — that region is the recovery path.
  * The checksum algorithm for the 0x40 segment setup is not yet known. For a
    STOCK reflash we send the stored checksums (from a --checksums file produced
    by the $-script decode). For PATCHED data we cannot yet compute a valid
    checksum; use --probe to learn empirically whether it is even enforced.

Subcommands:
  selftest                      offline: validate XOR math + framing vs the doc
  detect        --port P        open P, report mode (PCRIG / FWPROG) — read only
  flash  --port P --sections D  flash extracted sections from dir D (needs --execute)
  probe  --port P --sections D  stock data + deliberately wrong 0x40 checksum on
                                ONE segment, to test if the field is verified (safe:
                                a rejected segment commits nothing)
"""
import argparse
import struct
import sys
import time
from pathlib import Path

ATTN = b"\xab\xab"
CONFIRM = "FLASH MY RADIO"
MIN_WRITE_ADDR = 0x00200000       # never write below this (boot + loader)
FLASH_BASE = 0x60000000           # segment memory address = flash_addr + this


# ----------------------------------------------------------------- XOR key math

def xor_key_from_magic(y: int, z: int) -> int:
    """k from the last two magic bytes (doc formula); 0 -> 0x74."""
    k = (((y + z + 72) & 120) - ((y + z) & 7)) % 128
    return k if k != 0 else 0x74


# ----------------------------------------------------------------- message codec

class Message:
    """ab ab [cmdlen:2 BE] [paylen:2 BE] [verb:2 BE] [nouns] [payload] [cksum:1]"""

    def __init__(self, verb=0, nouns=b"", payload=b"", key=0):
        self.verb = verb
        self.nouns = bytes(nouns)
        self.payload = bytes(payload)
        self.key = key

    def _body(self):
        cmdlen = (len(self.nouns) + 1) & 0xFFFF           # nouns + checksum byte
        paylen = len(self.payload) & 0xFFFF
        return struct.pack(">HHH", cmdlen, paylen, self.verb) + self.nouns + self.payload

    def frame(self):
        body = self._body()
        cksum = sum(body) % 256                            # sum over all after ab ab
        raw = ATTN + body + bytes([cksum])
        return bytes(b ^ self.key for b in raw) + b"\r\n"

    def hex(self):
        body = self._body()
        raw = ATTN + body + bytes([sum(body) % 256])
        return raw.hex(" ")

    @staticmethod
    def parse(line: bytes, key=None):
        line = line.rstrip(b"\r\n")
        if not line:
            return None
        if key is None:
            key = line[0] ^ 0xAB                            # first byte is enc(0xab)
        cl = bytes(b ^ key for b in line)
        if cl[0] != 0xAB or cl[1] != 0xAB:
            raise ValueError(f"bad attention bytes after de-xor: {cl[:4].hex()}")
        cmdlen, paylen, verb = struct.unpack(">HHH", cl[2:8])
        nouns = cl[8:8 + cmdlen - 1]
        payload = cl[8 + cmdlen - 1:8 + cmdlen - 1 + paylen]
        recv_cs = cl[8 + cmdlen - 1 + paylen]
        calc_cs = sum(cl[2:8 + cmdlen - 1 + paylen]) % 256
        return {"verb": verb, "nouns": nouns, "payload": payload,
                "cksum_ok": recv_cs == calc_cs, "key": key, "raw": cl}


# ----------------------------------------------------------------- segment model

SEGMENTS = [
    # name, section-file prefix, flash_addr, segment_id, version_off, version_len
    ("FIRMWARE",   "00_FIRMWARE",   0x00200000, 6, 0xA0, 0x0F),
    ("FONT",       "04_FONT_DATA",  0x01500000, 0, 0x00, 0x00),
    ("DATA_00E0",  "02_DATA_00E0",  0x00E00000, 0, 0x00, 0x00),
    ("DATA_0100",  "03_DATA_0100",  0x01000000, 0, 0x00, 0x00),
    ("IMAGE_DATA", "01_IMAGE_DATA", 0x00600000, 0, 0x00, 0x00),
]
DATA_PKT = 0x400


def sum16le(data: bytes) -> int:
    """The segment checksum ($CA): sum of 16-bit LE words mod 2^16."""
    total = 0
    for i in range(0, len(data) - 1, 2):
        total += data[i] | (data[i + 1] << 8)
    if len(data) % 2:
        total += data[-1]
    return total & 0xFFFF


def segment_ca(image: bytes, erase_span: int) -> int:
    """$CA = sum16le of the image padded with 0xFF to the erase span."""
    if erase_span > len(image):
        image = image + b"\xff" * (erase_span - len(image))
    return sum16le(image[:erase_span])


def checksum_field(cb: int, ca: int) -> bytes:
    """The 4-byte descriptor field = [$CB u16 LE][$CA u16 LE]."""
    return struct.pack("<HH", cb & 0xFFFF, ca & 0xFFFF)


def build_40_setup(mem_addr, data_len, seg_id, checksum4: bytes,
                   version_off=0, version_len=0, version_str=b"",
                   erase_len=None, cl=None):
    """Segment-setup nouns for verb 0x40 (field layout from the doc).

    erase_len ($EL) and cl ($CL) default to data_len (main segments); overlays
    pass 0 for both (no erase, skip VERIFY)."""
    if erase_len is None:
        erase_len = data_len
    if cl is None:
        cl = data_len
    n = b""
    n += struct.pack("<I", mem_addr)         # $SA
    n += struct.pack("<I", data_len)         # $DL
    n += struct.pack("<I", erase_len)        # $EL
    n += struct.pack("<I", 0)                # $TT lo
    n += struct.pack("<I", 0)                # $TT hi
    n += struct.pack("<I", 0x0F000000)       # $ET
    n += struct.pack("<I", seg_id)           # segment id / type
    n += checksum4                           # $CB (u16 LE) + $CA (u16 LE)
    n += struct.pack("<I", 0)                # $CS
    n += struct.pack("<I", cl)               # $CL (0 => skip verify)
    n += struct.pack("<I", 0x0000000A)       # $CT
    n += struct.pack("<I", version_off)      # $VS
    n += struct.pack("<I", version_len)      # $VL
    n += version_str                         # $VA
    return n


# ----------------------------------------------------------------- transport

class Radio:
    def __init__(self, port, baud=9600, timeout=0.3):
        import serial                                       # lazy: only when executing
        self.s = serial.Serial(port, baud, timeout=timeout)
        self.key = 0
        self._rx = b""                                      # persistent receive buffer

    def close(self):
        self.s.close()

    def detect_mode(self):
        self.s.reset_input_buffer(); self.s.reset_output_buffer()
        self.s.write(b"ID\r"); time.sleep(0.5)
        r = self.s.read(64)
        if not r:
            return "FWPROG"
        if r.startswith(b"ID "):
            return "PCRIG"
        return f"UNKNOWN:{r!r}"

    def enter_cleartext(self):
        self.s.write(b"FPROMOD")
        r = self.s.read(2)
        if r != b"\x16\x06":
            raise RuntimeError(f"FPROMOD not acked: {r!r}")
        self.key = 0

    def enter_encrypted(self, magic):
        """Encrypted programming mode. The vendor uses this (never cleartext):
        firmware data contains raw 0d0a which would break cleartext framing.
        k is derived from the last two magic bytes, and must be chosen so the
        XOR-transformed stream contains no spurious 0d0a (see choose_clean_magic)."""
        self.s.write(magic)
        r = self.s.read(2)
        if r != b"\x16\x06":
            raise RuntimeError(f"encrypted magic not acked: {r!r}")
        self.key = xor_key_from_magic(magic[-2], magic[-1])
        return self.key

    def send(self, msg: Message):
        msg.key = self.key
        self.s.write(msg.frame())

    def recv(self, tmax=5.0):
        """Read one framed response, keeping unconsumed bytes in self._rx."""
        end = time.time() + tmax
        while True:
            # try to parse a complete frame from the buffer
            while len(self._rx) >= 8:
                cl = bytes(b ^ self.key for b in self._rx[:8])
                if cl[0] != 0xAB or cl[1] != 0xAB:
                    self._rx = self._rx[1:]           # resync: drop a stray byte
                    continue
                cmdlen, paylen = struct.unpack(">HH", cl[2:6])
                need = 8 + cmdlen + paylen
                if len(self._rx) < need:
                    break                              # need more bytes
                frame = self._rx[:need]
                rest = self._rx[need:]
                if rest[:2] == b"\r\n":
                    rest = rest[2:]
                self._rx = rest
                return Message.parse(frame, key=self.key)
            if time.time() >= end:
                raise TimeoutError(f"no response (rx={self._rx.hex()})")
            # read only what's available (don't block for a fixed 64 bytes);
            # read(1) blocks minimally until the first byte, then drain the rest.
            want = self.s.in_waiting or 1
            data = self.s.read(want)
            if data:
                self._rx += data

    def expect_ok(self, tmax=10.0):
        """Wait through BUSY(0x11) for OK(0x06)."""
        end = time.time() + tmax
        while time.time() < end:
            m = self.recv()
            if m is None:
                continue
            if m["verb"] == 0x06:
                return m
            if m["verb"] == 0x11:
                continue
            return m
        raise TimeoutError("no OK")


# Known-good magics from the doc (prefix + "Thd74tw" + y + z), by resulting key.
DOC_MAGICS = [b"boThd74tw\x12\x1d", b"gdThd74tw\x10\x01", b"kpThd74tw\x0b\x30"]


def crlf_collisions(data: bytes, k: int) -> int:
    """How many places the XOR-transformed data would emit a spurious 0d0a."""
    return data.count(bytes([0x0D ^ k, 0x0A ^ k]))


class KeyClash(RuntimeError):
    pass


def choose_clean_magic(data: bytes):
    """Pick a magic whose key makes the transmitted stream free of spurious 0d0a. Only the three documented magics:
    the loader also acknowledges other ones (e.g. key 0x50 from y=0, z=8) but then ignores every command (seen
    2026-12-18: hello acked, 0x30 silent, nothing erased)."""
    for m in DOC_MAGICS:
        k = xor_key_from_magic(m[-2], m[-1])
        if crlf_collisions(data, k) == 0:
            return m, k
    raise KeyClash("this image cannot be sent: it contains a byte pair that clashes with each of the three "
                   "known programming keys (" + ", ".join(
                       f"{xor_key_from_magic(m[-2], m[-1]):#04x}: {crlf_collisions(data, xor_key_from_magic(m[-2], m[-1]))}"
                       for m in DOC_MAGICS) + "). Developers: change our code slightly and rebuild")


def cmd_keycheck(a):
    """Build check: every image must be sendable with a documented key."""
    bad = 0
    for path in a.images:
        try:
            m, k = choose_clean_magic(open(path, "rb").read())
            print(f"{path}: programming key {k:#04x}")
        except KeyClash as e:
            print(f"{path}: {e}")
            bad = 1
    return bad


# ----------------------------------------------------------------- selftest

def selftest():
    ok = True
    # XOR key derivation vs doc examples
    for y, z, want in [(0x12, 0x1D, 0x69), (0x10, 0x01, 0x57), (0x0B, 0x30, 0x7D)]:
        got = xor_key_from_magic(y, z)
        flag = "ok" if got == want else "FAIL"
        ok &= got == want
        print(f"  xor_key({y:#04x},{z:#04x}) = {got:#04x} want {want:#04x}  {flag}")
    # framing vs documented cleartext frames (key=0)
    cases = [
        (Message(0x30, nouns=b"\x00"), "ab ab 00 02 00 00 00 30 00 32"),
        (Message(0xA0), "ab ab 00 01 00 00 00 a0 a1"),
        (Message(0x31), "ab ab 00 01 00 00 00 31 32"),
        (Message(0x33, nouns=b"\x0a\x00"), "ab ab 00 03 00 00 00 33 0a 00 40"),
        (Message(0x42), "ab ab 00 01 00 00 00 42 43"),
        (Message(0x45), "ab ab 00 01 00 00 00 45 46"),
    ]
    for m, want in cases:
        got = m.hex()
        flag = "ok" if got == want else "FAIL"
        ok &= got == want
        print(f"  frame {m.verb:#04x}: {got}  {flag}")
    # 0x43 data packet header shape
    dp = Message(0x43, nouns=struct.pack("<I", 0) + struct.pack("<I", DATA_PKT),
                 payload=b"\x00" * DATA_PKT)
    hdr = dp.hex().split(" ")[:8]
    want_hdr = "ab ab 00 09 04 00 00 43".split(" ")
    flag = "ok" if hdr == want_hdr else "FAIL"
    ok &= hdr == want_hdr
    print(f"  frame 0x43 header: {' '.join(hdr)}  {flag}")
    # round-trip parse of an encrypted frame (key 0x69)
    m = Message(0x30, nouns=b"\x00", key=0x69)
    p = Message.parse(m.frame())
    flag = "ok" if p and p["verb"] == 0x30 and p["cksum_ok"] else "FAIL"
    ok &= flag == "ok"
    print(f"  parse enc(key=0x69) -> verb {p['verb']:#04x} cksum_ok={p['cksum_ok']}  {flag}")
    print("SELFTEST", "PASS" if ok else "FAIL")
    return 0 if ok else 1


# ----------------------------------------------------------------- flashing

def load_sections(d: Path):
    out = {}
    for name, prefix, addr, sid, voff, vlen in SEGMENTS:
        hits = list(d.glob(f"{prefix}_*.bin"))
        if hits:
            out[name] = (hits[0].read_bytes(), addr, sid, voff, vlen)
    return out


def plan_segment(name, data, addr, seg_id, voff, vlen, checksum4):
    mem = addr + FLASH_BASE
    if addr < MIN_WRITE_ADDR:
        raise SystemExit(f"REFUSED: {name} target {addr:#x} is below {MIN_WRITE_ADDR:#x}")
    vstr = data[voff:voff + vlen] if vlen else b""
    frames = []
    frames.append(("setup", Message(0x40, nouns=build_40_setup(
        mem, len(data), seg_id, checksum4, voff, vlen, vstr))))
    frames.append(("pre", Message(0x42)))
    for off in range(0, len(data), DATA_PKT):
        chunk = data[off:off + DATA_PKT]
        frames.append(("data", Message(0x43,
            nouns=struct.pack("<I", off) + struct.pack("<I", len(chunk)), payload=chunk)))
    frames.append(("done", Message(0x45)))
    return frames


def cmd_flash(args, probe=False):
    secs = load_sections(Path(args.sections))
    if not secs:
        raise SystemExit(f"no section .bin files in {args.sections}")
    cks = {}
    if args.checksums:
        for line in Path(args.checksums).read_text().splitlines():
            if line.strip() and not line.startswith("#"):
                seg, hx = line.split()
                cks[seg] = bytes.fromhex(hx)

    print(f"{'PROBE' if probe else 'FLASH'} plan from {args.sections}:")
    total = 0
    for name, (data, addr, sid, voff, vlen) in secs.items():
        c4 = cks.get(name, b"\x00\x00\x00\x00")
        if probe and name == "FIRMWARE":
            c4 = bytes((b ^ 0xFF) for b in c4)             # deliberately wrong
        frames = plan_segment(name, data, addr, sid, voff, vlen, c4)
        total += len(frames)
        print(f"  {name}: {addr:#010x} size {len(data):#x} checksum {c4.hex()} "
              f"-> {len(frames)} frames")
        print(f"     setup: {frames[0][1].hex()[:80]}...")
    print(f"total frames: {total}")

    if not args.execute:
        print("\nDRY RUN — nothing sent. Re-run with --execute to touch the radio.")
        return 0
    if input(f'\nType "{CONFIRM}" to proceed: ').strip() != CONFIRM:
        print("aborted."); return 1

    r = Radio(args.port)
    mode = r.detect_mode()
    if mode != "FWPROG":
        raise SystemExit(f"radio not in FWPROG mode (got {mode}); boot with ON+PTT+1")
    r.enter_cleartext()
    r.send(Message(0x30, nouns=b"\x00")); r.expect_ok()
    r.send(Message(0xA0)); r.expect_ok()
    for name, (data, addr, sid, voff, vlen) in secs.items():
        c4 = cks.get(name, b"\x00\x00\x00\x00")
        if probe and name == "FIRMWARE":
            c4 = bytes((b ^ 0xFF) for b in c4)
        print(f"  {name} ...", flush=True)
        for kind, m in plan_segment(name, data, addr, sid, voff, vlen, c4):
            r.send(m)
            if kind == "setup":
                ans = r.recv()
                print(f"    0x40 setup -> verb {ans['verb']:#04x} nouns {ans['nouns'].hex()}")
                if probe:
                    print("    (probe) stopping before committing. Segment NOT finalized.")
                    r.close(); return 0
            elif kind in ("pre", "done"):
                r.expect_ok()
    print("segments sent. NOT sending 0x50 commit automatically — review output first.")
    r.close()
    return 0


def cmd_detect(args):
    r = Radio(args.port)
    print("mode:", r.detect_mode())
    r.close(); return 0


ZZZ_BYTES = b"ZZzo..(-_- ) EX-4420 2013-04-01\x00"   # FINAL_ZZZ, constant across versions


def _send_chunks(r, data, chunk=256, progress=None):
    """Stream via 0x43 SEND_CHUNK in ack-each-packet mode: wait for the radio's
    ACK (through BUSY) after every chunk. This is the flow control that works."""
    for off in range(0, len(data), chunk):
        c = data[off:off + chunk]
        r.send(Message(0x43, nouns=struct.pack("<I", off) + struct.pack("<I", len(c)), payload=c))
        m = r.expect_ok(tmax=15)                 # ACK per chunk (through BUSY)
        if m["verb"] not in (0x06, 0x11):
            return m                             # NAK/reject
        if progress:
            progress(off + len(c))
    return None


def _overlay_43(r, addr_off, data):
    """0x43 for a tiny overlay: data carried in the nouns, empty payload."""
    nouns = struct.pack("<I", 0) + struct.pack("<I", len(data)) + data
    r.send(Message(0x43, nouns=nouns))


# ---------------------------------------------------------------- user-facing progress / report
def _fmt_t(sec):
    sec = int(sec + 0.5)
    return f"{sec // 60}:{sec % 60:02d}"


class Progress:
    """Write-phase progress: a live bar on a terminal, a line per 10 % otherwise (logs, pipes)."""
    def __init__(self, total, width=30):
        self.total, self.width, self.t0 = total, width, time.monotonic()
        self.tty = sys.stdout.isatty()
        self.next_pct = 10

    def __call__(self, done):
        el = time.monotonic() - self.t0
        rate = done / el if el > 0 else 0
        eta = (self.total - done) / rate if rate > 0 else 0
        pct = 100.0 * done / self.total
        if self.tty:
            fill = int(self.width * done / self.total)
            bar = "\u2588" * fill + "\u2591" * (self.width - fill)
            sys.stdout.write(f"\r      {bar} {pct:5.1f}%  {done // 1024:5d}/{self.total // 1024} KB  "
                             f"{rate / 1024:4.1f} KB/s  ETA {_fmt_t(eta)} ")
            if done >= self.total:
                sys.stdout.write("\n")
            sys.stdout.flush()
        elif pct >= self.next_pct or done >= self.total:
            print(f"      {pct:3.0f}%  {done // 1024}/{self.total // 1024} KB  {rate / 1024:.1f} KB/s  "
                  f"elapsed {_fmt_t(el)}  ETA {_fmt_t(eta)}", flush=True)
            while self.next_pct <= pct:
                self.next_pct += 10


STEPS = 5


def _step(n, text):
    print(f"[{n}/{STEPS}] {text}", flush=True)


def _report(ok, what, path, data, ca, t0, detail, next_step):
    import hashlib
    bar = "=" * 64
    print("\n" + bar)
    if ok:
        print(f"  \u2714 FLASH COMPLETE \u2014 {what}")
    else:
        print(f"  \u2718 FLASH FAILED \u2014 {what}")
    print(bar)
    print(f"  file      {path}  ({len(data):,} bytes, sha256 {hashlib.sha256(data).hexdigest()[:16]})")
    print(f"  checksum  $CA = {ca:#06x}")
    for k, v in detail:
        print(f"  {k:<9} {v}")
    print(f"  time      {_fmt_t(time.monotonic() - t0)}")
    print(f"  next      {next_step}")
    print(bar)


def _open_session(r, tries=3):
    """First commands after the hello, before anything is erased. The loader answers 0x30 only until it has accepted
    it and silently ignores repeats, so resending is safe. If every try is silent the reply may have been the part
    that was lost: 0xA0 is answered only once 0x30 was accepted, so it decides."""
    for i in range(tries):
        r.send(Message(0x30, nouns=b"\x00"))
        try:
            r.expect_ok()
            break
        except TimeoutError:
            if i + 1 < tries:
                print("      no answer, trying again", flush=True)
    r.send(Message(0xA0)); r.expect_ok()


def _flash_sequence(args, what, path, data, setup, cb_bytes, cb_setup, zz_setup, magic, label):
    """Shared programming sequence (FIRMWARE or a data segment): handshake, erase, stream, verify $CA,
    CHECKBYTES + FINAL_ZZZ overlays, COMPLETE_UPDATE. The bytes on the wire are those of the original
    flashstock/flashseg sequences; only the console output differs."""
    brief = getattr(args, "brief", False)               # install.py: progress bar only, errors as exceptions
    say = (lambda *a, **k: None) if brief else print
    step = (lambda *a: None) if brief else _step
    t0 = time.monotonic()
    ca = segment_ca(data, len(data))
    detail = []

    def fail(where, why, advice):
        if brief:
            r.close()
            raise RuntimeError(why)
        _report(False, what, path, data, ca, t0, detail + [("failed at", where), ("reason", why)], advice)
        r.close()
        return 2

    if not brief and not sys.stdin.isatty():
        print()                                         # piped confirmation: end the prompt line
    step(1, "Connecting to the radio (programming mode)")
    r = Radio(args.port)
    if r.detect_mode() != "FWPROG":
        raise SystemExit("not in FWPROG mode (boot ON+PTT+1)")
    try:
        k = r.enter_encrypted(magic)
        _open_session(r)
        r.send(Message(0x31)); r.recv()                 # info
    except (RuntimeError, TimeoutError) as e:
        r.close()
        if brief:
            raise RuntimeError(f"the radio did not complete the connection ({e}). Nothing was erased.")
        raise SystemExit(f"\nThe radio did not complete the connection ({e}).\n"
                         "Nothing was erased or written. Turn the radio fully off, hold PTT + 1 while turning it on,\n"
                         "and run the same command again. Programming mode accepts one connection per power-on.")
    r.send(Message(0x33, nouns=b"\x0a\x01")); r.expect_ok()   # ack-each-packet mode (flow control)
    # NOTE: deliberately NOT sending 0x33 BAUD_AND_ACK. On USB CDC it requests a
    # baud switch (set_baud); without matching it the data phase garbles.
    say(f"      connected (encrypted link, key {k:#04x}, per-chunk acknowledge)")

    step(2, f"Erasing {label} ({len(data) // 1024} KB)")
    r.send(setup); m = r.recv()
    r.send(Message(0x42)); r.expect_ok(tmax=40)         # erase
    say("      erased")

    step(3, f"Writing {label}")
    tw = time.monotonic()
    nak = _send_chunks(r, data, chunk=args.chunk, progress=Progress(len(data)))
    if nak:
        return fail("3/5 writing", f"radio rejected a chunk (verb {nak['verb']:#04x} nouns {nak['nouns'].hex()})",
                    f"The {label} region is erased or partial. Re-enter programming mode (PTT+1) and flash again, "
                    f"or flash the last known-good image.")
    tw = time.monotonic() - tw
    detail.append(("written", f"{len(data) // 1024} KB in {_fmt_t(tw)} ({len(data) / 1024 / max(tw, 1e-3):.1f} KB/s)"))

    step(4, "Verifying (the radio recomputes the checksum over flash)")
    r.send(Message(0x45))
    m = r.recv(tmax=30)
    if not (m["verb"] == 0x46 and m["nouns"][:1] == b"\x00"):
        return fail("4/5 verify", f"radio reported a checksum mismatch (0x46 nouns {m['nouns'].hex()})",
                    f"Nothing was committed. Re-enter programming mode (PTT+1) and flash again, or flash the "
                    f"last known-good image.")
    say(f"      OK: the radio's checksum matches ($CA {ca:#06x})")
    detail.append(("verified", "radio confirmed the checksum of the written data"))

    def read_opt(tmax=8.0):
        try:
            return r.recv(tmax=tmax)
        except TimeoutError:
            return None

    step(5, "Finalizing (boot markers + complete)")
    r.send(cb_setup); r.recv()
    _overlay_43(r, 0x62, cb_bytes)
    m1 = read_opt()
    r.send(zz_setup); r.recv()
    _overlay_43(r, 0x40, ZZZ_BYTES)
    m2 = read_opt()
    r.send(Message(0x50, nouns=cb_bytes))
    m3 = read_opt(20)
    marks = "acknowledged" if (m1 and m2 and m1["verb"] == 0x06 and m2["verb"] == 0x06) else \
        f"replies {m1 and hex(m1['verb'])} / {m2 and hex(m2['verb'])}"
    done = "acknowledged" if (m3 and m3["verb"] == 0x06) else \
        ("no reply (the radio may already show Completed)" if not m3 else f"reply {m3['verb']:#04x}")
    say(f"      boot markers {marks}; update complete {done}")
    detail.append(("finalized", f"boot markers {marks}; complete {done}"))
    r.close()
    if brief:
        return 0
    _report(True, what, path, data, ca, t0, detail,
            "Power-cycle the radio (turn it off and on normally). It stays in programming mode until then.")
    return 0


def cmd_flashstock(args):
    """Full bootable flash of a FIRMWARE image: firmware segment (verified $CA) +
    CHECKBYTES + FINAL_ZZZ overlays ($CL=0) + COMPLETE_UPDATE. Correct checksums
    computed via sum16le. Staged: aborts if the firmware segment is rejected."""
    fw = Path(args.firmware).read_bytes()
    assert len(fw) == FW_ERASE, f"firmware size {len(fw):#x} != {FW_ERASE:#x}"
    cb_bytes = bytes.fromhex(args.checkbytes)            # e.g. "15bc"
    vstr = fw[FW_VOFF:FW_VOFF + FW_VLEN]
    ca = segment_ca(fw, FW_ERASE)
    fw_field = checksum_field(0xFFFF, ca)
    cb_field = checksum_field(sum16le(cb_bytes), sum16le(cb_bytes))
    zz_field = checksum_field(sum16le(ZZZ_BYTES), sum16le(ZZZ_BYTES))

    fw_setup = Message(0x40, nouns=build_40_setup(FW_ADDR, FW_ERASE, FW_SEGID, fw_field,
                       FW_VOFF, FW_VLEN, vstr))
    cb_setup = Message(0x40, nouns=build_40_setup(0x60200062, len(cb_bytes), 0, cb_field,
                       erase_len=0, cl=0))
    zz_setup = Message(0x40, nouns=build_40_setup(0x60200040, len(ZZZ_BYTES), 0, zz_field,
                       erase_len=0, cl=0))
    say = (lambda *a: None) if getattr(args, "brief", False) else print
    say(f"ARM firmware (FIRMWARE segment): {args.firmware}")
    say(f"  {len(fw):,} bytes, version field {vstr.decode('latin1', 'replace').strip(chr(0) + ' ')!r}, "
          f"$CA {ca:#06x}, CHECKBYTES {cb_bytes.hex()}")

    if not args.execute:
        print("\nDRY RUN \u2014 nothing sent. Add --execute to flash.")
        return 0
    if not getattr(args, "brief", False) and input(f'\nType "{CONFIRM}" to flash: ').strip() != CONFIRM:
        print("aborted."); return 1
    magic, kk = choose_clean_magic(fw)
    return _flash_sequence(args, "ARM firmware (FIRMWARE segment)", args.firmware, fw, fw_setup, cb_bytes,
                           cb_setup, zz_setup, magic, "firmware")


SEG_LABELS = {"DATA_00E0": "DSP image (DATA_00E0)", "IMAGE_DATA": "image data (IMAGE_DATA)", "FONT": "font data (FONT)",
              "DATA_0100": "data segment DATA_0100"}


def cmd_flashseg(args):
    """Flash ONE non-firmware data segment (e.g. DATA_00E0 = DSP image) using the
    same proven sequence as flashstock: segment (erase+stream+verify $CA) then
    CHECKBYTES + FINAL_ZZZ overlays and COMPLETE_UPDATE."""
    seg = {s[0]: s for s in SEGMENTS}.get(args.segment)
    if seg is None or seg[0] == "FIRMWARE":
        raise SystemExit(f"--segment must be one of {[s[0] for s in SEGMENTS if s[0] != 'FIRMWARE']}"
                         " (use flashstock for FIRMWARE)")
    name, _, flash_addr, segid, voff, vlen = seg
    data = Path(args.image).read_bytes()
    sizes = {"DATA_00E0": 0x100000}
    if name in sizes and len(data) != sizes[name]:
        raise SystemExit(f"{name} image must be {sizes[name]:#x} bytes, got {len(data):#x}")
    mem_addr = 0x60000000 | flash_addr
    if mem_addr < 0x60200000:
        raise SystemExit("refusing to write below flash 0x200000 (boot/recovery area)")
    cb_bytes = bytes.fromhex(args.checkbytes)
    ca = segment_ca(data, len(data))
    seg_field = checksum_field(0xFFFF, ca)
    cb_field = checksum_field(sum16le(cb_bytes), sum16le(cb_bytes))
    zz_field = checksum_field(sum16le(ZZZ_BYTES), sum16le(ZZZ_BYTES))
    seg_setup = Message(0x40, nouns=build_40_setup(mem_addr, len(data), segid, seg_field, voff, vlen, b""))
    cb_setup = Message(0x40, nouns=build_40_setup(0x60200062, len(cb_bytes), 0, cb_field, erase_len=0, cl=0))
    zz_setup = Message(0x40, nouns=build_40_setup(0x60200040, len(ZZZ_BYTES), 0, zz_field, erase_len=0, cl=0))
    what = SEG_LABELS.get(name, name)
    say = (lambda *a: None) if getattr(args, "brief", False) else print
    say(f"{what}: {args.image}")
    say(f"  {len(data):,} bytes to flash {mem_addr:#010x}, segment id {segid}, $CA {ca:#06x}")
    if not args.execute:
        print("\nDRY RUN \u2014 nothing sent. Add --execute to flash.")
        return 0
    if not getattr(args, "brief", False) and input(f'\nType "{CONFIRM}" to flash: ').strip() != CONFIRM:
        print("aborted."); return 1
    magic, k = choose_clean_magic(data)
    return _flash_sequence(args, what, args.image, data, seg_setup, cb_bytes, cb_setup, zz_setup, magic,
                           what.split(" (")[0])


# V1.11 firmware segment parameters (addr, xfer, segid, version field)
FW_ADDR = 0x60200000
FW_XFER = 0x280000
FW_SEGID = 6
FW_VOFF = 0xA0
FW_VLEN = 0x0F
FW_ERASE = 0x280000


def cmd_diag(args):
    """Instrumented: handshake + erase + send the first N chunks ONE AT A TIME,
    logging the radio's raw reply after each. Reveals the ack cadence / first NAK."""
    fw = Path(args.firmware).read_bytes()
    chunk = args.chunk
    nshow = args.n
    r = Radio(args.port)
    if r.detect_mode() != "FWPROG":
        raise SystemExit("not in FWPROG mode")
    magic, kk = choose_clean_magic(fw)
    r.enter_encrypted(magic)
    print(f"encrypted key={kk:#04x}")
    r.send(Message(0x30, nouns=b"\x00")); print("0x30:", r.expect_ok()["verb"])
    r.send(Message(0xA0)); print("0xA0:", r.expect_ok()["verb"])
    r.send(Message(0x31)); print("0x31 info:", r.recv()["nouns"].hex())
    ca = segment_ca(fw, FW_ERASE)
    r.send(Message(0x40, nouns=build_40_setup(FW_ADDR, FW_ERASE, FW_SEGID,
            checksum_field(0xFFFF, ca), FW_VOFF, FW_VLEN, fw[FW_VOFF:FW_VOFF + FW_VLEN])))
    m = r.recv(); print(f"0x41: verb={m['verb']:#04x} nouns={m['nouns'].hex()}")
    if args.ackmode is not None:
        payload = bytes.fromhex(args.ackmode)
        r.send(Message(0x33, nouns=payload))
        try:
            print(f"0x33 {payload.hex()} ack:", r.expect_ok(tmax=3)["verb"])
        except TimeoutError as e:
            print(f"0x33 {payload.hex()}: no ack ({e})")
    print("0x42 erase...")
    r.send(Message(0x42))
    m = r.expect_ok(tmax=40); print(f"  erase done: verb={m['verb']:#04x}")
    print(f"sending first {nshow} chunks of {chunk}B, reading after each (ackmode={args.ackmode}):")
    for i in range(nshow):
        off = i * chunk
        c = fw[off:off + chunk]
        r.send(Message(0x43, nouns=struct.pack("<I", off) + struct.pack("<I", len(c)), payload=c))
        time.sleep(0.1)
        waiting = r.s.in_waiting
        try:
            m = r.recv(tmax=1.5)
            print(f"  chunk {i} (off {off:#x}): reply verb={m['verb']:#04x} "
                  f"nouns={m['nouns'].hex()} (had {waiting} bytes waiting)")
        except TimeoutError as e:
            print(f"  chunk {i} (off {off:#x}): NO reply ({e})")
    r.close(); return 0


def cmd_probe(args):
    """Firmware-segment checksum probe, staged.
    Stage 1 (default, NO ERASE): setup with a WRONG checksum, read 0x41.
    Stage 2 (--erase): also 0x42 + data + 0x45, to test post-data verification.
                       THIS ERASES the firmware block."""
    fw = Path(args.firmware).read_bytes()
    assert len(fw) == FW_XFER, f"firmware size {len(fw):#x} != {FW_XFER:#x}"
    vstr = fw[FW_VOFF:FW_VOFF + FW_VLEN]
    print(f"firmware version string in image: {vstr!r}")

    ca = segment_ca(fw, FW_ERASE)                 # $CA = sum16le(image padded to erase span)
    good = checksum_field(0xFFFF, ca)             # $CB=0xFFFF wildcard, $CA=sum16le
    wrong = checksum_field(0xFFFF, ca ^ 0x0001)   # flip 1 bit of $CA: clearly wrong
    cks = good if args.correct else wrong
    print(f"$CA = sum16le = {ca:#06x}; field (CB=ffff,CA) = {good.hex()}")
    print(f"using checksum field: {cks.hex()}  ({'CORRECT' if args.correct else 'WRONG (CA bit flipped)'})")

    # optionally spoof a higher version to force 'update required' if the radio gates on version
    if args.force_version:
        vstr = b"V1.99.000".ljust(FW_VLEN, b" ")[:FW_VLEN]
        print(f"forcing version string: {vstr!r}")

    nouns = build_40_setup(FW_ADDR, FW_XFER, FW_SEGID, cks, FW_VOFF, FW_VLEN, vstr)
    setup = Message(0x40, nouns=nouns)
    print(f"setup frame (first 40B): {setup.hex()[:120]}...")

    if not args.execute:
        print("\nDRY RUN — nothing sent. Add --execute to run Stage 1 (no erase).")
        return 0

    r = Radio(args.port)
    if r.detect_mode() != "FWPROG":
        raise SystemExit("not in FWPROG mode (boot ON+PTT+1)")
    r.enter_cleartext()
    print("-> handshake"); r.send(Message(0x30, nouns=b"\x00")); r.expect_ok()
    r.send(Message(0xA0)); r.expect_ok()
    print(f"-> 0x40 firmware setup (checksum {cks.hex()})  [NO ERASE YET]")
    r.send(setup)
    m = r.recv()
    print(f"   <- 0x41 verb={m['verb']:#04x} nouns={m['nouns'].hex()} cksum_ok={m['cksum_ok']}")
    print("   interpretation: 0x41 nouns[0]: 01=update-required(proceed), 00=version-match")

    if not args.erase:
        print("\nSTAGE 1 COMPLETE — no 0x42 sent, firmware NOT erased. Radio untouched.")
        print("If you want to test post-data verification, re-run with --erase (DESTRUCTIVE).")
        r.close(); return 0

    # Stage 2: ERASES the block
    print("\n-> 0x42 (triggers erase; expect BUSY then OK) [DESTRUCTIVE FROM HERE]")
    r.send(Message(0x42)); r.expect_ok(tmax=30)
    print("   erase done; streaming firmware data (continuous, USB-paced)...")
    npkt = (len(fw) + DATA_PKT - 1) // DATA_PKT
    for i, off in enumerate(range(0, len(fw), DATA_PKT)):
        chunk = fw[off:off + DATA_PKT]
        r.send(Message(0x43, nouns=struct.pack("<I", off) + struct.pack("<I", len(chunk)), payload=chunk))
        # opportunistic, NON-blocking scan for an error verb (don't block on BUSY — USB paces us)
        if r.s.in_waiting:
            raw = r.s.read(r.s.in_waiting)
            for ln in raw.split(b"\r\n"):
                if len(ln) >= 8:
                    try:
                        m = Message.parse(ln, key=0)
                    except Exception:
                        continue
                    if m and m["verb"] not in (0x06, 0x11):
                        print(f"   !! packet ~{i}: verb {m['verb']:#04x} nouns={m['nouns'].hex()} — REJECT (radio error)")
                        r.close(); return 2
        if i % 256 == 0:
            print(f"   ...{i}/{npkt} packets", flush=True)
    print(f"   ...{npkt}/{npkt} packets sent")
    time.sleep(1.0)
    if r.s.in_waiting:                              # report anything the radio said during/after data
        print("   trailing bytes:", r.s.read(r.s.in_waiting).hex())
    print("-> 0x45 (segment done)")
    r.send(Message(0x45))
    try:
        m = r.recv(tmax=20)
        print(f"   <- 0x46 verb={m['verb']:#04x} nouns={m['nouns'].hex()} cksum_ok={m['cksum_ok']}")
        if m["verb"] == 0x46 and m["nouns"][:1] == b"\x00":
            print("\nVERDICT: segment ACCEPTED (0x46 nouns=00).")
            print("  with CORRECT checksum -> write path works.")
            print("  with WRONG checksum   -> checksum NOT enforced (patching unblocked).")
        else:
            print("\nVERDICT: segment REJECTED -> data-integrity/checksum IS enforced.")
    except TimeoutError as e:
        print(f"   <- no 0x46 ({e}); radio likely displayed an error and halted.")
        print("\nVERDICT: REJECTED -> data-integrity/checksum IS enforced.")
    print("NOTE: firmware block is written but NOT committed (no 0x50). Recover via Windows or re-flash.")
    r.close(); return 0


def cmd_handshake(args):
    """SAFE: cleartext entry + info read. Sends NOTHING past 0x31; never a 0x40
    segment setup, so no erase can occur."""
    r = Radio(args.port)
    mode = r.detect_mode()
    print("mode:", mode)
    if mode != "FWPROG":
        raise SystemExit("not in FWPROG mode (boot ON+PTT+1)")
    print("-> FPROMOD (enter cleartext mode)")
    r.enter_cleartext()
    print("   acked (0x16 0x06), xor key = 0")
    print("-> 0x30 (enter PROGRAM state; no erase)")
    r.send(Message(0x30, nouns=b"\x00")); m = r.expect_ok()
    print(f"   <- verb {m['verb']:#04x} (OK)")
    print("-> 0xA0")
    r.send(Message(0xA0)); m = r.expect_ok()
    print(f"   <- verb {m['verb']:#04x} (OK)")
    print("-> 0x31 (info query)")
    r.send(Message(0x31)); m = r.recv()
    print(f"   <- verb {m['verb']:#04x} nouns={m['nouns'].hex()} "
          f"payload={m['payload'].hex()} cksum_ok={m['cksum_ok']}")
    print("STOP: not sending 0x33/0x40. No segment setup, nothing erased.")
    r.close(); return 0


def main():
    ap = argparse.ArgumentParser(description="TH-D74 FWPROG client (safe by default)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("selftest")
    d = sub.add_parser("detect"); d.add_argument("--port", required=True)
    h = sub.add_parser("handshake"); h.add_argument("--port", required=True)
    fp = sub.add_parser("flash")
    fp.add_argument("--port")
    fp.add_argument("--sections", required=True)
    fp.add_argument("--checksums")
    fp.add_argument("--execute", action="store_true")
    pp = sub.add_parser("probe")
    pp.add_argument("--port")
    pp.add_argument("--firmware", required=True, help="V1.11 FIRMWARE .bin (0x280000 bytes)")
    pp.add_argument("--execute", action="store_true", help="run Stage 1 (no erase)")
    pp.add_argument("--erase", action="store_true", help="Stage 2: erase+write (DESTRUCTIVE)")
    pp.add_argument("--correct", action="store_true", help="use the correct checksum instead of wrong")
    pp.add_argument("--force-version", action="store_true", help="spoof V1.99 to force update-required")
    fs = sub.add_parser("flashstock")
    fs.add_argument("--port")
    fs.add_argument("--firmware", required=True, help="FIRMWARE .bin (0x280000 bytes)")
    fs.add_argument("--checkbytes", default="15bc", help="CHECKBYTES value hex (V1.11=15bc)")
    fs.add_argument("--chunk", type=lambda x: int(x, 0), default=256, help="SEND_CHUNK size (ack-each mode requires 256)")
    fs.add_argument("--execute", action="store_true", help="actually flash (DESTRUCTIVE)")
    sg = sub.add_parser("flashseg")
    sg.add_argument("--port")
    sg.add_argument("--segment", required=True, help="DATA_00E0 (DSP), DATA_0100, FONT, IMAGE_DATA")
    sg.add_argument("--image", required=True, help="segment image .bin")
    sg.add_argument("--checkbytes", default="15bc", help="CHECKBYTES value hex (V1.11=15bc)")
    sg.add_argument("--chunk", type=lambda x: int(x, 0), default=256)
    sg.add_argument("--execute", action="store_true", help="actually flash (DESTRUCTIVE)")
    kc = sub.add_parser("keycheck", help="check that images can be sent with a documented programming key")
    kc.add_argument("images", nargs="+")
    dg = sub.add_parser("diag")
    dg.add_argument("--port", required=True)
    dg.add_argument("--firmware", required=True)
    dg.add_argument("--n", type=int, default=8, help="chunks to send one-at-a-time")
    dg.add_argument("--chunk", type=lambda x: int(x, 0), default=DATA_PKT)
    dg.add_argument("--ackmode", help="0x33 payload hex to send before chunks, e.g. 0a01 (ack=1)")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    if a.cmd == "detect":
        return cmd_detect(a)
    if a.cmd == "handshake":
        return cmd_handshake(a)
    if a.cmd == "flash":
        return cmd_flash(a, probe=False)
    if a.cmd == "probe":
        if not a.port and a.execute:
            raise SystemExit("--port required with --execute")
        return cmd_probe(a)
    if a.cmd == "flashseg":
        if a.execute and not a.port:
            raise SystemExit("--port required with --execute")
        return cmd_flashseg(a)
    if a.cmd == "flashstock":
        if not a.port and a.execute:
            raise SystemExit("--port required with --execute")
        return cmd_flashstock(a)
    if a.cmd == "diag":
        return cmd_diag(a)
    if a.cmd == "keycheck":
        return cmd_keycheck(a)


if __name__ == "__main__":
    sys.exit(main())
