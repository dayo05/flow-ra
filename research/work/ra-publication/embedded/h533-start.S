.syntax unified
.thumb
.section .text.start,"ax",%progbits
.global bench_start
.type bench_start,%function
.thumb_func
bench_start:
    cpsid i
    ldr r0, =bench_stack_top
    msr msp, r0
    isb
    bl run_benchmark
    dsb sy
    bkpt #0
1:  b 1b
.size bench_start, .-bench_start
