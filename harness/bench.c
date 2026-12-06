/* Bare-metal benchmark harness for the Greedy / Flow comparison.
 *
 * The kernel table is compiled by LLVM for each target; this file only seeds
 * the state, times repeated calls through a function pointer, and publishes
 * cycles plus a checksum so a miscompile is caught instead of benchmarked.
 *
 *   Cortex-M33 : DWT CYCCNT, report struct in .report
 *   ESP32-C6   : mcycle (CSR 0x7e2), report struct in .report
 *   ATmega328P : Timer1 clk/8 + overflow flag, results printed over UART
 */
#include <stdint.h>

#define STATE_WORDS 64u
#define MAX_KERNELS 8u
/* Both allocators run exactly this many iterations, so the checksum does not
 * depend on how fast the emitted code happens to be. */
#define ITERATIONS 100u
/* Timer1 at clk/8 covers 32.7 ms in one 16-bit span. The slowest kernel here
 * is the FIR at 16.5 ms per call, so one call per measurement always fits and
 * no overflow bookkeeping can go wrong. */
#define AVR_ITERATIONS 1u

typedef void (*kernel_fn)(uint32_t *);

struct kernel_entry {
  const char *name;
  kernel_fn fn;
};

extern const struct kernel_entry flow_kernels[];
extern const unsigned flow_kernel_count;

struct report {
  uint32_t magic;
  uint32_t status;
  uint32_t count;
  uint32_t failed;
  uint32_t iterations;
  uint32_t cycles[MAX_KERNELS];
  uint32_t checksums[MAX_KERNELS];
};

#if defined(__AVR__)
static struct report bench_report;
static uint32_t bench_state[STATE_WORDS];

/* Direct calls keep the timed loop free of indirect-call ABI questions.
 * FLOW_KERNEL_LIST selects the four-kernel example or the seven-kernel set;
 * compile.py defines FLOW_KERNEL_COUNT to match. */
#ifdef FLOW_SEVEN
extern void kernel_matrix(uint32_t *);
extern void kernel_sobel(uint32_t *);
extern void kernel_polar32(uint32_t *);
extern void kernel_polar64(uint32_t *);
extern void kernel_wht8(uint32_t *);
extern void kernel_wht16(uint32_t *);
extern void kernel_wht32(uint32_t *);

static const char *kernel_name(unsigned k) {
  switch (k) {
  case 0: return "matrix";
  case 1: return "sobel";
  case 2: return "polar32";
  case 3: return "polar64";
  case 4: return "wht8";
  case 5: return "wht16";
  default: return "wht32";
  }
}

static void call_kernel(unsigned k) {
  switch (k) {
  case 0: kernel_matrix(bench_state); break;
  case 1: kernel_sobel(bench_state); break;
  case 2: kernel_polar32(bench_state); break;
  case 3: kernel_polar64(bench_state); break;
  case 4: kernel_wht8(bench_state); break;
  case 5: kernel_wht16(bench_state); break;
  default: kernel_wht32(bench_state); break;
  }
}
#else
extern void kernel_matmul(uint32_t *);
extern void kernel_wht(uint32_t *);
extern void kernel_branch(uint32_t *);
extern void kernel_fir(uint32_t *);

static const char *kernel_name(unsigned k) {
  switch (k) {
  case 0: return "matmul";
  case 1: return "wht";
  case 2: return "branch";
  default: return "fir";
  }
}

static void call_kernel(unsigned k) {
  switch (k) {
  case 0: kernel_matmul(bench_state); break;
  case 1: kernel_wht(bench_state); break;
  case 2: kernel_branch(bench_state); break;
  default: kernel_fir(bench_state); break;
  }
}
#endif
#else
volatile struct report bench_report __attribute__((section(".report")));
#endif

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

#if defined(__AVR__)
/* ATmega328P I/O addresses, so this file needs no avr/io.h. */
#define IO8(a) (*(volatile uint8_t *)(a))
#define SREG_r IO8(0x5f)
#define TIFR1_r IO8(0x36)
#define TCNT1L_r IO8(0x84)
#define TCNT1H_r IO8(0x85)
#define TCCR1A_r IO8(0x80)
#define TCCR1B_r IO8(0x81)
#define UCSR0A_r IO8(0xc0)
#define UCSR0B_r IO8(0xc1)
#define UCSR0C_r IO8(0xc2)
#define UBRR0L_r IO8(0xc4)
#define UBRR0H_r IO8(0xc5)
#define UDR0_r IO8(0xc6)

/* clk/8: one tick is 500 ns at 16 MHz. Read at the start and end only so the
 * timed loop stays a plain loop of indirect calls. */
static uint16_t g_timer_start;

static void timer_start(void) {
  uint8_t saved = SREG_r;
  __asm__ volatile("cli" ::: "memory");
  TCCR1A_r = 0;
  TCCR1B_r = 0;
  TIFR1_r = 1u;
  /* TCNT1 is a 16-bit register behind an 8-bit bus: the high byte latches on
   * a low-byte write, so writing H first and L last lands exactly on 0. The
   * reverse order leaves the pre-existing low byte in place. */
  TCNT1H_r = 0;
  TCNT1L_r = 0;
  TCCR1B_r = 2u;
  g_timer_start = 0;
  SREG_r = saved;
}

static uint32_t timer_stop(void) {
  uint8_t saved = SREG_r;
  __asm__ volatile("cli" ::: "memory");
  TCCR1B_r = 0;
  /* Read low then high; a wrap between the two costs at most one count. The
   * elapsed value is taken as an unsigned 16-bit difference, which is exact
   * for any span shorter than one full period. */
  const uint16_t now = (uint16_t)((uint16_t)TCNT1L_r | ((uint16_t)TCNT1H_r << 8));
  SREG_r = saved;
  return (uint16_t)(now - g_timer_start);
}
#elif defined(__riscv)
static inline uint32_t ticks(void) {
  uint32_t value;
  __asm__ volatile("csrr %0, 0x7e2" : "=r"(value) : : "memory");
  return value;
}
#else
static inline uint32_t ticks(void) {
  return *(volatile uint32_t *)0xe0001004u;
}
#endif

#if defined(__AVR__)
static void send(char c) {
  while (!(UCSR0A_r & (1u << 5))) {
  }
  UDR0_r = c;
}

static void text(const char *s) {
  while (*s)
    send(*s++);
}

static void number(uint32_t n) {
  char digits[10];
  uint8_t used = 0;
  do {
    digits[used++] = (char)('0' + n % 10u);
    n /= 10u;
  } while (n);
  while (used)
    send(digits[--used]);
}

static void hex(uint32_t n) {
  for (int shift = 28; shift >= 0; shift -= 4) {
    uint8_t digit = (uint8_t)((n >> shift) & 0xfu);
    send((char)(digit < 10 ? '0' + digit : 'a' + digit - 10));
  }
}

static void uart_init(void) {
  UBRR0H_r = 0;
  UBRR0L_r = 103;                      /* 9600 baud at 16 MHz */
  UCSR0A_r = 0;
  UCSR0B_r = 1u << 3;                  /* TXEN0 */
  UCSR0C_r = (1u << 2) | (1u << 1);    /* 8N1 */
}

int main(void) {
  uart_init();
  const unsigned count = flow_kernel_count < MAX_KERNELS ? flow_kernel_count : MAX_KERNELS;
  text("BEGIN ");
  number(count);
  send('\n');
  for (unsigned k = 0; k < count; ++k) {
    seed(bench_state);
    call_kernel(k);                    /* warm-up, untimed */
    seed(bench_state);
    /* Timer1 wraps at most once (~32.7 ms) and the timed loop contains no
     * division. Both builds use the same count, so checksums compare. */
    const unsigned iterations = AVR_ITERATIONS;
    seed(bench_state);
    timer_start();
    for (unsigned i = 0; i < iterations; ++i)
      call_kernel(k);
    uint32_t elapsed = timer_stop();
    text("RESULT ");
    text(kernel_name(k));
    send(' ');
    /* Hex only: printing a 32-bit decimal would pull in a 32-bit divide. */
    hex(elapsed);
    send(' ');
    hex(iterations);
    send(' ');
    hex(checksum(bench_state));
    send('\n');
  }
  text("DONE\n");
  timer_stop();
  for (;;) {
  }
}
#else
int main(void) {
  uint32_t state[STATE_WORDS];
  const unsigned count = flow_kernel_count < MAX_KERNELS ? flow_kernel_count : MAX_KERNELS;
  bench_report.magic = 0x52415055u;
  bench_report.status = 1u;
  bench_report.count = count;
  bench_report.failed = 0u;
  bench_report.iterations = ITERATIONS;
  for (unsigned k = 0; k < count; ++k) {
    kernel_fn fn = flow_kernels[k].fn;
    seed(state);
    fn(state);                         /* warm-up, untimed */
    seed(state);
    uint32_t before = ticks();
    for (unsigned i = 0; i < ITERATIONS; ++i)
      fn(state);
    bench_report.cycles[k] = ticks() - before;
    bench_report.checksums[k] = checksum(state);
  }
  bench_report.status = 2u;
  return 0;
}
#endif

#if !defined(__AVR__)
void *memset(void *dest, int value, unsigned n) {
  unsigned char *p = (unsigned char *)dest;
  for (unsigned i = 0; i < n; ++i)
    p[i] = (unsigned char)value;
  return dest;
}

void *memcpy(void *dest, const void *src, unsigned n) {
  unsigned char *p = (unsigned char *)dest;
  const unsigned char *q = (const unsigned char *)src;
  for (unsigned i = 0; i < n; ++i)
    p[i] = q[i];
  return dest;
}
#endif
