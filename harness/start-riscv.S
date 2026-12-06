/* Minimal RV32 startup for ESP32-C6: stack, mcycle, main, park. */
.section .text.start,"ax",@progbits
.option norelax
.globl bench_start
bench_start:
    csrci mstatus, 8
    la sp, bench_stack_top
    la t0, bench_trap
    csrw mtvec, t0
    csrwi 0x7e0, 1          /* mcountinhibit: keep mcycle running */
    csrwi 0x7e2, 0          /* mcycle = 0 */
    fence.i
    call main
.globl bench_done
bench_done:
    j bench_done
.balign 4
bench_trap:
    la t0, bench_report
    csrr t1, mcause
    sw t1, 24(t0)
    csrr t1, mepc
    sw t1, 28(t0)
    li t1, 5
    sw t1, 4(t0)
    j bench_done
