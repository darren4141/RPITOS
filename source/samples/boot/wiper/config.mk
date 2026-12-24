# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := gpio uart emmc crc

SAMPLE_STARTUP := bootloader_startup.s

# UART_MINIMAL also keeps deps.mk from pulling in the RTOS.
SAMPLE_EXTRA_CFLAGS := -march=armv8-a+crc -DUART_MINIMAL
