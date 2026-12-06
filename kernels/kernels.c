/* Portable benchmark kernels shared by every target.
 *
 * Only <stdint.h> is required, so the same source builds for AMD64/ARM64
 * hosts, Cortex-M and AVR. Each kernel takes a 64-word state block, reads it,
 * and writes a deterministic result back. The harness checksums the state so a
 * miscompile or a broken calling convention is caught instead of benchmarked.
 */
#include <stdint.h>

#define FLOW_NOINLINE __attribute__((noinline))

typedef void (*kernel_fn)(uint32_t *);

struct kernel_entry {
  const char *name;
  kernel_fn fn;
};

/* 4x4 integer matrix multiply over 32-bit lanes (16 live values). */
FLOW_NOINLINE void kernel_matmul(uint32_t state[64]) {
  const uint32_t *a = state;
  const uint32_t *b = state + 16;
  uint32_t *c = state + 32;
  for (unsigned i = 0; i < 4; ++i) {
    for (unsigned j = 0; j < 4; ++j) {
      uint32_t sum = c[4 * i + j];
      for (unsigned k = 0; k < 4; ++k)
        sum += a[4 * i + k] * b[4 * k + j];
      c[4 * i + j] = sum;
    }
  }
}

/* 32-point Walsh-Hadamard transform in Sylvester order (32 live values). */
FLOW_NOINLINE void kernel_wht(uint32_t state[64]) {
  uint32_t *x = state;
  for (unsigned step = 1; step < 32; step <<= 1) {
    for (unsigned base = 0; base < 32; base += 2 * step) {
      for (unsigned j = 0; j < step; ++j) {
        uint32_t lo = x[base + j];
        uint32_t hi = x[base + j + step];
        x[base + j] = lo + hi;
        x[base + j + step] = lo - hi;
      }
    }
  }
}

/* Data-dependent branch: exercises control-flow dependent allocation. */
FLOW_NOINLINE void kernel_branch(uint32_t state[64]) {
  uint32_t acc = state[0];
  uint32_t odd = 0;
  for (unsigned i = 1; i < 64; ++i) {
    const uint32_t v = state[i];
    acc ^= v + 0x9e3779b9u + (acc << 6) + (acc >> 2);
    if (v & 1u)
      odd += acc;
    else
      acc += v >> 3;
  }
  state[0] = acc;
  state[1] ^= odd;
}

/* 16-tap fixed-point FIR: 16 simultaneous live inputs, spill pressure. */
FLOW_NOINLINE void kernel_fir(uint32_t state[64]) {
  int32_t taps[16];
  int32_t samples[16];
  for (unsigned i = 0; i < 16; ++i) {
    taps[i] = (int32_t)(int16_t)(state[i] & 0xffffu);
    samples[i] = (int32_t)(int16_t)(state[16 + i] & 0xffffu);
  }
  for (unsigned n = 0; n < 16; ++n) {
    int32_t acc = 0;
    for (unsigned k = 0; k < 16; ++k)
      acc += taps[k] * samples[(n + 16 - k) & 15u];
    state[32 + n] = (uint32_t)(acc >> 12);
  }
}

const struct kernel_entry flow_kernels[] = {
    {"matmul", kernel_matmul},
    {"wht", kernel_wht},
    {"branch", kernel_branch},
    {"fir", kernel_fir},
};

const unsigned flow_kernel_count = sizeof(flow_kernels) / sizeof(flow_kernels[0]);
