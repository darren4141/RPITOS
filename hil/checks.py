"""What each sample's output must look like on the real board.

Each check gets a Run and returns a list of problems; an empty list is a pass.
See docs.md for why checks search for values instead of whole lines.
"""

import re
import struct
import time
import zlib
from collections import namedtuple

# app:       console text from the moment the bootloader started the app
# telemetry: raw bytes from the telemetry UART, or None if it isn't connected
# seconds:   how long the app was watched
# lines:     (arrival time in s, line) for each line of console text
Run = namedtuple("Run", "app telemetry seconds lines", defaults=[()])

# needs: "telemetry" or "pca9685" if the check is pointless without it
# done:  text that ends the run early; `seconds` is then the time limit
# fault: the app must end with this fault report, and then reset
# board: extra check that sends commands, run only if everything else passed. Gets a
#        Board and a function returning the app's text so far, without the answers
Check = namedtuple("Check", "func seconds needs done board fault", defaults=[None] * 4)

RESET_TEXT = re.compile(r"boot: rpitos bootloader|bootstrap: starting")
FAULT_TEXT = re.compile(r"PC=\S+ A=\S+ S=\S+ K=\S+|EXCEPTION: .*")


# ── Helpers ───────────────────────────────────────────────────────────────────

def numbers(pattern, text):
    return [int(n) for n in re.findall(pattern, text)]


def counts_up(name, values, at_least):
    """Every value is one more than the last, and there are enough of them."""
    problems = []
    if len(values) < at_least:
        problems.append(f"{name}: seen {len(values)} times, expected at least {at_least:.0f}")
    for prev, cur in zip(values, values[1:]):
        if cur != prev + 1:
            problems.append(f"{name}: {prev} was followed by {cur}")
            break
    return problems


def every(name, times, period, tolerance, at_least):
    """Timestamps in ms are `period` apart."""
    problems = []
    if len(times) < at_least:
        problems.append(f"{name}: seen {len(times)} times, expected at least {at_least:.0f}")
    for prev, cur in zip(times, times[1:]):
        if abs(cur - prev - period) > tolerance:
            problems.append(f"{name}: {cur - prev} ms between {prev} and {cur}, expected {period}")
            break
    return problems


def common(run, expected_fault=None):
    """Checks that apply to every app."""
    if expected_fault:
        return ends_in_fault(run.app, expected_fault)
    problems = []
    fault = FAULT_TEXT.search(run.app)
    if fault:
        problems.append(f"CPU fault: {fault.group(0)}")
    if RESET_TEXT.search(run.app):
        problems.append("the board reset while the app was running")
    return problems


def ends_in_fault(app, expected):
    problems = []
    faults = FAULT_TEXT.findall(app)
    reports = re.findall(r"FAULT: (.*?)\r", app)
    if len(faults) != 1 or reports != [expected]:
        problems.append(f"expected one fault, '{expected}', but got {reports or faults or 'none'}")
    if not RESET_TEXT.search(app.partition("FAULT: ")[2]):
        problems.append("the board did not reset after the fault")
    return problems


# ── Samples ───────────────────────────────────────────────────────────────────

def queue_and_semaphore(run):
    app, s = run.app, run.seconds
    received = re.findall(r"Task 4 \| recv \[(\d+)\] msg = (\d+)", app)
    problems = counts_up("queue send", numbers(r"Task 1 \| sent (\d+)", app), 2 * s)
    problems += counts_up("queue receive", [int(n) for n, _ in received], 2 * s)
    problems += counts_up("semaphore take", numbers(r"semaphore taken - (\d+)", app), s / 2)
    problems += counts_up("stack monitor", numbers(r"\((\d+)\) Task 5", app), 2 * s)
    wrong = [f"[{n}] = {msg}" for n, msg in received if int(msg) != int(n) - 1]
    if wrong:
        problems.append(f"queue delivered the wrong message: {wrong[0]}")
    return problems


def full_demo(run):
    problems = queue_and_semaphore(run)
    if "dma: selftest OK" not in run.app:
        problems.append("DMA self-test did not pass")
    return problems


def full_demo_commands(board, app_text):
    """Commands are answered while the app prints, and don't disturb its output."""
    if board.ping() != {"protocol": 1, "app": "full_demo"}:
        return [f"ping: got {board.ping()}"]
    uptimes = [board.stats()["uptime_ms"] for _ in range(100)]
    problems = []
    if any(b <= a for a, b in zip(uptimes, uptimes[1:])):
        problems.append("stats: uptime did not increase")
    if board.retries > 5:
        problems.append(f"commands: {board.retries} of 101 had to be sent again")
    time.sleep(1)
    return problems + full_demo(Run(app_text(), None, 10))


def preemption(run):
    # LOW prints faster than the UART can send, so lines go missing by design.
    app, s = run.app, run.seconds
    problems = []
    ticks = [(int(t), int(n)) for t, n in re.findall(r"\[ *(\d+)\] MID : tick (\d+)\r", app)]
    if len(ticks) < 5 * (s - 2):
        problems.append(f"MID: only {len(ticks)} ticks seen while LOW was busy")
    for (t1, n1), (t2, n2) in zip(ticks, ticks[1:]):
        if n2 <= n1 or abs((t2 - t1) - 50 * (n2 - n1)) > 5 * (n2 - n1):
            problems.append(f"MID: tick {n1} at {t1} ms, then tick {n2} at {t2} ms; expected 50 ms each")
            break
    high = numbers(r"\[ *(\d+)\] HIGH\r", app)
    if len(high) < s / 1.3 / 2:
        problems.append(f"HIGH: only ran {len(high)} times")
    if len(re.findall(r"\] LOW\r", app)) < 100:
        problems.append("LOW: hardly ran")
    return problems


def mutex_inheritance(run):
    app = run.app
    blocked = {int(n): int(t) for t, n in
               re.findall(r"\[ *(\d+)\] HIGH: \[round (\d+)\] blocking", app)}
    acquired = {int(n): int(t) for t, n in
                re.findall(r"\[ *(\d+)\] HIGH: \[round (\d+)\] acquired", app)}
    mid = numbers(r"\[ *(\d+)\] MID : tick", app)
    low = [(int(t), int(p)) for t, p in
           re.findall(r"\[ *(\d+)\] LOW : working\.\.\. \(priority=(\d+)", app)]

    problems = []
    if len(acquired) < 2:
        problems.append(f"HIGH got the mutex {len(acquired)} times, expected at least 2")
    for n in sorted(blocked.keys() & acquired.keys()):
        start, end = blocked[n], acquired[n]
        early = [t for t in mid if start + 1 < t < end]
        if early:
            problems.append(f"round {n}: MID ran at {early[0]} ms while LOW should have been boosted")
        held = [p for t, p in low if start + 1 < t < end]
        if len(held) < 10:
            problems.append(f"round {n}: LOW printed {len(held)} times while HIGH waited, expected 10 or more")
        elif set(held) != {3}:
            problems.append(f"round {n}: LOW ran at priority {sorted(set(held))} while HIGH waited, expected 3")
    if set(numbers(r"LOW : acquired \(priority=(\d+)", app)) != {1}:
        problems.append("LOW did not go back to priority 1 after releasing the mutex")
    return problems


def software_timer(run):
    before, stopped, after = run.app.partition("[demo] fast timer STOPPED")
    if not stopped:
        return ["the demo never reached the point where it stops the fast timer (8 s)"]

    def fired(name, text):
        return numbers(r"\[ *(\d+) ms\] " + name, text)

    problems = every("fast timer", fired("fast", before), 500, 5, 14)
    problems += every("medium timer", fired("medium", run.app), 1000, 5, 9)
    problems += every("slow timer", fired("slow", before), 2000, 5, 3)
    if fired("fast", after):
        problems.append("fast timer still fired after it was stopped")
    if not fired("slow", after):
        problems.append("slow timer did not fire after it was reset")
    one_shot = fired("one-shot", run.app)
    if len(one_shot) != 1:
        problems.append(f"one-shot timer fired {len(one_shot)} times, expected once")
    if len(fired("  spawned one-shot", run.app)) < 3:
        problems.append("spawned one-shot timers did not keep firing")
    return problems


def multicore_blink(run):
    problems = []
    periods = {"core 1 task16": 1000, "core 1 task20": 500, "core 1 task21": 250,
               "core 0 taskA": 1000, "core 0 taskB": 700}
    for task, period in periods.items():
        expected = run.seconds * 1000 / period
        problems += counts_up(task, numbers(task + r": message (\d+)", run.app), expected * 0.7)
        stamps = [(int(n), int(t)) for n, t in
                  re.findall(task + r": message (\d+) @ (\d+) ms", run.app)]
        for (n1, t1), (n2, t2) in zip(stamps, stamps[1:]):
            if abs((t2 - t1) - period * (n2 - n1)) > 0.05 * period * (n2 - n1):
                problems.append(f"{task}: message {n1} at {t1} ms, then {n2} at {t2} ms; "
                                f"expected {period} ms each")
                break
    return problems


def multicore_full_demo(run):
    app, s = run.app, run.seconds
    shared = re.findall(r"core (\d): shared counter now (\d+)", app)
    problems = counts_up("shared counter", [int(n) for _, n in shared], s)
    for core in "012":
        if core not in {c for c, _ in shared}:
            problems.append(f"core {core} never got the shared mutex")

    ping = numbers(r"ping (\d+) sent", app)
    pong = numbers(r"pong (\d+) received", app)
    problems += counts_up("semaphore ping", ping, s)
    problems += counts_up("semaphore pong", pong, s)
    if abs(len(ping) - len(pong)) > 1:
        problems.append(f"{len(ping)} pings but {len(pong)} pongs")
    problems += counts_up("queue send", numbers(r"sent msg (\d+)", app), 3 * s)
    problems += counts_up("queue receive", numbers(r"received msg (\d+)", app), 3 * s)

    # Producer and consumer take strict turns; one full turn is at least 2.5 s.
    steps = re.findall(r"(produced|processing) batch (\d+)|batch (\d+) (done|acked)", app)
    turns = [(a or d, int(b or c)) for a, b, c, d in steps]
    order = ["produced", "processing", "done", "acked"]
    expected = [(order[i % 4], i // 4) for i in range(len(turns))]
    if len(turns) < 8:
        problems.append(f"handshake: only {len(turns) // 4} turns in {s} s")
    for got, want in zip(turns, expected):
        if got != want:
            problems.append(f"handshake: got {got[0]} {got[1]}, expected {want[0]} {want[1]}")
            break

    if run.telemetry is not None:
        problems += telemetry(run.telemetry, s)
    return problems


def pwm_fade_demo(run):
    if "breathing channels 4 and 5" not in run.app:
        return ["the PCA9685 did not initialise"]
    return []


# ── Test apps ─────────────────────────────────────────────────────────────────

MEMORY_CASES = ["heap", "churn", "slots", "delete", "owner", "join", "race"]


LOCKS_CASES = ["sem_order", "mutex_order", "mutex_timeout", "mutex_errors",
               "boost_drop", "boost_two", "boost_busy", "mutex_race"]


def test_cases(app, name, cases):
    problems = re.findall(r"FAIL \w+: line \d+", app)[:10]
    passed = re.findall(r"case (\w+): pass", app)
    problems += [f"case {case} did not pass" for case in cases if case not in passed]
    if not re.search(rf"{name}: done, 0 failed", app):
        problems.append("the app did not report that every case passed")
    return problems


def test_locks(run):
    problems = test_cases(run.app, "locks", LOCKS_CASES)
    # As in test/memory, the race must produce both outcomes to mean anything.
    race = re.search(r"race: locked (\d+), timeouts (\d+)", run.app)
    if race and min(int(n) for n in race.groups()) < 100:
        problems.append(f"race: too few events to mean anything ({race.group(0)})")
    return problems


TIMING_CASES = ["early_tick", "create_switch", "missed_ticks"]
CLOCK_LOADS = ["idle", "switching", "masked"]
MAX_SKEW = 0.05   # percent


def skew(times, values):
    """How much faster than `times` the clock `values` runs, in percent (least squares)."""
    mean_t, mean_v = sum(times) / len(times), sum(values) / len(values)
    slope = (sum((t - mean_t) * (v - mean_v) for t, v in zip(times, values))
             / sum((t - mean_t) ** 2 for t in times))
    return (slope - 1) * 100


def test_timing(run):
    problems = test_cases(run.app, "timing", TIMING_CASES)
    print("      Skew vs PC      Ticks    Counter")
    for load in CLOCK_LOADS:
        readings = [(arrived, int(m[1]) / 1e3, int(m[2]) / 1e6) for arrived, line in run.lines
                    if (m := re.search(rf"clock {load} (\d+) (\d+)", line))]
        if len(readings) < 95:
            problems.append(f"{load}: {len(readings)} clock readings, expected 101")
            continue
        arrived, ticks, counter = zip(*readings)
        tick_skew, counter_skew = skew(arrived, ticks), skew(arrived, counter)
        print(f"      {load:<10} {tick_skew:>+9.3f}% {counter_skew:>+9.3f}%")
        if abs(counter_skew) > MAX_SKEW:
            problems.append(f"{load}: the hardware counter is off by {counter_skew:+.3f}%, so this "
                            "measurement can't be trusted")
        elif abs(tick_skew) > MAX_SKEW:
            problems.append(f"{load}: ticks are off by {tick_skew:+.3f}%, allowed {MAX_SKEW}%")
    return problems


WAKEUPS_CASES = ["semaphore", "other_cores", "mutex", "boost", "drop", "masked", "lower", "storm"]
WAKES = ["idle_0to1", "idle_1to0", "busy_0to1", "busy_1to0",
         "idle_0to2", "idle_2to0", "idle_0to3", "idle_3to0", "busy_2to3", "busy_3to2",
         "mutex_0to1", "mutex_1to0", "boost_0to1", "drop_0to1", "masked_0to1"]
MAX_WAKE_US = 100    # a missed wake-up waits for the next tick, up to 1000 us
MAX_STORM_US = 500   # a round trip is two wake-ups, sharing both cores with another pair


def test_wakeups(run):
    problems = test_cases(run.app, "wakeups", WAKEUPS_CASES)
    print("      Wake-up (us)      Min       Avg       Max")
    for name in WAKES:
        found = re.search(rf"wake {name} (\d+) (\d+) (\d+)", run.app)
        if not found:
            problems.append(f"{name}: not measured")
            continue
        low, average, high = (int(n) / 1e3 for n in found.groups())
        print(f"      {name:<12} {low:>8.1f}  {average:>8.1f}  {high:>8.1f}")
        if high > MAX_WAKE_US:
            problems.append(f"{name}: a wake-up took {high:.1f} us, allowed {MAX_WAKE_US}")
    for pair, rounds, ms, worst in re.findall(r"storm (\d): rounds (\d+) in (\d+) ms, worst (\d+)",
                                              run.app):
        slowest = int(worst) / 1e3
        print(f"      storm {pair}: {rounds} round trips in {ms} ms, slowest {slowest:.1f} us")
        if slowest > MAX_STORM_US:
            problems.append(f"storm {pair}: a round trip took {slowest:.1f} us, allowed {MAX_STORM_US}")
    return problems


def test_memory(run):
    app = run.app
    problems = test_cases(app, "memory", MEMORY_CASES)

    # One reading at the start, then one after each case.
    heap = re.findall(r"heap: free (\d+), largest (\d+)", app)
    if len(heap) != len(MEMORY_CASES) + 1:
        problems.append(f"{len(heap)} heap readings, expected {len(MEMORY_CASES) + 1}")
    for name, reading in zip(MEMORY_CASES, heap[1:]):
        if reading != heap[0]:
            problems.append(f"after case {name}: {reading[0]} bytes free, largest {reading[1]}; "
                            f"started with {heap[0][0]} and {heap[0][1]}")
            break

    # The race case proves nothing if waits never both succeed and time out.
    race = re.search(r"race: given (\d+), taken (\d+), timeouts (\d+)", app)
    if race and min(int(n) for n in race.groups()) < 100:
        problems.append(f"race: too few events to mean anything ({race.group(0)})")
    return problems


def test_memory_commands(board, app_text):
    stats = board.stats()
    printed = re.findall(r"heap: free (\d+), largest (\d+), lowest (\d+)", app_text())[-1]
    asked = tuple(str(stats[key]) for key in ("free", "largest_free", "lowest_free"))
    if asked != printed:
        return [f"stats: heap free, largest, lowest are {asked}, but the app printed {printed}"]

    # The app's banner comes back once it has restarted.
    board.reset()
    deadline = time.monotonic() + 10
    while app_text().count("=== test/memory ===") < 2:
        if time.monotonic() > deadline:
            return ["reset: the app did not start again"]
        time.sleep(0.05)
    return []


# ── Telemetry UART ────────────────────────────────────────────────────────────

HEARTBEAT, TICK_STATE = 0, 2


def parse_frames(data):
    """Return ([(type, seq, payload)], bytes skipped after the first good frame)."""
    frames, skipped, i = [], 0, 0
    while i + 10 <= len(data):
        size = 10 + int.from_bytes(data[i + 3:i + 5], "big")
        if data[i] == 0xA5 and size <= 74:
            if i + size > len(data):
                break   # cut off by the end of the capture
            body, end = data[i:i + size - 5], data[i + size - 5:i + size]
            if end == struct.pack("<I", zlib.crc32(body)) + b"\x5A":
                frames.append((body[1], body[2], bytes(body[5:])))
                i += size
                continue
        skipped += bool(frames)
        i += 1
    return frames, skipped


def telemetry(data, seconds):
    frames, skipped = parse_frames(data)
    if not frames:
        return [f"telemetry: no valid packets in {len(data)} bytes"]
    problems = []
    if skipped > len(data) / 100:
        problems.append(f"telemetry: {skipped} of {len(data)} bytes were not part of a valid packet")
    beats = [int.from_bytes(p, "big") for kind, _, p in frames if kind == HEARTBEAT]
    problems += counts_up("telemetry heartbeat", beats, 5 * seconds)
    cores = {p[0] for kind, _, p in frames if kind == TICK_STATE}
    if cores != {0, 1, 2, 3}:
        problems.append(f"telemetry: scheduler ticks only from cores {sorted(cores)}")
    return problems


MMU_CASES = ["map", "no_write_and_run", "cores", "lock", "ring", "dma", "dma_sync", "uncached",
             "emmc", "emmc_unaligned", "emmc_write", "mailbox", "icache", "dcache", "timer"]


def test_mmu(run):
    problems = test_cases(run.app, "mmu", MMU_CASES)
    if "PIO fallback" in run.app:
        problems.append("eMMC DMA failed, so the slower copy by the CPU was used")
    return problems


CHECKS = {
    "full_demo": Check(full_demo, 10, board=full_demo_commands),
    "heavy_overlap": Check(queue_and_semaphore, 10),
    "preemption": Check(preemption, 8),
    "mutex_inheritance": Check(mutex_inheritance, 10),
    "software_timer": Check(software_timer, 12),
    "multicore_blink": Check(multicore_blink, 8),
    "multicore_full_demo": Check(multicore_full_demo, 15),
    "pwm_fade_demo": Check(pwm_fade_demo, 5, "pca9685"),
    "test/memory": Check(test_memory, 60, done=r"memory: done, \d+ failed\r\n",
                         board=test_memory_commands),
    "test/locks": Check(test_locks, 60, done=r"locks: done, \d+ failed\r\n"),
    "test/timing": Check(test_timing, 60, done=r"timing: done, \d+ failed\r\n"),
    # Not last: it ends in a crash, and would repeat that until the next update.
    # 75 s: if it hangs, its own 60 s limit resets the board first.
    "test/mmu": Check(test_mmu, 75, fault="interrupt stack overflow, core 0"),
    "test/wakeups": Check(test_wakeups, 60, done=r"wakeups: done, \d+ failed\r\n"),
}
