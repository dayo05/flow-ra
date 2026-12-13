/* Hosted builds: one call of `benchmark()` must run the body at least once.

   `support.h` derives REPEAT_FACTOR from BOARD_REPEAT_FACTOR, and
   `-DHAVE_BOARDSUPPORT_H=1` pulls in boardsupport.h which sets that to 1 for
   "the harness owns repetition". A hosted build that also passes CALIB_SCALE>0
   then evaluates 1 >> 9 == 0, so the loop is dropped at -O3 and both arms
   measure an empty function. Force the identity here.
*/
#ifndef FLOW_HOST_REPEAT_H
#define FLOW_HOST_REPEAT_H
#ifdef HAVE_BOARDSUPPORT_H
#undef REPEAT_FACTOR
#define REPEAT_FACTOR 1
#endif
#endif
