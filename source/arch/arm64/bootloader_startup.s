// Startup for the 64-bit boot images: core 0 only, no interrupts. Cores 1-3
// stay in the firmware's spin loop until an app's startup.s releases them.

.include "common.s"

.section .init
.globl _start
_start:
    core_id x19
    cbnz x19, _hang                   // firmware only starts core 0 here

    // The firmware loads any kernel= image at 0x80000, whatever address it was
    // linked for. If this isn't ours, copy the image into place and start there.
    adr  x0, _start
    ldr  x1, =_start
    cmp  x0, x1
    b.eq 2f
    ldr  x2, =_bss_start
    mov  x3, x1
1:  ldp  x4, x5, [x0], #16
    stp  x4, x5, [x3], #16
    cmp  x3, x2
    b.lo 1b
    dsb  sy
    ic   iallu
    dsb  sy
    isb
    br   x1
2:
    enter_el1

    ldr  x0, =_boot_stack_top
    mov  sp, x0

    ldr  x0, =_bss_start
    ldr  x1, =_bss_end
1:  cmp  x0, x1
    b.hs 2f
    str  xzr, [x0], #8
    b    1b
2:
    bl   kmain
_hang:
    wfe
    b    _hang

.section .text
.balign 0x800
_vectors:
    .rept 4
    vector _bad_exception             // current EL, SP_EL0 (never used)
    .endr
    vector _sync_handler              // current EL, SP_EL1
    .rept 11
    vector _bad_exception             // no interrupts, no lower EL
    .endr
    .balign 0x80
