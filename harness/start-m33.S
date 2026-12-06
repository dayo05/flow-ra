/* Minimal Cortex-M33 startup: stack, cycle counter, main, breakpoint. */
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
    /* DWT cycle counter: DEMCR.TRCENA, DWT.CYCCNTENA, CYCCNT=0 */
    ldr r0, =0xe000edfc
    ldr r1, [r0]
    orr r1, r1, #(1 << 24)
    str r1, [r0]
    ldr r0, =0xe0001000
    movs r1, #1
    str r1, [r0]
    movs r1, #0
    str r1, [r0, #4]
    bl main
    dsb sy
    bkpt #0
1:  b 1b
.size bench_start, .-bench_start
