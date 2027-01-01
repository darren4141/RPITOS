# Toolchain and flags for 32-bit ARM (AArch32, kernel7l.img).
ARCH_BITS   := 32
ARMGNU      ?= arm-none-eabi
ARCH_CFLAGS := -mcpu=cortex-a72 -marm -mno-unaligned-access

BUILD_DIR    := build
ARCH_SAMPLES := %
ARCH_EXCLUDED_SAMPLES := test/mmu   # needs the mmu component, which is 64-bit only

QEMU_CMD = qemu-system-arm -M raspi2b -kernel $(SAMPLE_OUT)/$(SAMPLE_BIN).elf
