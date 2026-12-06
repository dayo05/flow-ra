/* Eight parallel binary Arikan transforms, one bit plane at a time. */
#ifndef POLAR_LENGTH
#define POLAR_LENGTH 32
#endif
_Static_assert(POLAR_LENGTH == 32 || POLAR_LENGTH == 64, "expected a length of 32 or 64");
#ifdef __clang__
#define UNROLL _Pragma("clang loop unroll(full)")
#else
#define UNROLL
#endif
void bench_kernel(unsigned char state[POLAR_LENGTH]) {
    unsigned char values[POLAR_LENGTH];
    UNROLL
    for (unsigned i = 0; i < POLAR_LENGTH; ++i) values[i] = state[i];
    UNROLL
    for (unsigned stride = 1; stride < POLAR_LENGTH; stride *= 2) {
        UNROLL
        for (unsigned base = 0; base < POLAR_LENGTH; base += 2 * stride) {
            UNROLL
            for (unsigned j = 0; j < stride; ++j)
                values[base + j] ^= values[base + j + stride];
        }
    }
    UNROLL
    for (unsigned i = 0; i < POLAR_LENGTH; ++i) state[i] = values[i];
}
