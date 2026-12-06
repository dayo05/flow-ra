/* ATmega328P startup: vector table, .data copy, .bss clear, then main. */
.section .vectors,"ax",@progbits
.global __vectors
__vectors:
    jmp crt_start
    .rept 24
    jmp __bad_interrupt
    .endr

.text
.global crt_start
crt_start:
    cli
    ldi r16, 0x00
    ldi r17, 0x00
    /* stack pointer = RAMEND (0x08FF) */
    out 0x3d, r16
    ldi r16, 0x08
    out 0x3e, r16
    /* clear r1 (zero register) and SREG */
    eor r1, r1
    out 0x3f, r17
    /* copy .data from flash LMA to RAM */
    ldi r30, lo8(__data_load_start)
    ldi r31, hi8(__data_load_start)
    ldi r26, lo8(__data_start)
    ldi r27, hi8(__data_start)
    ldi r18, lo8(__data_end)
    ldi r19, hi8(__data_end)
1:  cp r26, r18
    cpc r27, r19
    breq 2f
    lpm r0, Z+
    st X+, r0
    rjmp 1b
2:  /* clear .bss */
    ldi r26, lo8(__bss_start)
    ldi r27, hi8(__bss_start)
    ldi r18, lo8(__bss_end)
    ldi r19, hi8(__bss_end)
3:  cp r26, r18
    cpc r27, r19
    breq 4f
    st X+, r1
    rjmp 3b
4:
    call main
.global __stop_program
__stop_program:
    cli
    rjmp __stop_program

.global __bad_interrupt
__bad_interrupt:
    jmp __vectors
