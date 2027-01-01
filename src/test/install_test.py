#!/usr/bin/env python3
"""install.py against a simulated TH-D74: the whole dialogue, and the usual mistakes. No radio needed.
   install_test.py <Kenwood's V1.11 updater>"""
import builtins
import contextlib
import io
import struct
import sys
import tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT), str(ROOT / "tools")]
import serial                                                           # noqa: E402
from serial.tools import list_ports                                     # noqa: E402
import install                                                          # noqa: E402
import od74patch                                                        # noqa: E402
import thd74flash as tf                                                 # noqa: E402


class Radio:
    """state off/normal/prog; plan = what the user does each time the program waits for the radio to change."""
    def __init__(self, plan, state="normal", ident="TH-D74", fv="1.11", lose=0, cut=None, marker=True, deny=0):
        self.plan, self.state, self.ident, self.fv, self.lose, self.cut = list(plan), state, ident, fv, lose, cut
        self.deny = deny                    # the port refuses this many times
        self.flash = bytearray(b"\xff" * 0x1000000)
        self.boot(state)

    def boot(self, state):
        self.state, self.key, self.hello, self.session, self.buf, self.out = state, 0, False, False, b"", b""
        self.seg = (0, 0)

    def write(self, d):
        if self.state == "normal":
            for c in d.split(b"\r")[:-1]:
                if c == b"ID":
                    self.out += b"ID " + self.ident.encode() + b"\r"
                elif c == b"FV":
                    self.out += b"FV " + self.fv.encode() + b"\r"
                elif c.startswith(b"ZR"):
                    v = bytes(self.flash[0x2000A0:0x2000AF])
                    self.out += b"?\r" if v.startswith((b"V1.11", b"\xff")) else b"ZR " + v.hex().upper().encode() + b"\r"
            return
        if not self.hello:
            if len(d) == 11 and d[2:9] == b"Thd74tw":
                self.hello, self.key = True, tf.xor_key_from_magic(d[9], d[10])
                self.out += b"\x16\x06"
            return
        self.buf += bytes(b ^ self.key for b in d if True)
        while True:
            i = self.buf.find(b"\xab\xab")
            if i < 0 or len(self.buf) < i + 8:
                return
            self.buf = self.buf[i:]
            cl, pl = struct.unpack(">HH", self.buf[2:6])
            if len(self.buf) < 8 + cl + pl:
                return
            verb, body, self.buf = self.buf[7], self.buf[8:8 + cl + pl - 1], self.buf[8 + cl + pl:]
            self.command(verb, body)

    def reply(self, verb, nouns=b""):
        self.out += tf.Message(verb, nouns=nouns, key=self.key).frame()

    def command(self, v, b):
        if v == 0x30:
            if self.lose:
                self.lose -= 1
            elif not self.session:
                self.session = True
                self.reply(6)
            return
        if not self.session:
            return
        if v == 0x31:
            self.reply(0x32, bytes(17))
        elif v == 0x40:
            self.seg = struct.unpack_from("<I", b, SA)[0] - 0x60000000, 0
            assert self.seg[0] >= 0x200000, "write below the safe area"
            self.reply(0x41, b"\x01")
        elif v == 0x42:
            size = 0x280000 if self.seg[0] == 0x200000 else 0x100000
            self.flash[self.seg[0]:self.seg[0] + size] = b"\xff" * size
            self.reply(6)
        elif v == 0x43:
            off, size = struct.unpack_from("<II", b)
            if self.cut is not None and off >= self.cut:
                self.cut = None
                self.boot("off")
                raise serial.SerialException("device disconnected")
            a = self.seg[0] + off
            self.flash[a:a + size] = bytes(x & y for x, y in zip(self.flash[a:a + size], b[8:8 + size]))
            self.reply(6)
        elif v == 0x45:
            self.reply(0x46, b"\x00")
        else:
            self.reply(6)


SA = tf.build_40_setup(0x60ABCDE0, 16, 0, tf.checksum_field(0, 0), erase_len=0, cl=0).index(struct.pack("<I", 0x60ABCDE0))
R = None


class Port:
    def __init__(self, port, *a, **k):
        if R.state == "off":
            raise serial.SerialException("no such port")
        if R.deny:
            R.deny -= 1
            raise serial.SerialException(13, "could not open port sim: [Errno 13] Permission denied")

    def write(self, d): R.write(d)
    def reset_input_buffer(self): R.out = b""
    def reset_output_buffer(self): pass
    def close(self): pass
    def read(self, n=1): d, R.out = R.out[:n], R.out[n:]; return d
    def read_until(self, e): i = R.out.find(e) + 1 or len(R.out); return self.read(i)
    in_waiting = property(lambda s: len(R.out))


class Info:
    device, vid, pid = "sim", 0x2166, 0x600B


class Clock:
    """Time that only passes when somebody sleeps; while the program waits, the user does the next thing."""
    now = 0.0
    idle = 0

    def monotonic(self): return self.now
    def time(self): self.now += 0.01; return self.now

    def sleep(self, s):
        self.now += s
        self.idle += 1
        if self.idle % 12 == 0 and R.plan:
            step = R.plan.pop(0)
            if step:                        # None: nothing happens
                R.boot(step)
        if self.idle > 4000:
            raise AssertionError("waits forever")


def run(name, expect, answers=("yes",), argv=(), **k):
    global R
    R = Radio(**k)
    clock = Clock()
    install.time = tf.time = clock
    a = list(answers)
    builtins.input = lambda t="": (print(t), a.pop(0))[1]
    out = io.StringIO()
    sys.argv = ["install.py", UPDATER, *argv]
    with contextlib.redirect_stdout(out):
        try:
            install.main()
            end = "finished"
        except install.Stop as e:
            end = str(e)
    text = out.getvalue() + end
    ok = all(e in text for e in expect)
    img = {"DATA_00E0": bytes(R.flash[0xE00000:0xF00000]), "FIRMWARE": bytes(R.flash[0x200000:0x480000])}
    if end == "finished":
        want = WANT["stock" if "--stock" in argv else "new"]
        fw = bytearray(want["FIRMWARE"])
        fw[0x40:0x60], fw[0x62:0x64] = tf.ZZZ_BYTES, bytes.fromhex("15bc")
        ok &= img == {"DATA_00E0": want["DATA_00E0"], "FIRMWARE": bytes(fw)}
    else:
        ok &= all(set(b) == {255} for b in img.values())
    print("ok  " if ok else "FAIL", name)
    if not ok or "-v" in sys.orig_argv:
        print(text)
    return ok


def run_linux(name, expect, group="uucp", **k):
    """run() as on Linux, with the port belonging to this group (None: a group ID without a name)."""
    def getgrgid(gid):
        if group is None:
            raise KeyError(gid)
        return SimpleNamespace(gr_name=group)
    with mock.patch.object(sys, "platform", "linux"), \
            mock.patch.dict(sys.modules, grp=SimpleNamespace(getgrgid=getgrgid)), \
            mock.patch.object(install, "os", SimpleNamespace(stat=lambda p: SimpleNamespace(st_gid=1))):
        return run(name, expect, **k)


UPDATER = sys.argv[1]
install.OUT = Path(tempfile.mkdtemp()) / "install"      # never the folder a real installation reads
stock = install.load_updater(Path(UPDATER))
WANT = {"new": od74patch.apply(install.PATCH, stock), "stock": {n: stock[n] for n in od74patch.PARTS}}
serial.Serial = Port
list_ports.comports = lambda: [] if R.state == "off" else [Info]
GOOD = ["off", "prog", "off", "prog", "off", "normal"]
DONE = ["running 0xD74 " + od74patch.read(install.PATCH)[0]["version"]]
res = [
    run("normal install", DONE, plan=GOOD),
    run("radio connected later", DONE, plan=["normal"] + GOOD, state="off"),
    run("already in programming mode", DONE, plan=GOOD[2:], state="prog", answers=("yes", "yes")),
    run("turned on without PTT + 1", ["started normally"] + DONE, plan=["off", "normal"] + GOOD),
    run("not restarted between the parts", ["was not installed"] + DONE, plan=GOOD[:2] + [None] * 80 + GOOD[2:]),
    run("started normally before part 2", ["started normally"] + DONE, plan=GOOD[:2] + ["off", "normal"] + GOOD[2:]),
    run("first command lost twice", ["trying again"] + DONE, plan=GOOD, lose=2),
    run("unplugged while writing", ["was not installed"] + DONE, plan=["off", "prog", "prog"] + GOOD[2:], cut=0x80000),
    run("unplugged while writing part 2", ["was not installed"] + DONE, plan=GOOD[:4] + ["prog"] + GOOD[4:], cut=0x180000),
    run("back to stock", ["Kenwood's firmware again"], plan=GOOD, argv=["--stock"]),
    run("older firmware", ["runs firmware 1.10"], plan=[], fv="1.10"),
    run("another model", ["not a TH-D74"], plan=[], ident="TH-D75"),
    run("user says no", ["Nothing was changed"], plan=[], answers=("no",)),
    run_linux("Linux: not in the port's group", ["usermod -aG uucp $USER"], plan=[], deny=10**6),
    run_linux("Linux: the port belongs to root", ["no group you could join"], group="root", plan=[], deny=10**6),
    run_linux("Linux: the port's group has no name", ["no group you could join"], group=None, plan=[], deny=10**6),
    run_linux("Linux: the port gets its group late", DONE, plan=GOOD, deny=3),
]
sys.exit(0 if all(res) else 1)
