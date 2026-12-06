/* FIPS 197 MixColumns on one AES state, column-major order. */
typedef unsigned char byte;

static inline byte xtime(byte x) {
    byte mask = (byte)(0u - (x >> 7));
    return (byte)((byte)(x << 1) ^ (mask & 0x1bu));
}

void bench_kernel(byte *state) {
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
    for (unsigned col = 0; col < 4; ++col) {
        byte *p = state + 4 * col;
        byte a = p[0], b = p[1], c = p[2], d = p[3];
        byte parity = a ^ b ^ c ^ d;
        p[0] = a ^ parity ^ xtime(a ^ b);
        p[1] = b ^ parity ^ xtime(b ^ c);
        p[2] = c ^ parity ^ xtime(c ^ d);
        p[3] = d ^ parity ^ xtime(d ^ a);
    }
}
