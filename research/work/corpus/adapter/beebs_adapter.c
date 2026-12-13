/* Glue that lets a BEEBS benchmark run under the Embench-style fixed-sample
   harness (harness.c): the harness owns initialise/measure/verify per sample,
   so BEEBS's own main() loop is reproduced here around the renamed body. */
#include "support.h"

extern int flow_benchmark_body(void) __attribute__((noinline));

/* A staged corpus (CoreMark) brings its own harness.inc, which defines
   initialise_benchmark/verify_benchmark/warm_caches. The adapter must then
   only declare them: defining them here too is a duplicate symbol, and
   omitting the declarations makes the loop below an implicit declaration. */
void initialise_board(void) {}
void start_trigger(void) {}
void stop_trigger(void) {}

#if defined(FLOW_ADAPTER_EXTERNAL_HOOKS)
void initialise_benchmark(void);
int verify_benchmark(int result);
void warm_caches(int temperature);
#else
__attribute__((weak)) void initialise_benchmark(void) {}
extern unsigned ra_benchmark_output(void) __attribute__((weak));
/* A port without a native oracle must supply an observable semantic output. */
__attribute__((weak)) int verify_benchmark(int result) {
  (void)result;
  return ra_benchmark_output != 0;
}

void warm_caches(int temperature) { (void)temperature; }
#endif

/* One call of a BEEBS body can be as short as a dozen cycles, where the
   measurement floor (interrupt latency, timer read) dominates any allocator
   difference. The campaign therefore calibrates a per-program repeat count and
   writes it here before resuming; the default keeps a standalone image sane. */
volatile unsigned flow_repeat __attribute__((section(".repeat"))) = 1;

int benchmark(void) {
  int result = 0;
  for (unsigned i = 0; i < (unsigned)REPEAT_FACTOR * flow_repeat; ++i) {
    initialise_benchmark();
    result = flow_benchmark_body();
  }
  return result;
}
