# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := uart gentimer gic jtag watchdog scheduler task software_timer dfu_trigger \
                     gpio companion_core

# DMA TX stays disabled here (main.c's UartConfig.is_dma_enabled = false).
