/* Minimal 32-bit integer helpers for llc's AVR output. */
typedef unsigned int u16;
typedef unsigned long u32;
typedef long s32;

u32 __mulsi3(u32 a, u32 b) {
  u32 r = 0;
  while (b) {
    if (b & 1u)
      r += a;
    a <<= 1;
    b >>= 1;
  }
  return r;
}

u32 __udivmodsi4(u32 a, u32 b, u32 *rem) {
  u32 q = 0, r = 0;
  if (!b) { if (rem) *rem = a; return 0; }
  for (int i = 31; i >= 0; --i) {
    r = (r << 1) | ((a >> i) & 1u);
    if (r >= b) { r -= b; q |= 1ul << i; }
  }
  if (rem) *rem = r;
  return q;
}

u32 __divsi3(s32 a, s32 b) {
  s32 s = ((a < 0) ^ (b < 0)) ? -1 : 1;
  u32 q = __udivmodsi4(a < 0 ? (u32)(-a) : (u32)a,
                       b < 0 ? (u32)(-b) : (u32)b, 0);
  return s < 0 ? (u32)(-(s32)q) : q;
}

u32 __modsi3(s32 a, s32 b) {
  u32 r = 0;
  __udivmodsi4(a < 0 ? (u32)(-a) : (u32)a,
               b < 0 ? (u32)(-b) : (u32)b, &r);
  return a < 0 ? (u32)(-(s32)r) : r;
}

unsigned int __udivmodhi4(unsigned int a, unsigned int b, unsigned int *rem) {
  unsigned int q = 0, r = 0;
  if (!b) { if (rem) *rem = a; return 0; }
  for (int i = 15; i >= 0; --i) {
    r = (unsigned int)((r << 1) | ((a >> i) & 1u));
    if (r >= b) { r = (unsigned int)(r - b); q |= (unsigned int)(1u << i); }
  }
  if (rem) *rem = r;
  return q;
}
