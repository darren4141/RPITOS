#!/usr/bin/env python3
"""Build and test this working copy on the HIL laptop, over SSH.

    python hil/remote.py                    # every sample
    python hil/remote.py full_demo          # just these; other hil.py options work too

Includes uncommitted changes. Logs are copied back to build/hil. Set the laptop once:

    git config rpitos.hil you@laptop

Exit code: as hil.py, or 1 if the build fails and 255 if SSH cannot connect.
"""

import io
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Runs on the laptop. Source arrives on stdin and the logs leave on stdout, so
# messages go to stderr. A new folder each time keeps overlapping runs apart.
REMOTE = r'''
import io, os, shutil, subprocess, sys, tarfile, tempfile
from pathlib import Path

source = io.BytesIO(sys.stdin.buffer.read())   # all of it: SSH hangs if any is left
work = Path(tempfile.mkdtemp(prefix="rpitos-hil-"))
try:
    with tarfile.open(fileobj=source) as tar:
        tar.extractall(work, filter="data")
    bash = "bash"
    if os.name == "nt":   # the build needs the Bash that comes with Git
        bash = str(Path(shutil.which("git")).parents[1] / "bin" / "bash.exe")
    print("building", file=sys.stderr, flush=True)
    build = subprocess.run([bash, "-c", f"make -s ARCH=arm64 -j{os.cpu_count()} --output-sync=target"],
                           cwd=work, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
    if build.returncode:
        sys.stderr.write(build.stdout.decode(errors="replace"))
        print("BUILD FAILED", file=sys.stderr)
        code = 1
    else:
        # Wait for the board if another run is using it.
        code = subprocess.run([sys.executable, "hil/hil.py", "--logs", "build/hil",
                               "--wait", "900", *ARGS],
                              cwd=work, stdin=subprocess.DEVNULL, stdout=sys.stderr).returncode
    logs = work / "build" / "hil"
    with tarfile.open(fileobj=sys.stdout.buffer, mode="w|") as tar:
        if logs.exists():
            tar.add(logs, ".")
finally:
    shutil.rmtree(work, ignore_errors=True)
sys.exit(code)
'''


# Git for Windows has its own ssh, which hangs on large replies.
SSH = r"C:\Windows\System32\OpenSSH\ssh.exe" if os.name == "nt" else "ssh"


def git(*args):
    return subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True,
                          encoding="utf-8").stdout


def pack():
    """Tar the tracked files, plus new ones that git does not ignore. Never old build output."""
    data = io.BytesIO()
    with tarfile.open(fileobj=data, mode="w") as tar:
        for name in sorted(set(git("ls-files", "-z", "-co", "--exclude-standard",
                                   "--", ".", ":!build").split("\0"))):
            if name and (ROOT / name).is_file():   # skips submodules and deleted files
                tar.add(ROOT / name, name)
    return data.getvalue()


def main():
    host = git("config", "rpitos.hil").strip()
    if not host:
        sys.exit("no laptop set: git config rpitos.hil you@laptop")

    changed = " + uncommitted changes" if git("status", "--porcelain", "--ignore-submodules", "--", ".", ":!build") else ""
    print(f"testing {git('rev-parse', '--short', 'HEAD').strip()}{changed} on {host}", flush=True)

    # The first line of stdin is the program, the rest is the source.
    program = repr(f"ARGS = {sys.argv[1:]!r}\n{REMOTE}").encode() + b"\n"
    run = subprocess.run([SSH, host, 'python -c "import sys; exec(eval(sys.stdin.buffer.readline()))"'],
                         input=program + pack(), stdout=subprocess.PIPE)
    if run.stdout:
        logs = ROOT / "build" / "hil"
        shutil.rmtree(logs, ignore_errors=True)
        logs.mkdir(parents=True)
        with tarfile.open(fileobj=io.BytesIO(run.stdout)) as tar:
            tar.extractall(logs, filter="data")
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
