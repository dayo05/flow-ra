/* Fixed-sample harness for the BEEBS campaign.

Some BEEBS programs guard their work behind a function-static "initialised"
flag, so the zero-initialised data must be restored before *every* sample.
Clearing it once outside the loop would let samples 2..N return early and
silently report a near-empty measurement.
*/
#include <stddef.h>
#include <stdint.h>
#include "support.h"

enum { Samples = 12 };

extern unsigned char bss_start[], bss_end[];
extern unsigned char data_start[], data_end[];
/* RISC-V builds keep the RNG seed in thread-local storage, which neither the
   .bss clear nor the .data restore reaches. Without this the second and later
   samples continue someone else's random stream. */
extern unsigned char tls_start[], tls_end[], tls_bss_end[];

/* Benchmarks such as crc32 and mergesort drive a global RNG (newlib keeps its
   state in .data), so a sample that only clears .bss would inherit the previous
   sample's random stream. Snapshot the initialised data once and put it back
   before every sample; the copy is outside the timed region. */
/* The snapshot buffer is sized by the linker to exactly the program's
   initialised-data footprint. A fixed 16 KiB buffer silently skipped the
   TACLeBench programs with 30-32 KiB of globals (rijndael, pm, sha), which
   then reported status 1 instead of a measurement. */
extern unsigned char data_snapshot[], data_snapshot_end[];
extern unsigned char tls_snapshot[], tls_snapshot_end[];
#define DataSnapshotBytes ((unsigned)(data_snapshot_end - data_snapshot))
#define TlsSnapshotBytes ((unsigned)(tls_snapshot_end - tls_snapshot))

struct result {
    uint32_t magic, status, count, failed, cycles[Samples], values[Samples],
             digests[Samples];
};
volatile struct result report __attribute__((section(".report")));

static inline uint32_t ticks(void) {
#if defined(__riscv)
    uint32_t value;
    __asm__ volatile("csrr %0, 0x7e2" : "=r"(value) : : "memory");
    return value;
#else
    return *(volatile uint32_t *)0xe0001004u;
#endif
}

/* Each image resolves its own output addresses. Only the workload's scalar
   return, verifier and explicit pointer-free output are part of its result. */
extern uint32_t ra_benchmark_output(void) __attribute__((weak));

void run_benchmark(void) {
#if !defined(__riscv)
    *(volatile uint32_t *)0xe000edfc |= 1u << 24;
    *(volatile uint32_t *)0xe0001000 |= 1u;
#endif
    report.magic = 0x52415056;
    report.status = 1;
    report.count = Samples;
    report.failed = 0;
    unsigned data_bytes = (unsigned)(data_end - data_start);
    unsigned tls_bytes = (unsigned)(tls_bss_end - tls_start);
    if (data_bytes > DataSnapshotBytes || tls_bytes > TlsSnapshotBytes)
        return;
    for (volatile unsigned char *p = tls_end; p != tls_bss_end; ++p)
        *p = 0;
    for (unsigned i = 0; i < tls_bytes; ++i)
        tls_snapshot[i] = tls_start[i];
    for (unsigned i = 0; i < data_bytes; ++i)
        data_snapshot[i] = data_start[i];
    for (unsigned i = 0; i < Samples; ++i) {
        for (volatile unsigned char *p = bss_start; p != bss_end; ++p)
            *p = 0;
        for (unsigned j = 0; j < data_bytes; ++j)
            data_start[j] = data_snapshot[j];
        for (unsigned j = 0; j < tls_bytes; ++j)
            tls_start[j] = tls_snapshot[j];
        initialise_benchmark();
        warm_caches(1);
        __asm__ volatile("" : : : "memory");
        uint32_t before = ticks();
        int value = benchmark();
        uint32_t after = ticks();
        report.cycles[i] = after - before;
        report.values[i] = (uint32_t)value;
        report.digests[i] = ra_benchmark_output ? ra_benchmark_output() : (uint32_t)value;
        if (verify_benchmark(value) != 1)
            ++report.failed;
    }
    report.status = 2;
}
