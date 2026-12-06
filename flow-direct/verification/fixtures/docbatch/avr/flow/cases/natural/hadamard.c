/* The WHT_LENGTH input words are followed by WHT_LENGTH output coefficients.
 * The unnormalized transform uses Sylvester order and arithmetic modulo 2^32. */
#ifndef WHT_LENGTH
#define WHT_LENGTH 16
#endif
#if WHT_LENGTH != 8 && WHT_LENGTH != 16 && WHT_LENGTH != 32
#error "Supported transform lengths are 8, 16 and 32"
#endif
typedef __UINT32_TYPE__ wht_word;

static inline __attribute__((always_inline))
void butterfly_stage(wht_word x[WHT_LENGTH], unsigned step) {
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
    for (unsigned base = 0; base < WHT_LENGTH; base += 2 * step) {
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (unsigned j = 0; j < step; ++j) {
            wht_word a = x[base + j];
            wht_word b = x[base + j + step];
            x[base + j] = a + b;
            x[base + j + step] = a - b;
        }
    }
}

void bench_kernel(wht_word *state) {
    wht_word x[WHT_LENGTH];
    __builtin_memcpy(x, state, sizeof(x));
    butterfly_stage(x, 1);
    butterfly_stage(x, 2);
    butterfly_stage(x, 4);
#if WHT_LENGTH >= 16
    butterfly_stage(x, 8);
#endif
#if WHT_LENGTH >= 32
    butterfly_stage(x, 16);
#endif
    __builtin_memcpy(state + WHT_LENGTH, x, sizeof(x));
}
