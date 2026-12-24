# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := gpio uart emmc crc

# Uses its own startup.s, picked up automatically by the Makefile.

# Boot-sequence telemetry: links the unlocked, no-RTOS senders
# (telemetry_boot.c), not the app-side SAMPLE_TELEMETRY path.
SAMPLE_TELEMETRY_BOOT := 1

# UART_MINIMAL also keeps deps.mk from pulling in the RTOS.
SAMPLE_EXTRA_CFLAGS := -march=armv8-a+crc -DUART_MINIMAL -DRTOS_TELEMETRY
