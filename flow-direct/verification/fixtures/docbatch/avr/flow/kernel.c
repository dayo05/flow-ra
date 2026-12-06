/* Eight independent length-eight Arikan polar transforms, one per bit
   position. Input and output use natural index order, without bit reversal. */
void bench_kernel(unsigned char a[8]) {
    unsigned char x0 = a[0], x1 = a[1], x2 = a[2], x3 = a[3];
    unsigned char x4 = a[4], x5 = a[5], x6 = a[6], x7 = a[7];

    x0 ^= x1;
    x2 ^= x3;
    x4 ^= x5;
    x6 ^= x7;
    x0 ^= x2;
    x1 ^= x3;
    x4 ^= x6;
    x5 ^= x7;
    x0 ^= x4;
    x1 ^= x5;
    x2 ^= x6;
    x3 ^= x7;

    a[0] = x0;
    a[1] = x1;
    a[2] = x2;
    a[3] = x3;
    a[4] = x4;
    a[5] = x5;
    a[6] = x6;
    a[7] = x7;
}
