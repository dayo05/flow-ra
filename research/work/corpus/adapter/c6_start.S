/* Minimal RV32 start-up for the benchmark images.

`run_benchmark` reads the cycle counter and the harness owns repetition, so the
only job here is to set up the stack, point `tp` at the thread block (newlib's
local-exec TLS variables are addressed as `tp + 0`), install a trap vector that
still writes the report instead of spinning forever, and call in.
*/
.section .text.start,"ax",@progbits
.option norelax
.globl bench_start
bench_start:
    csrci mstatus, 8
    la sp, bench_stack_top
    la t0, bench_trap
    csrw mtvec, t0
    csrwi 0x7e1, 0
    csrwi 0x7e0, 1
    csrwi 0x7e2, 0
    csrwi 0x7e1, 1
    la tp, tls_start
    fence.i
    call run_benchmark
.globl bench_done
bench_done:
    j bench_done
.balign 4
bench_trap:
    la t0, report
    csrr t1, mcause
    sw t1, 24(t0)
    csrr t1, mepc
    sw t1, 28(t0)
    li t1, 5
    sw t1, 4(t0)
    j bench_done
