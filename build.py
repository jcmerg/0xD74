#!/usr/bin/env python3
"""Build 0xD74 for the Kenwood TH-D74 on your own computer.

    python3 build.py                        finds Kenwood's updater, or asks for it
    python3 build.py TH-D74_V111_E.zip      uses this one (.zip or .exe)

0xD74 is not offered as a finished firmware: it contains voice codecs (AMBE+2) that may be covered by patents in your
country, and this project grants no patent licence. Check whether you need one before you build, use or pass on
the result.

You need Docker (Docker Desktop on Windows and macOS) and a copy of Kenwood's TH-D74 V1.11 updater. Everything else is
fetched from its own project: TI's and Arm's compilers, and the codec xombe. When it is done, run install.py.
"""
import argparse
import hashlib
import os
import subprocess
import sys
from pathlib import Path

import install                                          # finds and checks Kenwood's updater

HERE = Path(__file__).resolve().parent
IMAGE = "0xd74-build:1"
SEGMENTS = {"FIRMWARE": "00_FIRMWARE_00200000.bin", "DATA_00E0": "02_DATA_00E0_00e00000.bin"}
NOTICE = """0xD74 contains voice codecs (AMBE+2) that may be covered by patents in your country. This project grants no
patent licence. If you need one, get it from the patent holder before you build, use or pass on this firmware.
"""


def docker(*a, **k):
    return subprocess.run(["docker", *a], **k)


def need_docker():
    try:
        if docker("info", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
            return
    except OSError:
        raise install.Stop("Docker is missing. Install Docker Desktop (docker.com), or docker.io on Linux.")
    raise install.Stop("Docker does not answer. Start Docker Desktop. On Linux, your user must be in the group docker.")


def need_image(accepted):
    if docker("image", "inspect", IMAGE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
        return
    print("The compilers are fetched once (about 200 MB):\n"
          "  - Arm GNU Toolchain, from developer.arm.com\n"
          "  - TI C6000 Code Generation Tools 8.5.0.LTS, from ti.com, under TI's own licence:\n"
          "    https://www.ti.com/tool/C6000-CGT\n")
    if not accepted and install.ask("Do you accept TI's licence? (yes/no) ").lower() not in ("y", "yes"):
        raise install.Stop("Without TI's compiler 0xD74 can't be built.")
    if docker("build", "--platform", "linux/amd64", "-t", IMAGE, str(HERE / "docker")).returncode:
        raise install.Stop("The compilers could not be set up. Check the internet connection and the messages above.")


def main():
    for f in (sys.stdout, sys.stderr):
        if hasattr(f, "reconfigure"):
            f.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description="Build 0xD74 for the Kenwood TH-D74 on your own computer.")
    ap.add_argument("updater", nargs="?", help="Kenwood's TH-D74 V1.11 updater (.zip or .exe)")
    ap.add_argument("--accept-ti-licence", action="store_true", help="do not ask about the licence of TI's compiler")
    a = ap.parse_args()
    print(NOTICE)
    need_docker()
    path, stock = install.find_updater(a.updater)
    print(f"Using Kenwood's updater: {path}\n")
    (HERE / "re" / "v111").mkdir(parents=True, exist_ok=True)
    for n, f in SEGMENTS.items():
        (HERE / "re" / "v111" / f).write_bytes(stock[n])
    need_image(a.accept_ti_licence)
    (HERE / "build").mkdir(exist_ok=True)
    (HERE / "build" / "0xd74.patch").unlink(missing_ok=True)      # install.py must never find the one of an older build
    user = ["--user", f"{os.getuid()}:{os.getgid()}"] if hasattr(os, "getuid") else []
    print("Building. This takes a few minutes, much longer on a Mac with an Apple chip ...", flush=True)
    log = HERE / "build" / "build.log"
    with open(log, "wb") as f:
        r = docker("run", "--rm", "--platform", "linux/amd64", *user, "-v", f"{HERE}:/w", IMAGE, "sh", "-c",
                   "python3 src/vocoder/fetch_xombe.py && make dsp arm patch DSP_HOST=local PY=python3 PYV=python3 "
                   "PATCH=build/0xd74.patch", stdout=f, stderr=subprocess.STDOUT)
    if r.returncode:
        print("\n".join(log.read_text(errors="replace").splitlines()[-15:]))
        raise install.Stop(f"The build failed. The full log: {log}")
    same = True
    for line in (HERE / "firmware" / "images.sha256").read_text().splitlines():
        want, name = line.split()
        same = same and hashlib.sha256((HERE / "build" / name).read_bytes()).hexdigest() == want
    print("\nDone. " + ("Both images are identical to the ones tested on the radio." if same else
                        "The images differ from the released ones: normal if you changed something, otherwise please report it."))
    print("Next: python3 install.py")


if __name__ == "__main__":
    try:
        main()
    except install.Stop as e:
        sys.exit(f"\n{e}")
    except KeyboardInterrupt:
        sys.exit("\nStopped.")
