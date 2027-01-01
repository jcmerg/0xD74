#!/usr/bin/env python3
"""Install 0xD74 on a Kenwood TH-D74.

    python3 install.py                        finds Kenwood's updater, or asks for it
    python3 install.py TH-D74_V111_E.zip      uses this one (.zip or .exe)
    python3 install.py --stock                puts Kenwood's original V1.11 back
    python3 install.py --check                prepares everything but does not touch the radio

Build 0xD74 first: python3 build.py (it is not offered as a finished firmware, see README.md). You need a copy of Kenwood's
TH-D74 V1.11 updater (Kenwood no longer offers it; any copy is checked before use), a USB data cable and a charged battery.
"""
import argparse
import os
import re
import shlex
import subprocess
import sys
import time
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "tools"))
import od74patch                                                        # noqa: E402
import thd74flash                                                       # noqa: E402
import thd74fw                                                          # noqa: E402

PATCH = next((p for p in (HERE / "build" / "0xd74.patch", HERE / "firmware" / "0xd74.patch") if p.exists()), None)   # build.py
STOCK = {"FIRMWARE": "6f742b8e6d5fb12235bb3d17febfa065fd14edb3a5c941c92befc5f1e9375a8a",         # sha256, Kenwood's V1.11
         "DATA_00E0": "de1e377a2267b7ec2a0da24c275cc74a5b2ba0fdd46c884edd64e6e6c1ae0844"}
OUT = HERE / "build" / "install"            # git-ignored: the finished images contain Kenwood's firmware
USB_ID = (0x2166, 0x600B)                   # the TH-D74, running normally or in programming mode
KENWOOD = "TH-D74_V111*"


class Stop(Exception):
    """Something the user has to sort out; the text says what."""


def ask(text):
    try:
        return input(text).strip()
    except EOFError:
        raise Stop("This program needs to ask you something: run it in a terminal window.")


# ---------------------------------------------------------------- pyserial

def need_pyserial():
    """Continue with pyserial available, installing it into .venv next to this file if it is missing."""
    try:
        import serial.tools.list_ports                                  # noqa: F401
        return
    except ImportError:
        pass
    venv = HERE / ".venv"
    py = venv / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
    if os.environ.get("OPEND74_INSTALL"):
        raise Stop(f"Python's serial port library is missing. Install it with:  {py} -m pip install pyserial")
    try:
        have = py.exists() and subprocess.run([str(py), "-c", "import serial.tools.list_ports"],
                                              stderr=subprocess.DEVNULL).returncode == 0
        if not have:
            print("Getting Python's serial port library (pyserial), once ...", flush=True)
            if not py.exists():
                subprocess.run([sys.executable, "-m", "venv", str(venv)], check=True, stdout=subprocess.DEVNULL)
            subprocess.run([str(py), "-m", "pip", "install", "-q", "--disable-pip-version-check", "pyserial==3.5"],
                           check=True)
    except (OSError, subprocess.CalledProcessError):
        raise Stop("That did not work. Check the internet connection. On Ubuntu or Debian, first run:\n"
                   "  sudo apt install python3-venv")
    env = dict(os.environ, OPEND74_INSTALL="1")
    sys.exit(subprocess.run([str(py), str(Path(__file__).resolve())] + sys.argv[1:], env=env).returncode)


# ---------------------------------------------------------------- Kenwood's updater -> images

def load_updater(path):
    """Kenwood's updater (.exe, or the .zip it comes in) -> {name: stock segment}."""
    try:
        if zipfile.is_zipfile(path) and path.suffix.lower() != ".exe":
            with zipfile.ZipFile(path) as z:
                names = [n for n in z.namelist() if n.lower().endswith(".exe")]
                if not names:
                    raise Stop(f"There is no updater inside {path.name}.")
                exe = z.read(names[0])
        else:
            exe = path.read_bytes()
    except OSError as e:
        raise Stop(f"Can't read {path}: {e.strerror}")
    try:
        sections, _ = thd74fw.analyse(exe)
        stock = {s["name"]: bytes(s["img"]) for s in sections}
    except Exception:
        raise Stop(f"{path.name} is not a TH-D74 firmware updater.")
    if any(od74patch.sha(stock.get(n, b"")) != STOCK[n] for n in od74patch.PARTS):
        raise Stop(f"{path.name} is a TH-D74 updater, but not V1.11. 0xD74 needs V1.11.")
    return stock


def find_updater(given):
    if given:
        p = Path(given).expanduser()
        if p.is_dir():
            p = next((f for f in sorted(p.glob(KENWOOD)) if f.suffix.lower() in (".exe", ".zip")), p)
        return p, load_updater(p)
    for d in dict.fromkeys((Path.cwd(), HERE, Path.home() / "Downloads")):
        try:
            found = [f for pat in (KENWOOD, KENWOOD + "/" + KENWOOD) for f in sorted(d.glob(pat))]
        except OSError:
            continue
        for f in found:
            if f.is_file() and f.suffix.lower() in (".exe", ".zip"):
                try:
                    return f, load_updater(f)
                except Stop:
                    pass
    print("I need Kenwood's TH-D74 V1.11 firmware updater (TH-D74_V111_E.zip or TH-D74_V111_e.exe).\n"
          "Kenwood no longer offers it and it can't be included here, so you have to find a copy yourself.\n"
          "I check the file: a wrong or changed one is refused.\n")
    while True:
        s = ask("Drag the file into this window and press Enter: ")
        if not s:
            continue
        try:
            s = shlex.split(s)[0] if os.name != "nt" else s.strip("\"'& ")
        except ValueError:
            pass
        p = Path(s).expanduser()
        try:
            return p, load_updater(p)
        except Stop as e:
            print(f"{e}\n")


# ---------------------------------------------------------------- the radio

def find_port():
    from serial.tools import list_ports
    ports = [p.device for p in list_ports.comports() if (p.vid, p.pid) == USB_ID]
    if len(ports) > 1:
        raise Stop("More than one TH-D74 is connected. Leave only the one you want to update.")
    return ports[0] if ports else None


def open_port(port):
    """Open the port. Linux creates it a moment before it sets its group, so a refusal only counts if it lasts."""
    import serial
    end = time.monotonic() + 3
    while True:
        try:
            return serial.Serial(port, 9600, timeout=0.7, write_timeout=2)
        except (OSError, serial.SerialException) as e:
            if not (sys.platform.startswith("linux") and "ermission" in str(e) and time.monotonic() < end):
                raise
        time.sleep(0.2)


def no_access(port):
    """What to do about a port this user may not open. Its group depends on the distribution (dialout, uucp, ...)."""
    import grp
    try:
        group = grp.getgrgid(os.stat(port).st_gid).gr_name
    except (OSError, KeyError):
        group = "root"
    if group == "root":                     # never suggest joining it
        return f"You may not use {port}, and it belongs to no group you could join. Check your system's udev rules."
    return f"You may not use {port}. Run  sudo usermod -aG {group} $USER  then log out and in again."


def talk(port, *commands):
    """Replies of a normally running radio; None = silent (programming mode, or still starting)."""
    import serial
    try:
        s = open_port(port)
    except (OSError, serial.SerialException) as e:
        if not find_port():
            return None
        if "ermission" in str(e) and sys.platform.startswith("linux"):
            raise Stop(no_access(port))
        raise Stop("Another program is using the radio. Close it (codeplug editor, terminal, hotspot program) "
                   "and try again.")
    try:
        s.reset_input_buffer()
        out = []
        for c in commands:
            s.write(c.encode() + b"\r")
            out.append(s.read_until(b"\r").decode("latin1").strip())
        return out if out[0] else None
    except (OSError, serial.SerialException):
        return None
    finally:
        s.close()


def radio_state():
    """(port, "off" | "normal" | "programming")."""
    port = find_port()
    if not port:
        return None, "off"
    for _ in range(3):                      # a radio that is still starting is silent too
        if talk(port, "ID"):
            return port, "normal"
        time.sleep(0.5)
        if find_port() != port:
            return None, "off"
    return port, "programming"


def wait_off(limit):
    end = time.monotonic() + limit
    while find_port() and time.monotonic() < end:
        time.sleep(0.2)


PROGRAMMING = """
  1. Turn the radio OFF. Leave the USB cable connected.
  2. Hold PTT and the 1 key together.
  3. Keep holding both and turn the radio ON. Let go when the screen says
     "Firmware Programming Mode".
"""


def wait_programming(restart):
    """Guide the radio into programming mode. restart: it must be switched off first, as each session needs its own."""
    print(PROGRAMMING + "\nWaiting for the radio ...", flush=True)
    if restart:
        wait_off(180)
    while True:
        port, state = radio_state()
        if state == "programming":
            return port
        if state == "normal":
            print("The radio started normally. Turn it off and try again: hold PTT and 1 BEFORE you turn it on.",
                  flush=True)
            wait_off(180)
        time.sleep(0.3)


def check_radio():
    """Make sure it is a TH-D74 on V1.11. Returns True if it is already in programming mode, not used yet."""
    if not find_port():
        print("\nConnect the radio with a USB data cable and turn it on normally.\nWaiting for the radio ...",
              flush=True)
        while not find_port():
            time.sleep(0.3)
        time.sleep(2)
    port, state = radio_state()
    if state == "off":
        return check_radio()
    if state == "programming":
        print('\nThe radio is in programming mode. Look at "Current Version" on its screen.')
        if ask("Is it V1.11, V2. something, V0. something, or V-.--? (yes/no) ").lower() not in ("y", "yes"):
            raise Stop("Update the radio to V1.11 with Kenwood's own updater first, then run this again.")
        return True
    ident, version = talk(port, "ID", "FV") or ("", "")
    if ident != "ID TH-D74":
        raise Stop(f"This is not a TH-D74 (it answers {ident!r}).")
    if not version.startswith("FV 1.11"):
        raise Stop(f"The radio runs firmware {version[3:] or 'unknown'}. Update it to V1.11 with Kenwood's own updater "
                   "first, then run this again.")
    print("\nFound your TH-D74.")
    return False


def flash(part, port, path):
    a = argparse.Namespace(port=port, execute=True, brief=True, chunk=256, checkbytes="15bc")
    if part == "DATA_00E0":
        a.segment, a.image = part, str(path)
        thd74flash.cmd_flashseg(a)
    else:
        a.firmware = str(path)
        thd74flash.cmd_flashstock(a)


def install(files, images, ready):
    import serial
    restart = not ready
    for n, part in enumerate(("DATA_00E0", "FIRMWARE"), 1):
        while True:
            print(f"\n--- Part {n} of 2 ---", flush=True)
            if ready:
                port, ready = find_port(), False
            else:
                port = wait_programming(restart)
            restart = True
            print("Installing. Do not turn the radio off or unplug it.", flush=True)
            try:
                files[part].write_bytes(images[part])
                flash(part, port, files[part])
                print(f"Part {n} of 2 is installed and checked.", flush=True)
                break
            except (SystemExit, RuntimeError, TimeoutError, OSError, serial.SerialException) as e:
                print(f"\nPart {n} was not installed: {str(e).strip()}\n"
                      "The radio can still be updated. Let's try this part again.", flush=True)


def finish(version):
    print("\n--- Last step ---\n\nTurn the radio off, then on normally.\nWaiting for the radio ...", flush=True)
    wait_off(180)
    end = time.monotonic() + 120
    while time.monotonic() < end:
        port, state = radio_state()
        if state == "normal":
            r = talk(port, "ID", "ZR C00000A0,F") or ["", ""]
            try:
                running = bytes.fromhex(r[1][3:]).decode("ascii").strip() if r[1].startswith("ZR ") else ""
            except ValueError:
                running = ""
            if version and running == version:
                print(f"\nDone. Your radio is running 0xD74 {version}.")
            elif not version and not running:
                print("\nDone. Your radio is running Kenwood's firmware again.")
            else:
                break
            return
        time.sleep(0.5)
    print("\nBoth parts are installed, but I could not read the version back from the radio."
          + (f"\nCheck that menu 991 (Configuration, System) shows {version}." if version else ""))


def main():
    for f in (sys.stdout, sys.stderr):
        if hasattr(f, "reconfigure"):
            f.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description="Install 0xD74 on a Kenwood TH-D74.")
    ap.add_argument("updater", nargs="?", help="Kenwood's TH-D74 V1.11 updater (.zip or .exe)")
    ap.add_argument("--stock", action="store_true", help="put Kenwood's original V1.11 firmware back")
    ap.add_argument("--check", action="store_true", help="prepare everything, but do not touch the radio")
    a = ap.parse_args()
    if not PATCH and not a.stock:
        raise Stop("0xD74 is not built yet. Run  python3 build.py  first: for patent reasons there is no finished\n"
                   "firmware to download (see README.md).")
    if not a.check:
        need_pyserial()
    version = None if a.stock else od74patch.read(PATCH)[0]["version"]
    src = re.search(r"^VERSION \?= (\S+)", (HERE / "src/arm/Makefile").read_text(encoding="utf-8"), re.M)
    if version and src and src[1] != version:
        raise Stop(f"Your build is {version}, but this folder holds the source code of {src[1]}. Run build.py again.")
    print("Kenwood V1.11 for the TH-D74\n" if a.stock else f"0xD74 {version} for the Kenwood TH-D74\n")
    path, stock = find_updater(a.updater)
    print(f"Using Kenwood's updater: {path}")
    images = {n: stock[n] for n in od74patch.PARTS} if a.stock else od74patch.apply(PATCH, stock)
    OUT.mkdir(parents=True, exist_ok=True)
    files = {n: OUT / f"{n}.bin" for n in images}
    for n, b in images.items():
        files[n].write_bytes(b)
    print("The firmware is ready.")
    if a.check:
        return
    ready = check_radio()
    print("\nThis replaces the radio's firmware, in two parts, in about 3 minutes.\n"
          "  - Charge the battery first, and save your memories with MCP-D74 or to the SD card.\n"
          "  - If it is interrupted, just run this again: the part of the radio that installs firmware is never changed.\n"
          "  - This is not a Kenwood product. You do it at your own risk.\n")
    if ask("Start? (yes/no) ").lower() not in ("y", "yes"):
        raise Stop("Nothing was changed.")
    install(files, images, ready)
    finish(None if a.stock else version)
    if not a.stock:
        print("\nFirst settings, under Menu > Configuration > System: 993 DMR ID (needed for DMR and P25),\n"
              "992 DMR Color Code. More in README.md.")


if __name__ == "__main__":
    try:
        main()
    except Stop as e:
        sys.exit(f"\n{e}")
    except KeyboardInterrupt:
        sys.exit("\nStopped. If a part was being installed, run this again to finish it.")
