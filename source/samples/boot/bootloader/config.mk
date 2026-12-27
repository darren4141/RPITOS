# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := uart emmc jtag watchdog boot boot_flags dfu_receive

# Boot-sequence telemetry: links the unlocked, no-RTOS senders
# (telemetry_boot.c), not the app-side SAMPLE_TELEMETRY path.
SAMPLE_TELEMETRY_BOOT := 1

# The *_MINIMAL flags also keep deps.mk from pulling in the RTOS.
SAMPLE_EXTRA_CFLAGS := -march=armv8-a+crc -DUART_MINIMAL -DWATCHDOG_MINIMAL -DRTOS_TELEMETRY

# Shown in the startup message.
SAMPLE_BUILD_ID := 1
