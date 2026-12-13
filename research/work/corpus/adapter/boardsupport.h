#ifndef BEEBS_BOARDSUPPORT_H
#define BEEBS_BOARDSUPPORT_H
/* Embench's harness owns the repetition and the timer, so BEEBS's own
   REPEAT_FACTOR loop is kept at one pass; the inner benchmark scaling
   (SCALE_FACTOR >> N) still normalises per-benchmark work. */
#ifndef BOARD_REPEAT_FACTOR
#define BOARD_REPEAT_FACTOR 1
#endif
#endif
