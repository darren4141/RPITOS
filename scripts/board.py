#!/usr/bin/env python3
"""Send commands to a running app that includes command_server.

    python scripts/board.py COM3 ping
    python scripts/board.py COM3 stats
    python scripts/board.py COM3 reset [--bootloader]

Only one program can use the port, so close any terminal first. After
`reset --bootloader` the board waits for an update (dfu_flash.py).

Requires: pip install pyserial
"""

import argparse
import struct
import sys
import time
import zlib

# Keep in sync with source/libraries/command_server/command_server.h
CMD_PING, CMD_STATS, CMD_RESET = 0x01, 0x02, 0x03
ANSWER = 0x80
ERRORS = {1: "unknown command", 2: "wrong length", 3: "invalid value"}
STATS = ("uptime_ms", "total", "free", "lowest_free", "largest_free", "used_blocks")


class BoardError(Exception):
    pass


# ── Frames: see source/libraries/frame/docs.md ────────────────────────────────

def cobs_encode(data):
    out = bytearray()
    groups = data.split(b"\0")
    for i, group in enumerate(groups):
        while len(group) > 254 or (len(group) == 254 and i < len(groups) - 1):
            out += b"\xff" + group[:254]
            group = group[254:]
        # A full last group needs no closing one
        out += bytes([len(group) + 1]) + group
    return bytes(out)


def cobs_decode(data):
    """Return the decoded bytes, or None if `data` is not valid COBS."""
    out, pos = bytearray(), 0
    while pos < len(data):
        code = data[pos]
        group = data[pos + 1:pos + code]
        if code == 0 or len(group) != code - 1:
            return None
        out += group
        pos += code
        if code != 0xFF and pos < len(data):
            out.append(0)
    return bytes(out)


def encode_frame(seq, cmd, data=b""):
    body = bytes([seq, cmd]) + data
    return b"\0" + cobs_encode(body + struct.pack("<I", zlib.crc32(body))) + b"\0"


def decode_frame(encoded):
    """Return (seq, cmd, data) for the bytes between two zeros, or None."""
    raw = cobs_decode(encoded)
    if raw is None or len(raw) < 6 or struct.pack("<I", zlib.crc32(raw[:-4])) != raw[-4:]:
        return None
    return raw[0], raw[1], raw[2:-4]


# ── Commands ──────────────────────────────────────────────────────────────────

class Board:
    """Talks to the app over an open serial port. Printed text in between is ignored."""

    def __init__(self, port):
        self.port = port
        self.seq = 0
        self.retries = 0   # requests that had to be sent again

    def request(self, cmd, data=b"", tries=5, timeout=0.5):
        self.seq = (self.seq + 1) % 256
        for attempt in range(tries):
            self.retries += attempt > 0
            self.port.write(encode_frame(self.seq, cmd, data))
            answer = self._wait(cmd, timeout)
            if answer is not None:
                if answer[0]:
                    raise BoardError(ERRORS.get(answer[0], f"error {answer[0]}"))
                return answer[1:]
        raise BoardError("no answer; does this app include command_server?")

    def _wait(self, cmd, timeout):
        received = b""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not self.port.in_waiting:
                time.sleep(0.002)
                continue
            received += self.port.read(self.port.in_waiting)
            *parts, received = received.split(b"\0")
            for part in parts:
                frame = decode_frame(part)
                if frame and frame[:2] == (self.seq, cmd | ANSWER) and frame[2]:
                    return frame[2]
        return None

    def ping(self):
        answer = self.request(CMD_PING)
        return {"protocol": answer[0], "app": answer[1:].decode()}

    def stats(self):
        return dict(zip(STATS, struct.unpack("<6I", self.request(CMD_STATS))))

    def reset(self, bootloader=False):
        # Once only: a repeat could reach the app after it has restarted.
        self.request(CMD_RESET, bytes([bootloader]), tries=1, timeout=2)


def main():
    parser = argparse.ArgumentParser(description="Send commands to a running rpitos app")
    parser.add_argument("port", help="console serial port, e.g. COM3")
    parser.add_argument("--baud", type=int, default=115200)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("ping", help="show which app is running")
    commands.add_parser("stats", help="show uptime and heap usage")
    reset = commands.add_parser("reset", help="restart the board")
    reset.add_argument("--bootloader", action="store_true", help="wait there for an update")
    args = parser.parse_args()

    import serial   # here, so the tests don't need it
    try:
        with serial.Serial(args.port, args.baud, timeout=1) as port:
            board = Board(port)
            if args.command == "reset":
                board.reset(args.bootloader)
                print("resetting")
            else:
                for name, value in getattr(board, args.command)().items():
                    print(f"{name:13} {value}")
    except (BoardError, serial.SerialException) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
