/* Linker script shared by every 64-bit app, and by bootstrap and wiper, which
   the firmware loads at the same address. */
ENTRY(_start)

SECTIONS {
	/* Below the image; must match BOOT_FLAGS_START_ADDR in memory_map.h.
	   The core mailbox (CORE_MAILBOX_ADDR) is in the same page. */
	.shared_flags 0x7F000 (NOLOAD) : {
		_shared_flags_start = .;
		*(.shared_flags)
		_shared_flags_end = .;
	}
	ASSERT(. <= 0x7F300, "shared flags overlap the core mailbox")

	.init 0x80000 : {
		KEEP(*(.init))
	}

	.text : ALIGN(16) {
		*(.text)
		*(.text.*)
	}

	/* Code, constants and data start on new 4 KB pages, so the MMU can protect
	   each differently. */
	.rodata : ALIGN(0x1000) {
		_rodata_start = .;
		*(.rodata)
		*(.rodata.*)
	}

	.data : ALIGN(0x1000) {
		_data_start = .;
		*(.data)
		*(.data.*)
	}

	/* startup.s clears this 8 bytes at a time */
	.bss (NOLOAD) : ALIGN(16) {
		_bss_start = .;
		/* Memory shared with DMA and the GPU, in pages of its own: see UNCACHED in arch.h */
		. = ALIGN(0x1000);
		_uncached_start = .;
		*(.bss.uncached)
		. = ALIGN(0x1000);
		_uncached_end = .;
		*(.bss)
		*(.bss.*)
		*(COMMON)
		. = ALIGN(16);
		_bss_end = .;
	}

	/* Per-core stacks, core 0 at the top. Each has an unused 4 KB page below it for
	   the MMU to guard. Sizes must match memory_map.h, common.s and startup.s. */
	.stacks (NOLOAD) : ALIGN(0x1000) {
		. += 4 * (0x1000 + 0x3000); _boot_stack_top = .;
		. += 4 * (0x1000 + 0x1000); _irq_stack_top = .;
	}
	ASSERT(!DEFINED(mmu_init) || . <= 0x200000, "mmu.c only maps the first 2 MB")

	.debug_info     0 : { *(.debug_info) }
	.debug_abbrev   0 : { *(.debug_abbrev) }
	.debug_line     0 : { *(.debug_line) }
	.debug_line_str 0 : { *(.debug_line_str) }
	.debug_str      0 : { *(.debug_str) }
	.debug_loc      0 : { *(.debug_loc) }
	.debug_loclists 0 : { *(.debug_loclists) }
	.debug_ranges   0 : { *(.debug_ranges) }
	.debug_rnglists 0 : { *(.debug_rnglists) }
	.debug_aranges  0 : { *(.debug_aranges) }
	.debug_frame    0 : { *(.debug_frame) }
	.comment        0 : { *(.comment) }

	/DISCARD/ : {
		*(*)
	}
}
