// Startup, exception vectors and context switch for 64-bit apps. See docs.md.

.include "common.s"

.equ GICC_BASE,       0xFF842000
.equ LOCAL_IRQ_SRC,   0xFF800060      // ARM Local: core 0 IRQ source, 4 bytes per core
.equ LOCAL_MBOX0_CLR, 0xFF8000C0      // ARM Local: core 0 mailbox 0 read/clear, 16 bytes per core
.equ LOCAL_MBOX1_CLR, 0xFF8000C4      // same, mailbox 1
.equ CORE_MAILBOX,    0x7F300         // KEEP IN SYNC with CORE_MAILBOX_ADDR in memory_map.h
.equ SPIN_TABLE,      0xD8            // firmware armstub: core n waits on SPIN_TABLE + 8*n

.equ IRQ_STACK_SHIFT,  13             // 4 KB gap + 4 KB stack per core — KEEP IN SYNC with app.ld

.equ TIMER_INTID,     30              // non-secure physical timer
.equ FRAME_SIZE,      272             // x0-x30, elr, spsr, pad — KEEP IN SYNC with arch.h

// From the mmu component. In images without it, the linker removes these calls.
.weak mmu_init
.weak mmu_enable

// Clobbers x0. Needs the core number in x19.
.macro set_boot_stack
    ldr  x0, =_boot_stack_top
    sub  x0, x0, x19, lsl #BOOT_STACK_SHIFT
    mov  sp, x0
.endm

.section .init
.globl _start
_start:
    b    _reset
    // Marks this as a 64-bit app; the bootloader refuses images without it.
    // KEEP IN SYNC with DFU_APP_MAGIC in memory_map.h.
    .balign 0x20
    .word 0x34364644                  // 0x20: 'D' 'F' '6' '4'

_reset:
    core_id x19
    cbnz x19, _secondary_hang         // firmware only starts core 0 here

    enter_el1
    set_boot_stack

    ldr  x0, =_bss_start
    ldr  x1, =_bss_end
1:  cmp  x0, x1
    b.hs 2f
    str  xzr, [x0], #8
    b    1b
2:
    // Release cores 1-3 from the firmware's spin loop into _secondary_boot,
    // where they park until companion_core_start(). Clear the mailbox first.
    ldr  x0, =CORE_MAILBOX
    stp  xzr, xzr, [x0]
    stp  xzr, xzr, [x0, #16]
    dsb  sy

    // Every core needs the page tables, so build them before the release. The spin
    // table is in page 0, which faults once this core's MMU is on.
    bl   mmu_init
    ldr  x0, =_secondary_boot
    mov  x1, #SPIN_TABLE
    str  x0, [x1, #8]
    str  x0, [x1, #16]
    str  x0, [x1, #24]
    dsb  sy
    sev
    bl   mmu_enable

    bl   kmain
_hang:
    wfe
    b    _hang

_secondary_hang:
    wfe
    b    _secondary_hang

_secondary_boot:
    enter_el1
    core_id x19
    set_boot_stack
    bl   mmu_enable
    b    _core_wait                   // keep the slot: core 0 may have filled it already

// Re-park: reached when an entry function returns, or from the mailbox
// interrupt, which abandons whatever the core was running.
_core_park:
    msr  daifset, #0xF
    core_id x19
    ldr  x20, =CORE_MAILBOX
    str  xzr, [x20, x19, lsl #3]      // drop the stale entry, or we would re-run it
    dsb  sy

// Wait for companion_core_start() to publish an entry point.
_core_wait:
    core_id x19
    set_boot_stack

    ldr  x20, =CORE_MAILBOX
    add  x20, x20, x19, lsl #3
1:  ldr  x0, [x20]                    // polled, not wfe — same reasoning as arm32
    cbz  x0, 1b
    dmb  sy                           // see everything core 0 wrote before the entry
    blr  x0
    b    _core_park

// ── Exception vectors ────────────────────────────────────────────────────────
.section .text
.balign 0x800
_vectors:
    vector _bad_exception             // current EL, SP_EL0 (never used)
    vector _bad_exception
    vector _bad_exception
    vector _bad_exception
    vector _sync_entry                // current EL, SP_EL1
    vector _irq_handler
    vector _bad_exception             // FIQ
    vector _bad_exception             // SError
    vector _bad_exception             // EL0, 64-bit (no user mode yet)
    vector _bad_exception
    vector _bad_exception
    vector _bad_exception
    vector _bad_exception             // EL0, 32-bit
    vector _bad_exception
    vector _bad_exception
    vector _bad_exception
    .balign 0x80

// ── IRQ entry and context switch ─────────────────────────────────────────────
// The interrupted task's registers go on its own stack; C handlers run on this
// core's IRQ stack. Held across the calls below, in callee-saved registers:
//   x19 core id   x20 task SP   x21 GICC base   w22 IAR   x24 &TCB pointer
.macro save_task
    sub  sp, sp, #FRAME_SIZE
    stp  x0,  x1,  [sp, #16 * 0]
    stp  x2,  x3,  [sp, #16 * 1]
    stp  x4,  x5,  [sp, #16 * 2]
    stp  x6,  x7,  [sp, #16 * 3]
    stp  x8,  x9,  [sp, #16 * 4]
    stp  x10, x11, [sp, #16 * 5]
    stp  x12, x13, [sp, #16 * 6]
    stp  x14, x15, [sp, #16 * 7]
    stp  x16, x17, [sp, #16 * 8]
    stp  x18, x19, [sp, #16 * 9]
    stp  x20, x21, [sp, #16 * 10]
    stp  x22, x23, [sp, #16 * 11]
    stp  x24, x25, [sp, #16 * 12]
    stp  x26, x27, [sp, #16 * 13]
    stp  x28, x29, [sp, #16 * 14]
    mrs  x0, elr_el1
    mrs  x1, spsr_el1
    stp  x30, x0,  [sp, #16 * 15]
    str  x1,       [sp, #16 * 16]

    core_id x19
    mov  x20, sp
    ldr  x0, =_irq_stack_top
    sub  x0, x0, x19, lsl #IRQ_STACK_SHIFT
    mov  sp, x0
.endm

// Save x20 as the current task's SP, pick a task, and leave its SP in x20.
.macro switch_task
    ldr  x24, =p_task_control_block
    add  x24, x24, x19, lsl #3
    ldr  x0, [x24]
    str  x20, [x0]                    // current_sp is the TCB's first field
    bl   scheduler_switch_context
    ldr  x0, [x24]
    ldr  x20, [x0]
.endm

_irq_handler:
    save_task

    // Check for signals from other cores first. They need no GICC_IAR read.
    ldr  x0, =LOCAL_IRQ_SRC
    ldr  w1, [x0, x19, lsl #2]
    tbnz w1, #4, _park_request
    tbnz w1, #5, _wake_request

    ldr  x21, =GICC_BASE
    ldr  w22, [x21, #0x0C]            // GICC_IAR: acknowledge
    and  w0, w22, #0x3FF
    cmp  w0, #0x3FF
    b.eq _irq_return                  // spurious
    cmp  w0, #TIMER_INTID
    b.eq _tick
    bl   irq_dispatch
    bl   scheduler_switch_needed      // did the handler wake a more important task?
    cbz  w0, _irq_eoi
    b    _switch
_tick:
    bl   timer_tick_handler
    ldr  x0, =p_task_control_block
    ldr  x0, [x0, x19, lsl #3]
    cbz  x0, _irq_eoi                 // scheduler not started: nothing to switch
_switch:
    switch_task

_irq_eoi:
    str  w22, [x21, #0x10]            // GICC_EOIR
_irq_return:
    mov  sp, x20

_restore_task:
    ldr  x1,       [sp, #16 * 16]
    ldp  x30, x0,  [sp, #16 * 15]
    msr  spsr_el1, x1
    msr  elr_el1, x0
    ldp  x28, x29, [sp, #16 * 14]
    ldp  x26, x27, [sp, #16 * 13]
    ldp  x24, x25, [sp, #16 * 12]
    ldp  x22, x23, [sp, #16 * 11]
    ldp  x20, x21, [sp, #16 * 10]
    ldp  x18, x19, [sp, #16 * 9]
    ldp  x16, x17, [sp, #16 * 8]
    ldp  x14, x15, [sp, #16 * 7]
    ldp  x12, x13, [sp, #16 * 6]
    ldp  x10, x11, [sp, #16 * 5]
    ldp  x8,  x9,  [sp, #16 * 4]
    ldp  x6,  x7,  [sp, #16 * 3]
    ldp  x4,  x5,  [sp, #16 * 2]
    ldp  x2,  x3,  [sp, #16 * 1]
    ldp  x0,  x1,  [sp, #16 * 0]
    add  sp, sp, #FRAME_SIZE
    eret

// arch_yield() arrives here as an svc. Anything else is a fault, which must not
// touch the stack: a bad stack may be the cause.
_sync_entry:
    msr  tpidr_el1, x0
    mrs  x0, esr_el1
    lsr  x0, x0, #26                  // exception class
    cmp  x0, #0x15                    // svc from 64-bit code
    b.ne _sync_handler
    mrs  x0, tpidr_el1
    save_task
    switch_task
    b    _irq_return

// Another core made a task ready here. Clear the signal before looking, so one that
// arrives meanwhile causes another look. GICC_IAR was never read: no EOIR.
_wake_request:
    ldr  x0, =LOCAL_MBOX1_CLR
    add  x0, x0, x19, lsl #4
    mov  w1, #-1
    str  w1, [x0]                     // write 1s to clear
    dsb  sy
    bl   scheduler_switch_needed
    cbz  w0, _irq_return
    switch_task
    b    _irq_return

_park_request:
    ldr  x0, =LOCAL_MBOX0_CLR
    add  x0, x0, x19, lsl #4
    ldr  w1, [x0]                     // write the value back to clear it
    str  w1, [x0]
    dsb  sy
    b    _core_park

// Called once per core by scheduler_start(); never returns.
.globl start_first_task
start_first_task:
    msr  daifset, #0xF
    core_id x0
    ldr  x1, =p_task_control_block
    ldr  x1, [x1, x0, lsl #3]
    ldr  x1, [x1]
    mov  sp, x1
    b    _restore_task
