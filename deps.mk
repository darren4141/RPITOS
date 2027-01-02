# Direct link-time dependencies of each component. List only what the
# component itself calls; the Makefile follows the rest.
#
# scheduler has weak fallbacks for software_timer and dfu_trigger, so they are
# optional and deliberately not listed under it. A sample that wants DFU while
# running must list dfu_trigger itself.

# ── Drivers ──────────────────────────────────────────────────────────────────
DEPS_dma         := uart
DEPS_emmc        := uart
DEPS_gic         := companion_core
DEPS_i2c         := gpio mailbox
DEPS_jtag        := gpio
DEPS_mailbox     := uart
DEPS_mmu         := uart
DEPS_pwm_pca9685 := i2c scheduler uart
DEPS_reset       := companion_core gentimer gic gpio uart watchdog

ifneq ($(filter -DUART_MINIMAL,$(SAMPLE_EXTRA_CFLAGS)),)
DEPS_uart        := gpio
else
DEPS_uart        := gpio dma gic interrupts semaphore spinlock task
endif

ifneq ($(filter -DWATCHDOG_MINIMAL,$(SAMPLE_EXTRA_CFLAGS)),)
DEPS_watchdog    := crc emmc
else
DEPS_watchdog    := crc emmc companion_core scheduler semaphore software_timer task
endif

# ── Kernel ───────────────────────────────────────────────────────────────────
DEPS_companion_core := gic
DEPS_heap           := spinlock
DEPS_mutex          := scheduler spinlock
DEPS_queue          := heap semaphore spinlock
DEPS_scheduler      := companion_core gic interrupts spinlock uart
DEPS_semaphore      := scheduler spinlock
DEPS_software_timer := scheduler semaphore task
DEPS_spinlock       := companion_core
DEPS_task           := companion_core heap scheduler spinlock uart

# ── Boot ─────────────────────────────────────────────────────────────────────
DEPS_boot        := crc emmc uart
DEPS_dfu_receive := boot boot_flags crc dfu_trigger emmc uart watchdog

# dfu_trigger's task half is compiled out along with the buffered UART.
ifeq ($(filter -DUART_MINIMAL,$(SAMPLE_EXTRA_CFLAGS)),)
DEPS_dfu_trigger := boot_flags reset semaphore task uart
endif

# ── Libraries ────────────────────────────────────────────────────────────────
DEPS_command_server := crc dfu_trigger frame heap reset scheduler semaphore task uart
DEPS_frame        := crc
