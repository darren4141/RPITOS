# Components main.c uses directly; deps.mk adds whatever those need.
SAMPLE_COMPONENTS := uart gentimer gic jtag watchdog scheduler task software_timer dfu_trigger \
                     gpio heap mutex semaphore companion_core command_server
