/* Hosted variant of tacle_adapter.c: the repeat count is a plain global
   because a hosted executable has no .repeat section to patch. */
#include "support.h"
#include "host_repeat.h"

int tacle_orig_main(void);

void initialise_board(void) {}
void start_trigger(void) {}
void stop_trigger(void) {}
void initialise_benchmark(void) {}
int verify_benchmark(int result) { (void)result; return 1; }
void warm_caches(int temperature) { (void)temperature; }

volatile unsigned flow_repeat = 1;

int benchmark(void) {
  int result = 0;
  for (unsigned i = 0; i < (unsigned)REPEAT_FACTOR * flow_repeat; ++i)
    result = tacle_orig_main();
  return result;
}
