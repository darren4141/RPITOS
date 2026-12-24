# Toolchain and flags for 32-bit ARM (AArch32, kernel7l.img).
ARMGNU      ?= arm-none-eabi
ARCH_CFLAGS := -mcpu=cortex-a72 -marm -mno-unaligned-access
