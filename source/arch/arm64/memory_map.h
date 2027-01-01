#ifndef MEMORY_MAP_H
#define MEMORY_MAP_H

// The bootstrap is only needed until the bootloader runs, so apps load over it.
// That lets one app image work both as kernel8.img and through the bootloader.
#define BOOTSTRAP_START_ADDR  0x80000   // GPU loads bootstrap here (kernel8.img)
#define BOOTLOADER_START_ADDR 0x10000   // bootstrap loads bootloader here
#define BOOT_FLAGS_START_ADDR 0x7F000   // must match .shared_flags in app.ld, bootloader.ld
#define APP_START_ADDR        0x80000   // bootloader loads app here
#define CORE_MAILBOX_ADDR     0x7F300   // must match startup.s

// Each core's stacks, including the guard page below. Must match app.ld, common.s, startup.s.
#define STACK_GUARD_SIZE      0x1000
#define BOOT_STACK_SLOT_SIZE  0x4000
#define IRQ_STACK_SLOT_SIZE   0x2000

// The 64-bit bootloader has its own eMMC slot, so the 32-bit one stays intact.
#define EMMC_BOOTLOADER_SLOT_OFFSET 512U

// Marker in every app image; must match the .word in startup.s.
#define DFU_APP_MAGIC         0x34364644U    // 'D' 'F' '6' '4'

#endif
