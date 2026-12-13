/* Host (macOS/Linux) variant of beebs_adapter.c.

   The MCU adapter parks its repeat count in a linker section that only the
   board image knows how to patch. On a hosted run the harness owns repetition,
   so the count is a plain global here. Everything else is identical: the
   benchmark's own main() is renamed to flow_benchmark_body and wrapped in the
   Embench-style loop the harness expects. */
#include "support.h"
#include "host_repeat.h"

extern int flow_benchmark_body(void) __attribute__((noinline));

void initialise_board(void) {}
void start_trigger(void) {}
void stop_trigger(void) {}

__attribute__((weak)) void initialise_benchmark(void) {}
__attribute__((weak)) int verify_benchmark(int result) { (void)result; return 1; }

void warm_caches(int temperature) { (void)temperature; }

volatile unsigned flow_repeat = 1;

int benchmark(void) {
  int result = 0;
  for (unsigned i = 0; i < (unsigned)REPEAT_FACTOR * flow_repeat; ++i) {
    initialise_benchmark();
    result = flow_benchmark_body();
  }
  return result;
}
