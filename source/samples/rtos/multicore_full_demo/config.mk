# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := uart gentimer gic jtag watchdog scheduler task software_timer dfu_trigger \
                     gpio semaphore mutex queue companion_core boot_flags i2c pwm_pca9685

# Core 3 is dedicated to the telemetry publisher (see md/client/) — link
# telemetry.c and gate its instrumentation hooks/packet-emit code on.
SAMPLE_TELEMETRY    := 1
SAMPLE_EXTRA_CFLAGS := -DRTOS_TELEMETRY
