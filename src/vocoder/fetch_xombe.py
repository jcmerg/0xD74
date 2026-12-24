#!/usr/bin/env python3
"""Get xombe (AMBE+2 codec, MIT licence, https://github.com/x0rro/xombe) for the DSP build.

0xD74 does not contain it. This downloads the pinned release from its own project, applies
0xD74's changes (xombe.diff) and checks every file against xombe.sha256.

    python3 src/vocoder/fetch_xombe.py              -> src/vocoder/xombe/ (kept if it is there, also with your own changes)
    python3 src/vocoder/fetch_xombe.py --update DIR (maintainers) rewrite xombe.diff and xombe.sha256 from
                                                    src/vocoder/xombe against DIR, a checkout of the pinned release
"""
import hashlib
import io
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
RELEASE = "v0.1.0"
COMMIT = "2f0a8e744645b51c1749a39c8a4ee581fef1f20a"         # of that release
URL = f"https://github.com/x0rro/xombe/archive/{COMMIT}.tar.gz"
DST, DIFF, SUMS = HERE / "xombe", HERE / "xombe.diff", HERE / "xombe.sha256"


def sums():
    return dict(reversed(line.split("  ", 1)) for line in SUMS.read_text().splitlines())


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def bad_files(d):
    return [n for n, h in sums().items() if not (d / n).is_file() or sha(d / n) != h]


def fetch():
    if DST.exists():
        bad = bad_files(DST)
        missing = [n for n in bad if not (DST / n).is_file()]
        if missing:
            sys.exit(f"{DST} is not complete ({missing[0]} is missing). Move the folder away and start again.")
        print(f"xombe {RELEASE}: already here" + (f", with your own changes in {', '.join(bad)}" if bad else ""))
        return
    print(f"Getting xombe {RELEASE} from github.com/x0rro/xombe ...", flush=True)
    data = urllib.request.urlopen(URL, timeout=60).read()
    want = sums()
    with tempfile.TemporaryDirectory(dir=HERE, prefix=".xombe-") as tmp:         # moved into place when it is complete
        new = Path(tmp) / "xombe"
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            for m in t.getmembers():
                name = m.name.split("/", 1)[-1]
                if m.isfile() and name in want:             # only files of the list, so no path can lead elsewhere
                    p = new / name
                    p.parent.mkdir(parents=True, exist_ok=True)
                    p.write_bytes(t.extractfile(m).read())
        for name in added():
            (new / name).unlink(missing_ok=True)            # the diff creates them
        subprocess.run(["patch", "-s", "-p1", "-d", str(new), "-i", str(DIFF)], check=True)
        bad = bad_files(new)
        if bad:
            sys.exit("xombe does not match src/vocoder/xombe.sha256: " + ", ".join(bad[:5]))
        new.rename(DST)
    print("xombe is complete, with 0xD74's changes")


def added():
    lines = DIFF.read_text().splitlines()
    return [b.split("\t")[0][6:] for a, b in zip(lines, lines[1:]) if a.startswith("--- /dev/null") and b.startswith("+++ b/")]


def update(up):
    import difflib
    up, out = Path(up), []
    files = sorted(p.relative_to(DST).as_posix() for p in DST.rglob("*") if p.is_file())
    for n in files:
        a = (up / n).read_text().splitlines(True) if (up / n).is_file() else []
        b = (DST / n).read_text().splitlines(True)
        for line in difflib.unified_diff(a, b, f"a/{n}" if a else "/dev/null", f"b/{n}"):
            out.append(line if line.endswith("\n") else line + "\n\\ No newline at end of file\n")
    DIFF.write_text("".join(out))
    SUMS.write_text("".join(f"{sha(DST / n)}  {n}\n" for n in files))
    print(f"{len(files)} files, {DIFF.stat().st_size:,} bytes of changes")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--update":
        update(sys.argv[2])
    elif len(sys.argv) == 1:
        fetch()
    else:
        sys.exit(__doc__)
