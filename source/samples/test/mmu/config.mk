# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := uart gentimer gic jtag watchdog scheduler task software_timer dfu_trigger \
                     gpio semaphore spinlock companion_core dma emmc mailbox interrupts mmu
