#include <stdint.h>

/* Three packed 10-byte rows; the eight 32-bit energies start at state[32]. */
void bench_kernel(uint32_t state[64]) {
    const unsigned char *top = (const unsigned char *)state;
    const unsigned char *middle = top + 10, *bottom = middle + 10;
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
    for (unsigned x = 0; x < 8; ++x) {
        int16_t gx = (int16_t)top[x+2] - top[x]
                   + 2 * ((int16_t)middle[x+2] - middle[x]) + bottom[x+2] - bottom[x];
        int16_t gy = (int16_t)bottom[x] - top[x]
                   + 2 * ((int16_t)bottom[x+1] - top[x+1]) + bottom[x+2] - top[x+2];
        state[32 + x] = (uint32_t)((int32_t)gx * gx + (int32_t)gy * gy);
    }
}
