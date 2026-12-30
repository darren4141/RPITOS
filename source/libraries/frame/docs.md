# frame

Packs a command or answer so it can share the console UART with printed text.

```
[00] [ COBS: SEQ | CMD | DATA 0-260 | CRC32, low byte first ] [00]
```

COBS replaces every zero byte, so a zero only ever marks the start or end of a frame:

- Printed text has no zeros, so the host can lift frames out of it.
- After a damaged frame, both sides start again at the next zero.
- The update trigger `DF 00 DF 00` can't appear: a frame has at least 7 bytes between its
  zeros, and the trigger has one.

`scripts/board.py` does the same in Python. `make test` runs both over the same frames
(`tests/frame/`).
