// Startup, exception vectors and context switch for 64-bit apps. See docs.md.

.equ GICC_BASE,       0xFF842000
.equ LOCAL_IRQ_SRC,   0xFF800060      // ARM Local: core 0 IRQ source, 4 bytes per core
.equ LOCAL_MBOX0_CLR, 0xFF8000C0      // ARM Local: core 0 mailbox 0 read/clear, 16 bytes per core
.equ CORE_MAILBOX,    0x7F300         // KEEP IN SYNC with CORE_MAILBOX_ADDR in memory_map.h
.equ SPIN_TABLE,      0xD8            // firmware armstub: core n waits on SPIN_TABLE + 8*n

.equ BOOT_STACK_SHIFT, 13             // 8 KB per core — KEEP IN SYNC with app.ld
.equ IRQ_STACK_SHIFT,  12             // 4 KB per core — KEEP IN SYNC with app.ld

.equ TIMER_INTID,     30              // non-secure physical timer
.equ FRAME_SIZE,      272             // x0-x30, elr, spsr, pad — KEEP IN SYNC with arch.h

.macro core_id reg
    mrs  \reg, mpidr_el1
    and  \reg, \reg, #3
.endm

// Firmware enters at EL2. Set up EL1 with MMU and caches off, then continue
// there with all interrupts masked. Clobbers x0.
.macro enter_el1
    ldr  x0, =0x30D00800              // SCTLR_EL1: reserved-one bits only
    msr  sctlr_el1, x0
    mov  x0, #(3 << 20)
    msr  cpacr_el1, x0                // no FP/SIMD traps
    isb

    mrs  x0, CurrentEL
    cmp  x0, #(2 << 2)
    b.ne 1f                           // already at EL1

    mrs  x0, midr_el1                 // what EL1 reads as MIDR/MPIDR comes from
    msr  vpidr_el2, x0                // these, and their reset value is undefined
    mrs  x0, mpidr_el1
    msr  vmpidr_el2, x0

    mrs  x0, cnthctl_el2
    orr  x0, x0, #3                   // let EL1 use the physical timer and counter
    msr  cnthctl_el2, x0
    msr  cntvoff_el2, xzr
    mov  x0, #0x33FF
    msr  cptr_el2, x0                 // no FP/SIMD traps to EL2
    msr  hstr_el2, xzr
    mov  x0, #(1 << 31)               // EL1 is 64-bit, nothing routed to EL2
    msr  hcr_el2, x0

    mov  x0, #0x3C5                   // EL1h, DAIF masked
    msr  spsr_el2, x0
    adr  x0, 1f
    msr  elr_el2, x0
    eret
1:
    msr  daifset, #0xF
    ldr  x0, =_vectors
    msr  vbar_el1, x0
    isb
.endm

.section .init
.globl _start
_start:
    core_id x19
    cbnz x19, _secondary_hang         // firmware only starts core 0 here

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
    // Release cores 1-3 from the firmware's spin loop into _secondary_boot,
    // where they park until companion_core_start(). Clear the mailbox first.
    ldr  x0, =CORE_MAILBOX
    stp  xzr, xzr, [x0]
    stp  xzr, xzr, [x0, #16]
    dsb  sy
    ldr  x0, =_secondary_boot
    mov  x1, #SPIN_TABLE
    str  x0, [x1, #8]
    str  x0, [x1, #16]
    str  x0, [x1, #24]
    dsb  sy
    sev

    bl   kmain
_hang:
    wfe
    b    _hang

_secondary_hang:
    wfe
    b    _secondary_hang

_secondary_boot:
    enter_el1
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
    ldr  x0, =_boot_stack_top
    sub  x0, x0, x19, lsl #BOOT_STACK_SHIFT
    mov  sp, x0

    ldr  x20, =CORE_MAILBOX
    add  x20, x20, x19, lsl #3
1:  ldr  x0, [x20]                    // polled, not wfe — same reasoning as arm32
    cbz  x0, 1b
    blr  x0
    b    _core_park

// ── Exception vectors ────────────────────────────────────────────────────────
.macro vector target
    .balign 0x80
    b    \target
.endm

.section .text
.balign 0x800
_vectors:
    vector _bad_exception             // current EL, SP_EL0 (never used)
    vector _bad_exception
    vector _bad_exception
    vector _bad_exception
    vector _sync_handler              // current EL, SP_EL1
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

// Print PC, fault address, ESR and kind over UART, then hang.
// Kinds 0-2 match arm32: 0 undefined, 1 instruction abort, 2 data abort,
// 3 other synchronous, 4 unexpected vector.
_sync_handler:
    mrs  x3, esr_el1
    lsr  x4, x3, #26                  // exception class
    mov  w0, #0
    cbz  x4, _fault
    mov  w0, #1
    and  x5, x4, #0x3E
    cmp  x5, #0x20
    b.eq _fault
    mov  w0, #2
    cmp  x5, #0x24
    b.eq _fault
    mov  w0, #3
    b    _fault
_bad_exception:
    mrs  x3, esr_el1
    mov  w0, #4
_fault:
    // The faulting stack may be the problem, so report from the boot stack.
    core_id x6
    ldr  x5, =_boot_stack_top
    sub  x5, x5, x6, lsl #BOOT_STACK_SHIFT
    mov  sp, x5
    mrs  x1, elr_el1
    mrs  x2, far_el1
    bl   uart_fault_report
1:  wfe
    b    1b

// ── IRQ entry and context switch ─────────────────────────────────────────────
// The interrupted task's registers go on its own stack; C handlers run on this
// core's IRQ stack. Held across the calls below, in callee-saved registers:
//   x19 core id   x20 task SP   x21 GICC base   w22 IAR   x24 &TCB pointer
_irq_handler:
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

    // The companion-core signal bypasses the GIC, so check it first.
    ldr  x0, =LOCAL_IRQ_SRC
    ldr  w1, [x0, x19, lsl #2]
    tbnz w1, #4, _park_request

    ldr  x21, =GICC_BASE
    ldr  w22, [x21, #0x0C]            // GICC_IAR: acknowledge
    and  w0, w22, #0x3FF
    cmp  w0, #0x3FF
    b.eq _irq_return                  // spurious
    cmp  w0, #TIMER_INTID
    b.eq _tick
    bl   irq_dispatch
    b    _irq_eoi

_tick:
    ldr  x24, =p_task_control_block
    add  x24, x24, x19, lsl #3
    ldr  x0, [x24]
    str  x20, [x0]                    // current_sp is the TCB's first field
    bl   timer_tick_handler
    bl   scheduler_switch_context
    ldr  x0, [x24]
    ldr  x20, [x0]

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

// ── memcpy / memset ──────────────────────────────────────────────────────────
// GCC emits calls to these for struct copies and clears. Byte loops, because
// unaligned accesses fault while the MMU is off.
.globl memcpy
memcpy:
    mov  x3, x0
1:  cbz  x2, 2f
    ldrb w4, [x1], #1
    strb w4, [x3], #1
    sub  x2, x2, #1
    b    1b
2:  ret

.globl memset
memset:
    mov  x3, x0
1:  cbz  x2, 2f
    strb w1, [x3], #1
    sub  x2, x2, #1
    b    1b
2:  ret
