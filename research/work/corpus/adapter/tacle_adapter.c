/* Glue that runs one TACLeBench program under the fixed-sample harness.
   Every TACLeBench directory keeps the same `main()` shape: <name>_init(),
   <name>_main(), then a check on <name>_return(). The build renames that
   main to `tacle_orig_main`, so each sample replays exactly one full run
   after the harness has restored .data/.bss. */
#include "support.h"

int tacle_orig_main(void);

void initialise_board(void) {}
void start_trigger(void) {}
void stop_trigger(void) {}
void initialise_benchmark(void) {}
int verify_benchmark(int result) { return result == 0; }
void warm_caches(int temperature) { (void)temperature; }

/* A TACLe main includes initialization and its own correctness check.
   The outer harness restores the image before each independent invocation. */
int benchmark(void) {
    return tacle_orig_main();
}
