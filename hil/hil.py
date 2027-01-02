#!/usr/bin/env python3
"""Flash samples onto a real board and check what they print.

    python3 hil/hil.py                     # every sample
    python3 hil/hil.py full_demo           # just these
    python3 hil/hil.py --list

Needs built images and the settings file (see docs.md). Settings can also be
given as options.

Exit code: 0 passed, 1 a check failed, 2 the board or the rig is the problem.
"""

import argparse
import configparser
import contextlib
import io
import json
import os
import re
import sys
import time
from pathlib import Path

import serial

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
sys.dont_write_bytecode = True   # keep __pycache__ out of the repo

import dfu_flash  # noqa: E402
from board import Board, BoardError  # noqa: E402
from checks import CHECKS, RESET_TEXT, Run, common  # noqa: E402

CONFIG = r"C:\ProgramData\rpitos-hil.ini" if os.name == "nt" else "/etc/rpitos-hil.ini"
CONSOLE_BAUD = 115200
TELEMETRY_BAUD = 921600

# Long enough for a hung app to be reset by its watchdog until the bootloader
# gives up on it and waits for an update.
FLASH_ATTEMPTS = 3

DFU_DONE = "now active (trial)"
APP_STARTED = "boot: jumping to app"


def sample_path(name):
    """Checks leave out the category of rtos samples."""
    return name if "/" in name else f"rtos/{name}"


class RigError(Exception):
    """The rig is at fault, not the code under test."""


class RecordingSerial(serial.Serial):
    """Keeps a copy of everything read, including what dfu_flash reads."""

    record = b""
    arrivals = ()   # (length of record, time) after each read

    def read(self, size=1):
        data = super().read(size)
        self.record += data
        if data:
            self.arrivals += ((len(self.record), time.perf_counter()),)
        return data

    def text(self):
        return self.record.decode("utf-8", errors="replace")


def open_port(port, baud, wait):
    # exclusive: two runs must not use the board together.
    deadline = time.monotonic() + wait
    told = False
    while True:
        try:
            return RecordingSerial(port, baud, timeout=1, exclusive=True)
        except serial.SerialException as e:
            if not os.path.exists(port) and os.name != "nt":
                raise RigError(f"{port} is missing: is the adapter plugged into the same USB socket?")
            if time.monotonic() >= deadline:
                raise RigError(f"cannot open {port}: {e}")
            if not told:
                print(f"{port} is busy, waiting up to {wait} s", flush=True)
                told = True
            time.sleep(2)


def flash(console, image, log):
    with contextlib.redirect_stdout(log):
        for _ in range(FLASH_ATTEMPTS):
            if dfu_flash.flash(console, str(image)):
                return
    raise RigError("could not flash the board; it may need a power cycle (see docs.md)")


def app_output(console):
    """The app's text since this update, without answers to commands."""
    # The previous app's output is in the record too.
    app = console.text().rpartition(DFU_DONE)[2].partition(APP_STARTED)[2]
    return re.sub("\0[^\0]*\0", "", app)


def timed_lines(console):
    """(arrival time, line) for everything the app has printed since this update."""
    start = console.record.rfind(DFU_DONE.encode())
    lines = []
    for end, arrived in console.arrivals:
        *complete, _ = console.record[max(start, 0):end].split(b"\n")
        lines += [(arrived, line.decode(errors="replace")) for line in complete[len(lines):]]
    return lines


def send_commands(check, console):
    def app_text():
        if console.in_waiting:
            console.read(console.in_waiting)
        return app_output(console).rpartition("\n")[0] + "\n"

    try:
        return check(Board(console), app_text)
    except BoardError as e:
        return [f"command failed: {e}"]


def watch(console, telemetry, seconds, done=None):
    """Collect output until the app has run for `seconds`, prints `done`, or resets."""
    if telemetry:
        telemetry.reset_input_buffer()
        telemetry.record = b""
    deadline = time.monotonic() + 10
    started = False
    while time.monotonic() < deadline:
        for port in (console, telemetry):
            if port and port.in_waiting:
                port.read(port.in_waiting)
        app = app_output(console)
        if app and not started:
            started = True
            deadline = time.monotonic() + seconds
        if RESET_TEXT.search(app) or (done and re.search(done, app)):
            break
        time.sleep(0.005)
    if not started:
        raise RigError("the bootloader took the image but did not start it")
    if RESET_TEXT.search(app):   # get the rest of that line too
        time.sleep(0.1)
        console.read(console.in_waiting)
        app = app_output(console)
    # Drop the last line, which may be cut off in the middle of a number.
    return app.rpartition("\n")[0] + "\n"


def run_check(name, image, console, telemetry, log_dir):
    check = CHECKS[name]
    log_name = name.replace("/", "_")
    report = io.StringIO()   # tables printed by the checks
    console.record, console.arrivals = b"", ()
    try:
        with open(log_dir / f"{log_name}.flash.log", "w", encoding="utf-8") as log:
            flash(console, image, log)
        app = watch(console, telemetry, check.seconds, check.done)
        run = Run(app, telemetry.record if telemetry else None, check.seconds, timed_lines(console))
        # After a fault or reset, the other checks would only add noise.
        with contextlib.redirect_stdout(report):
            problems = common(run, check.fault) or check.func(run)
            if check.board and not problems:
                problems = send_commands(check.board, console)
    finally:
        (log_dir / f"{log_name}.console.log").write_bytes(console.record)
        if telemetry:
            (log_dir / f"{log_name}.telemetry.bin").write_bytes(telemetry.record)

    # Only now: a slow terminal could make us miss what the board is sending.
    for line in app.strip().splitlines():
        print(f"      | {line}")
    print(report.getvalue(), end="")
    return problems


def read_config():
    config = configparser.ConfigParser()
    config.read(CONFIG)
    return config["rig"] if config.has_section("rig") else {}


def main():
    rig = read_config()
    parser = argparse.ArgumentParser(description="Run samples on a real board and check their output")
    parser.add_argument("samples", nargs="*", help="samples to run (default: all)")
    parser.add_argument("--list", action="store_true", help="list the samples that have a check")
    parser.add_argument("--images", type=Path, default=ROOT / "build", help="build folder (default: build)")
    parser.add_argument("--logs", type=Path, default=ROOT / "build" / "hil", help="where to save the output")
    parser.add_argument("--wait", type=int, default=0, help="seconds to wait if the board is in use")
    parser.add_argument("--console", default=rig.get("console"), help="console serial port")
    parser.add_argument("--telemetry", default=rig.get("telemetry"), help="telemetry serial port (optional)")
    parser.add_argument("--arch", default=rig.get("arch", "arm64"), choices=["arm32", "arm64"],
                        help="architecture of the board's bootloader")
    parser.add_argument("--pca9685", action="store_true", default=rig.get("pca9685") == "yes",
                        help="a PCA9685 is wired to the board")
    args = parser.parse_args()

    if args.list:
        print("\n".join(CHECKS))
        return 0
    unknown = [s for s in args.samples if s not in CHECKS]
    if unknown:
        parser.error(f"no check for {', '.join(unknown)}; see --list")
    if not args.console:
        parser.error(f"no console port: pass --console, or set it in {CONFIG} (see docs.md)")

    if not args.samples:
        listed = json.loads((ROOT / "samples.json").read_text())["samples"]
        for name in listed:
            if not name.startswith("boot/") and name not in map(sample_path, CHECKS):
                print(f"note: {name} has no check in hil/checks.py")

    image_dir = args.images / "arm64" if args.arch == "arm64" else args.images
    names = args.samples or list(CHECKS)
    images = {name: image_dir / sample_path(name) / f"{name.split('/')[-1]}.img" for name in names}
    missing = [str(path) for path in images.values() if not path.exists()]
    if missing:
        raise RigError(f"not built: {', '.join(missing)}")

    args.logs.mkdir(parents=True, exist_ok=True)
    console = open_port(args.console, CONSOLE_BAUD, args.wait)
    telemetry = open_port(args.telemetry, TELEMETRY_BAUD, args.wait) if args.telemetry else None

    if not telemetry:
        print("note: no telemetry port, so the telemetry output is not checked")

    failed = 0
    for name in names:
        if CHECKS[name].needs == "pca9685" and not args.pca9685:
            print(f"SKIP  {name}: no PCA9685 on this rig")
            continue
        print(f"RUN   {name}")
        try:
            problems = run_check(name, images[name], console, telemetry, args.logs)
        except RigError as e:
            raise RigError(f"{name}: {e}")
        print(f"{'FAIL' if problems else 'PASS'}  {name}")
        if problems:
            failed += 1
            for problem in problems:
                print(f"      {problem}")
    print(f"\n{failed} failed. Full output is in {args.logs}")
    return 1 if failed else 0


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
    try:
        code = main()
    except (RigError, serial.SerialException) as e:
        print(f"RIG   {e}")
        code = 2
    sys.exit(code)
