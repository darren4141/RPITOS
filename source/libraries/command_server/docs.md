# command_server

Lets the host ask a running app about itself, over the console UART. Add `command_server`
to a sample's `config.mk` and call `command_server_start("name")`. From the PC:

```
python scripts/board.py COM3 stats
```

| Command | Request | Answer, after a status byte |
|---|---|---|
| `PING` 0x01 | - | protocol version, app name |
| `STATS` 0x02 | - | 32-bit values: uptime in ms, then heap total, free, lowest free, largest free, used blocks |
| `RESET` 0x03 | 0 normal, 1 into the bootloader | - (sent before resetting) |

Numbers are little-endian. An answer repeats the request's `SEQ` and sets the top bit of
its command. `frame/docs.md` describes the framing.

- **Lost messages.** The board never repeats anything; the host asks again when it gets no
  answer. A request that arrives while another is being answered is dropped.
- **Priority.** The task has the top priority but sleeps until a frame arrives, so it still
  answers when a less important task is stuck. Answering takes CPU time, so don't send
  commands while a test measures timing.
- **Updates.** The update trigger is checked first, by separate code, so this can't block one.
- **Resets count.** A normal reset looks like a watchdog reset to the bootloader. Resetting
  over and over before the app confirms its slot can cause a rollback.
- **No protection.** Anyone with the serial cable can reset the board. They could already
  replace its firmware.
