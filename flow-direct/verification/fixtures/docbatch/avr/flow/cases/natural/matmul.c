#include <stdint.h>

/* Row-major 4x4 tiles, modulo 2^32. state[48..63] is padding. */
void bench_kernel(uint32_t state[64]) {
    const uint32_t *a = state;
    const uint32_t *b = state + 16;
    uint32_t *c = state + 32;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
    for (unsigned i = 0; i < 4; ++i) {
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (unsigned j = 0; j < 4; ++j) {
            uint32_t sum = c[4*i + j];
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
            for (unsigned k = 0; k < 4; ++k)
                sum += a[4*i + k] * b[4*k + j];
            c[4*i + j] = sum;
        }
    }
}
