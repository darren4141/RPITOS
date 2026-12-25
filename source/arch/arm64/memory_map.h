#ifndef MEMORY_MAP_H
#define MEMORY_MAP_H

// No BOOTLOADER_START_ADDR: the boot chain is 32-bit only, so 64-bit apps are
// loaded directly by the GPU firmware. See docs.md.
#define APP_START_ADDR        0x80000   // GPU loads kernel8.img here
#define BOOT_FLAGS_START_ADDR 0x7F000   // must match .shared_flags in app.ld
#define CORE_MAILBOX_ADDR     0x7F300   // must match startup.s

#endif
