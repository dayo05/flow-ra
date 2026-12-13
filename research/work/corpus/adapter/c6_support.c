/* Minimal newlib stubs for the ESP32-C6 (RV32) benchmark images.

The BEEBS programs are freestanding, but some pull in newlib routines that
reference errno and process-exit machinery. The heap bounds themselves are
linker symbols (see the linker script), because picolibc's sbrk() compares
addresses against __heap_start/__heap_end directly.
*/
int errno;
int *__errno(void) { return &errno; }

void _exit(int status) {
    (void)status;
    for (;;)
        ;
}

int _getpid(void) { return 1; }
int _kill(int pid, int signal) { (void)pid; (void)signal; return -1; }
