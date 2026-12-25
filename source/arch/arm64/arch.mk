# Toolchain and flags for 64-bit ARM (AArch64, kernel8.img).
ARMGNU      ?= aarch64-linux-gnu
# strict-align: with the MMU off all RAM is Device memory, where unaligned
# accesses fault. general-regs-only: the context switch does not save FP/SIMD.
ARCH_CFLAGS := -mcpu=cortex-a72 -mstrict-align -mgeneral-regs-only -mno-outline-atomics \
               -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables

# Code and data share one segment on purpose: there is no MMU to separate them.
ARCH_LDFLAGS := --no-warn-rwx-segments

BUILD_DIR    := build/arm64
# The boot images are not ported; apps start directly as kernel8.img.
ARCH_SAMPLES := rtos/%

QEMU_CMD = qemu-system-aarch64 -M raspi4b -kernel $(SAMPLE_OUT)/$(SAMPLE_NAME).img
