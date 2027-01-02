/* Linker script for the 64-bit bootloader. */
ENTRY(_start)

SECTIONS {
	.init 0x10000 : {
		KEEP(*(.init))
	}

	.text : ALIGN(16) {
		*(.text)
		*(.text.*)
	}

	.rodata : ALIGN(16) {
		*(.rodata)
		*(.rodata.*)
	}

	.data : ALIGN(16) {
		*(.data)
		*(.data.*)
	}

	/* startup.s clears this 8 bytes at a time */
	.bss (NOLOAD) : ALIGN(16) {
		_bss_start = .;
		_uncached_start = .;
		*(.bss.uncached)
		_uncached_end = .;
		*(.bss)
		*(.bss.*)
		*(COMMON)
		. = ALIGN(16);
		_bss_end = .;
	}

	.stacks (NOLOAD) : ALIGN(16) {
		. += 0x4000; _boot_stack_top = .;
	}
	ASSERT(. <= 0x7F000, "bootloader overlaps the shared flags")

	/* Must match BOOT_FLAGS_START_ADDR in memory_map.h */
	.shared_flags 0x7F000 (NOLOAD) : {
		_shared_flags_start = .;
		*(.shared_flags)
		_shared_flags_end = .;
	}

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
