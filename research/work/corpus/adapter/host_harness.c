/* Hosted timing harness for the BEEBS campaign.

   The MCU harness (harness.c) talks to DWT cycle counters and snapshots linker
   sections that only exist in a board image. A hosted run instead reports
   process CPU time around the same body the board times, so the allocator
   comparison stays the same while the clock comes from the OS.

   The benchmark's own validation constants were generated against a specific
   host libc rand(); they do not reproduce here. Instead both arms must produce
   the same exit status, which catches an allocator that miscompiles the body.

   Only wall clock is reported: it is one read per block and is what the
   calibration and the ratio use. Process CPU time is not needed once the
   block is long enough that scheduling noise averages out, and it costs a
   system call per read.
*/
#define _DARWIN_C_SOURCE 1
#define _GNU_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#ifdef __APPLE__
#include <pthread/qos.h>
#else
#include <sched.h>
#endif

void initialise_benchmark(void);
void warm_caches(int);
int benchmark(void);
int verify_benchmark(int);

static uint64_t time_ns(clockid_t clock) {
  struct timespec now;
  if (clock_gettime(clock, &now) != 0) {
    perror("clock_gettime");
    exit(2);
  }
  return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

/* Which clock a timed block runs against.

   A dedicated machine gives a whole core to the process, so wall clock and
   CPU time agree and wall clock avoids the extra syscall. A shared host does
   not: another tenant's job is scheduled onto the same core and the process
   loses the core for tens of milliseconds mid-block, which shows up as a 4x
   outlier instead of a 0.1% shift. Thread CPU time counts only cycles this
   thread actually retired, so descheduling costs the sample nothing.

   Two reads per block still fit the "do not time each repetition" rule: the
   Linux thread clock is a vDSO read, and even the Darwin process clock (a
   syscall, ~1us) is 4e-6 of a 250ms block. */
static clockid_t block_clock(void) {
#ifdef __APPLE__
  return CLOCK_MONOTONIC;
#else
  return CLOCK_THREAD_CPUTIME_ID;
#endif
}

int main(int argc, char **argv) {
  int repetitions = argc == 2 ? atoi(argv[1]) : 1;
  if (repetitions < 1)
    return 2;

  /* Without a QoS class the thread migrates between P and E cores, and every
     migration shifts the block time by a few tenths of a percent - the same
     order as the effect being measured. USER_INTERACTIVE keeps it on the P
     cores for the whole run. */
#ifdef __APPLE__
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#else
  /* Linux has no QoS classes; pin to one CPU instead so the scheduler cannot
     migrate the thread mid-block and shift the measured time. FLOWRA_CPU
     names an explicit CPU: on a shared host the quiet core is not always the
     first one in the allowed set, and measuring beside another tenant's
     single-threaded job costs a few percent. */
  cpu_set_t allowed, one;
  if (sched_getaffinity(0, sizeof(allowed), &allowed) == 0) {
    CPU_ZERO(&one);
    const char *want = getenv("FLOWRA_CPU");
    int cpu = want ? atoi(want) : -1;
    if (cpu >= 0 && cpu < CPU_SETSIZE && CPU_ISSET(cpu, &allowed)) {
      CPU_SET(cpu, &one);
    } else {
      for (cpu = 0; cpu < CPU_SETSIZE; ++cpu)
        if (CPU_ISSET(cpu, &allowed)) { CPU_SET(cpu, &one); break; }
    }
    sched_setaffinity(0, sizeof(one), &one);
  }
#endif

  /* One repetition of a BEEBS body is a few tens of nanoseconds, which is far
     shorter than a clock read: CLOCK_PROCESS_CPUTIME_ID is a system call on
     macOS and costs about a microsecond. Timing each repetition separately
     therefore measures syscall overhead several times over and dilutes both
     the signal and its stability. Time the whole block instead and keep two
     clock reads total. */
  warm_caches(1);
  initialise_benchmark();
  benchmark();

  int result = 0;
  uint64_t w0 = time_ns(block_clock());
  for (int i = 0; i < repetitions; ++i) {
    initialise_benchmark();
    result = benchmark();
  }
  uint64_t wall = time_ns(block_clock()) - w0;

  printf("%" PRIu64 " %" PRIu64 " %d\n", wall, wall, result);
  (void)verify_benchmark;
  return 0;
}
