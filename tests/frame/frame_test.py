"""Checks that the C and Python framing agree: make test"""

import random
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from board import decode_frame, encode_frame  # noqa: E402

MAX_DATA = 260
TRIGGER = bytes.fromhex("DF00DF00")

rng = random.Random(1)
frames = [(1, 2, b""), (0, 0, b""), (0xDF, 0xDF, TRIGGER * 60)]
for size in range(MAX_DATA + 1):   # every size, with few, many and only zeros
    frames.append((size % 256, 1, bytes(rng.randrange(1, 256) for _ in range(size))))
    frames.append((size % 256, 2, bytes(rng.choice((0, 0, 0xDF, 7)) for _ in range(size))))
    frames.append((size % 256, 3, bytes(size)))

encoded = [encode_frame(*frame) for frame in frames]
damaged = []
for wire in rng.sample(encoded, 300):
    inner = bytearray(wire[1:-1])
    inner[rng.randrange(len(inner))] ^= 1 << rng.randrange(8)
    damaged += [bytes(inner), wire[1:-2], bytes(rng.randrange(256) for _ in range(rng.randrange(600)))]

lines = [f"e {bytes(f[:2]).hex()}{f[2].hex()}" for f in frames]
lines += [f"d {wire[1:-1].hex()}" for wire in encoded]
lines += [f"d {wire.hex()}" for wire in damaged]
lines += [f"e 0102{bytes(MAX_DATA + 1).hex()}"]
out = subprocess.run([sys.argv[1]], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True)
answers = iter(out.stdout.split("\n"))

for frame, wire in zip(frames, encoded):
    assert next(answers) == wire.hex(), f"C encodes {frame} differently"
    assert wire[0] == wire[-1] == 0 and 0 not in wire[1:-1]
    assert TRIGGER not in wire + wire
    assert decode_frame(wire[1:-1]) == frame
for frame in frames:
    assert next(answers) == f"{bytes(frame[:2]).hex()}{frame[2].hex()}", f"C decodes {frame} differently"
for wire in damaged:
    assert next(answers).startswith("error"), f"C accepted a damaged frame: {wire.hex()}"
    assert decode_frame(wire) is None, f"Python accepted a damaged frame: {wire.hex()}"
assert next(answers) == "", "C encoded a frame that is too large"

print(f"frame: all tests passed ({len(frames)} frames, {len(damaged)} damaged)")
