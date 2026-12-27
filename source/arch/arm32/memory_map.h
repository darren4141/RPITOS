#ifndef MEMORY_MAP_H
#define MEMORY_MAP_H

#define BOOTSTRAP_START_ADDR  0x8000    // GPU loads bootstrap here (kernel7l.img)
#define BOOTLOADER_START_ADDR 0x10000   // bootstrap loads bootloader here
#define BOOT_FLAGS_START_ADDR 0x88000   // shared RAM between bootloader and app
#define APP_START_ADDR        0x88400   // bootloader loads app here
#define CORE_MAILBOX_ADDR     0x88300

#define EMMC_BOOTLOADER_SLOT_OFFSET 0U

// Marker in every app image; must match the .word in startup.s.
#define DFU_APP_MAGIC         0x44465521U    // 'D' 'F' 'U' '!'

#endif
