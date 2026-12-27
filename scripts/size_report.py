#!/usr/bin/env python3
"""
size_report.py

Prints a Markdown table of every sample's size against the space it has.
Run after `make`; CI appends the output to the workflow run's summary page.

Boot images are measured as RAM used (code, data, bss and stacks), because
that is what their linker scripts limit. Apps are measured as image size
against their eMMC slot.
"""

import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# (load address, first address past the region) — must match the ASSERTs in
# each sample's linker script.
BOOT_REGIONS = {
    "boot/bootstrap":  (0x8000, 0x10000),
    "boot/wiper":      (0x8000, 0x10000),
    "boot/bootloader": (0x10000, 0x88000),
}

# EMMC_SECTOR_SIZE_APP in emmc.h, less the header sector.
APP_SLOT_BYTES = (16384 - 1) * 512


def ram_used(elf, start, end):
    out = subprocess.run(["arm-none-eabi-size", "-A", "-d", str(elf)],
                         check=True, capture_output=True, text=True).stdout
    top = start
    for line in out.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[1].isdigit() and fields[2].isdigit():
            size, addr = int(fields[1]), int(fields[2])
            if start <= addr < end:  # skips debug info and the shared flags region
                top = max(top, addr + size)
    return top - start


def main():
    print("### Sample sizes\n")
    print("| Sample | Measured | Used | Limit | % |")
    print("|---|---|--:|--:|--:|")
    for sample in json.loads((ROOT / "samples.json").read_text())["samples"]:
        name = sample.split("/")[1] + ("32" if sample in BOOT_REGIONS else "")
        base = ROOT / "build" / sample / name
        elf, img = base.with_suffix(".elf"), base.with_suffix(".img")
        if not (elf.exists() and img.exists()):
            print(f"| `{sample}` | **not built** | | | |")
            continue
        if sample in BOOT_REGIONS:
            start, end = BOOT_REGIONS[sample]
            kind, used, limit = "RAM", ram_used(elf, start, end), end - start
        else:
            kind, used, limit = "image", img.stat().st_size, APP_SLOT_BYTES
        print(f"| `{sample}` | {kind} | {used:,} | {limit:,} | {100 * used / limit:.1f}% |")


if __name__ == "__main__":
    main()
