/* Host benchmark harness for the Greedy / Flow comparison.
 *
 * Narrow on purpose: seed a fixed 64-word state, run the kernel a fixed number
 * of times, and print machine-readable results. Compilation stays in LLVM
 * (C/C++); this file only exercises the produced binary.
 *
 *   RESULT <kernel> <nanoseconds> <iterations> <checksum> <per_run_ns>
 *
 * The driver builds two binaries from identical sources and requires their
 * checksums to match before trusting the timing, so a miscompile or a broken
 * calling convention is reported instead of silently benchmarked.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#define STATE_WORDS 64

typedef void (*kernel_fn)(uint32_t *);

struct kernel_entry {
  const char *name;
  kernel_fn fn;
};

extern const struct kernel_entry flow_kernels[];
extern const unsigned flow_kernel_count;

static uint64_t now_ns(void) {
#if defined(_WIN32)
  static LARGE_INTEGER frequency;
  static int ready;
  LARGE_INTEGER counter;
  if (!ready) {
    QueryPerformanceFrequency(&frequency);
    ready = 1;
  }
  QueryPerformanceCounter(&counter);
  return (uint64_t)((double)counter.QuadPart * 1e9 / (double)frequency.QuadPart);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

/* Deterministic seed: both compilers must see byte-identical input. */
static void seed(uint32_t *state) {
  uint32_t x = 0x243f6a88u;
  for (unsigned i = 0; i < STATE_WORDS; ++i) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state[i] = x;
  }
}

static uint32_t checksum(const uint32_t *state) {
  uint32_t h = 2166136261u;
  for (unsigned i = 0; i < STATE_WORDS; ++i) {
    h ^= state[i];
    h *= 16777619u;
  }
  return h;
}

static int find(const char *name, kernel_fn *fn) {
  for (unsigned i = 0; i < flow_kernel_count; ++i) {
    if (strcmp(flow_kernels[i].name, name) == 0) {
      *fn = flow_kernels[i].fn;
      return 1;
    }
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s KERNEL ITERATIONS\n", argv[0]);
    return 2;
  }
  kernel_fn fn;
  if (!find(argv[1], &fn)) {
    fprintf(stderr, "unknown kernel: %s\n", argv[1]);
    return 2;
  }
  const unsigned long iterations = strtoul(argv[2], NULL, 10);
  if (iterations == 0) {
    fprintf(stderr, "iterations must be positive\n");
    return 2;
  }

  uint32_t state[STATE_WORDS];
  seed(state);
  const uint64_t begin = now_ns();
  for (unsigned long i = 0; i < iterations; ++i)
    fn(state);
  const uint64_t end = now_ns();

  const uint64_t elapsed = end - begin;
  printf("RESULT %s %llu %lu %08x %.1f\n", argv[1],
         (unsigned long long)elapsed, iterations, checksum(state),
         (double)elapsed / (double)iterations);
  return 0;
}
