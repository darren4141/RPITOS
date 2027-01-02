// Shared by every 64-bit image's startup file, which includes this first.
// Each includer defines _start and the _vectors table. See docs.md.

.equ BOOT_STACK_SHIFT, 14             // 4 KB gap + 12 KB stack per core — KEEP IN SYNC with app.ld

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

.macro vector target
    .balign 0x80
    b    \target
.endm

.section .text
.weak mmu_fault_report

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
    bl   mmu_fault_report             // does nothing in images without the mmu component
1:  wfe
    b    1b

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
