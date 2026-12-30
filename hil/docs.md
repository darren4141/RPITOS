# hil

Hardware-in-the-loop tests. A laptop flashes each RTOS sample onto a real CM4
over UART, reads what it prints, and checks it. Runs on every push through GitHub
Actions, or by hand over SSH.

| File | Purpose |
|---|---|
| `hil.py` | Flashes, records and reports. Uses `scripts/dfu_flash.py` for the transfer |
| `checks.py` | What each sample's output must look like |
| `setup.sh` | Prepares a Linux laptop |
| `../.github/workflows/hil.yml` | Builds and tests on the laptop |

## Wiring

Two **3.3 V** USB-to-UART adapters. 5 V levels damage the CM4.

| CM4 | 40-pin header | Adapter |
|---|---|---|
| GPIO14 (TXD0) | pin 8 | console RX |
| GPIO15 (RXD0) | pin 10 | console TX |
| GPIO12 (TXD5) | pin 32 | telemetry RX |
| GND | pin 6 | GND of both adapters |

The console runs at 115200 baud and carries flashing and printed output. Telemetry is
921600 baud, output only, and only `multicore_full_demo` uses it.

The board needs a working bootstrap and bootloader before the first run
(`source/arch/arm64/docs.md`, "Installing on a CM4").

## Setting up a Linux laptop

Ubuntu 24.04 or later is the simplest choice, since it has the same compiler as CI.

1. Clone the repo, then list the ports. Plug in one adapter at a time to see which is which:

   ```bash
   git clone https://github.com/darren4141/RPITOS.git ~/rpitos && cd ~/rpitos
   sudo bash hil/setup.sh
   ```

2. Run it again with the ports, then reboot:

   ```bash
   sudo bash hil/setup.sh --console /dev/serial/by-path/AAA --telemetry /dev/serial/by-path/BBB
   ```

   Add `--arch arm32` if the board runs the 32-bit bootloader, and `--pca9685` if a
   PCA9685 is wired up. It installs the tools, writes `/etc/rpitos-hil.ini`, creates
   the `hil-runner` account and stops the laptop from sleeping.

3. Try it:

   ```bash
   make ARCH=arm64 -j4
   python3 hil/hil.py full_demo
   ```

Ports are named by USB socket because CP2102 adapters usually all have the serial
number `0001`. Moving an adapter to another socket means running step 2 again.

## Setting up a Windows laptop

Install Python 3.12 for all users, pyserial (`py -m pip install pyserial`, as
administrator) and the CP210x driver.

Then install the build tools:

- [Git for Windows](https://gitforwindows.org), which includes the Bash the build runs in.
- `make.exe` from the [xPack Windows Build Tools](https://github.com/xpack-dev-tools/windows-build-tools-xpack/releases).
  Copy only that file: the package's own `sh.exe` would get in the way of Git's.
- [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads)
  13.3.Rel1, `aarch64-none-linux-gnu` for Windows. In its `bin` folder, copy
  `aarch64-none-linux-gnu-gcc.exe` to `aarch64-linux-gnu-gcc.exe`, the name the Makefile
  uses. Do the same for `as`, `ld`, `objcopy` and `objdump`.

Add the folders of `make.exe` and the compiler to the system `Path`, then restart the
laptop. Build in Git Bash with `make ARCH=arm64`.

Create `C:\ProgramData\rpitos-hil.ini`:

```ini
[rig]
console = COM3
arch = arm64
```

Add `telemetry = COM4` and `pca9685 = yes` if they are connected. COM numbers can change
when an adapter moves to another USB socket. Turn off sleep and the lid-close action.
Windows Update can still restart the laptop during a test.

## Using it over SSH

These commands are for a Linux laptop.

From the development PC, once (use `ssh-keygen` first if there is no key yet):

```bash
ssh-copy-id you@laptop
```

Test a pushed branch:

```bash
ssh you@laptop 'cd ~/rpitos && git fetch && git checkout --detach origin/BRANCH && make ARCH=arm64 -j4 && python3 hil/hil.py full_demo'
```

Test local changes without committing. Run this in WSL, where the compiler is:

```bash
make ARCH=arm64 -j8
rsync -a --include='*/' --include='*.img' --exclude='*' build/ you@laptop:rpitos/build/
ssh you@laptop 'cd ~/rpitos && python3 hil/hil.py full_demo'
```

This works on the local network. From elsewhere, use a VPN such as Tailscale rather
than opening the SSH port on the router.

The first program to open the ports gets the board. `hil.py` stops with an error if it
is in use, or waits with `--wait SECONDS`. `dfu_flash.py` does not take this lock, so
don't use it while a job is running.

## Connecting GitHub

1. Do "Security" below first.
2. On GitHub, open Settings > Actions > Runners > New self-hosted runner > Linux.
3. On the laptop, become the CI account and go to its home folder:

   ```bash
   sudo -iu hil-runner
   ```

   Run the page's Download commands. For `config.sh`, add the label the workflow looks for:

   ```bash
   ./config.sh --url https://github.com/darren4141/RPITOS --token TOKEN_FROM_THE_PAGE --labels rpitos-hil --unattended
   exit
   ```

4. Install it as a service, so it starts with the laptop:

   ```bash
   sudo bash -c 'cd /home/hil-runner/actions-runner && ./svc.sh install hil-runner && ./svc.sh start'
   ```

On Windows, choose Windows on that page and run its Download commands in an
administrator PowerShell. This replaces steps 3 and 4; the service runs as the limited
`NETWORK SERVICE` account:

```powershell
.\config.cmd --url https://github.com/darren4141/RPITOS --token TOKEN_FROM_THE_PAGE --labels rpitos-hil --runasservice --unattended
```

Every push then builds the 64-bit images on the laptop and tests them on the board. The
result shows on the commit and its pull request.

## Blocking merges on a failed test

Once `hil.yml` is on `master` and has passed there, open Settings > Rules > Rulesets, edit
the rule for `master`, and add `hil` to its required status checks.

- Keep `build-samples` required too. It builds both architectures on GitHub's machines.
- Don't add `hil` before `hil.yml` is on `master`: branches without the file never
  report the check, so they could not merge.
- If the laptop is off, merging waits. A job that waits a day is cancelled.
- The test runs the branch as pushed, not the result of merging it.
- Pull requests from forks never get this check, so push their commits to a branch here
  after reviewing them.

## Security

The repo is public, so anyone can open a pull request that adds a workflow asking for
this runner. Leaving `pull_request` out of `hil.yml` does not stop that, because the
pull request can bring its own workflow file.

**Set Settings > Actions > General > Approval for running fork pull request workflows
to "Require approval for all external contributors"**, and read the workflow changes
before approving a run. The default only asks for first-time contributors.

As a second layer, jobs run under a limited account without administrator rights. It can
still reach the local network, so keep nothing private on the laptop.

## Results

| Exit code | Meaning |
|---|---|
| 0 | Everything passed |
| 1 | A sample ran but its output was wrong, or it crashed or reset |
| 2 | The rig: port missing or busy, image not built, or the board did not take the image |

Full output of each sample is saved in `build/hil/`, and as `hil-logs` on the GitHub run.

## When the board stops responding

A broken app recovers by itself: the watchdog resets the board, and the bootloader
listens for an update on every boot. This needs a bootloader with the recovery window
(`source/samples/boot/bootloader/README.md`, "Recovering from a broken app", which also
lists what it cannot recover). With an older one, an app that hangs before
`watchdog_init()` stays hung until someone power-cycles the board.

## Adding a check

Add a function to `checks.py` and an entry in `CHECKS`. `hil.py` prints a note for any
RTOS sample without one.

Search for values, not whole lines. `uart_printf()` sends 31 characters at a time, so
another core's output can land in the middle of a line, and bytes are dropped when the
transmit buffer is full. `preemption` does that on purpose.

The boot images are not tested on their own: flashing a broken bootloader would leave
the board needing its boot partition rewritten. Every run does use the installed
bootloader's update path.
