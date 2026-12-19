/*
 * Demo support for the argv_fuzzing example targets.
 *
 * The instrumented wrappers (instrument/aflgo-clang) already define the
 * core persistent-mode macros (__AFL_LOOP, __AFL_INIT,
 * __AFL_HAVE_MANUAL_CONTROL) via -D; this header adds only the argv-fuzz
 * extras they do not provide, mirroring afl/include/afl-record-compat.h.
 * Use with:  -I../../../afl/include -include afl-demo-compat.h
 */
#ifndef _HAVE_AFL_DEMO_COMPAT_H
#define _HAVE_AFL_DEMO_COMPAT_H

#include <unistd.h> /* read() */

#ifndef FUZZ_BUF_SIZE
#define FUZZ_BUF_SIZE 1024000
#endif

#ifndef __AFL_FUZZ_TESTCASE_BUF
#define __AFL_FUZZ_TESTCASE_BUF fuzz_buf
#endif

#ifndef __AFL_FUZZ_TESTCASE_LEN
#define __AFL_FUZZ_TESTCASE_LEN (read(0, fuzz_buf, FUZZ_BUF_SIZE))
#endif

#ifndef __AFL_FUZZ_INIT
#define __AFL_FUZZ_INIT() /* the wrappers' manual-control marker needs no hook */
#endif

/* --- Persistent-mode fallbacks (ISS-016) --------------------------------
   The aflgo-clang wrappers inject the real persistent macros via -D
   (__AFL_HAVE_MANUAL_CONTROL, __AFL_LOOP, __AFL_INIT). These #ifndef-guarded
   fallbacks let the demo sources build through the plain-C compiler DEMO_CC
   path as well, where no wrapper and no aflgo-runtime.o are available. */

#ifndef __AFL_HAVE_MANUAL_CONTROL
#define __AFL_HAVE_MANUAL_CONTROL 1
#endif

/* Stub for the forkserver handshake that __AFL_INIT() performs when a
   runtime is present: with a plain compiler there is nothing to
   synchronise, so the marker is a no-op. */
static inline void afl_demo_sync(void) { }

#ifndef __AFL_INIT
#define __AFL_INIT() afl_demo_sync()
#endif

#ifndef __AFL_LOOP
/* Minimal fallback persistent loop: cycles up to _max_cnt iterations, each
   test case being read from stdin via __AFL_FUZZ_TESTCASE_LEN. EOF reads
   simply yield empty (len <= 0) iterations; real forkserver-driven
   persistence comes from the wrapper + aflgo-runtime.o when they are used. */
#define __AFL_LOOP(_A) afl_demo_fallback_loop(_A)
static inline int afl_demo_fallback_loop(unsigned int _max_cnt) {
    static unsigned int _cycle = 0;
    return ++_cycle <= _max_cnt;
}
#endif

static unsigned char fuzz_buf[FUZZ_BUF_SIZE];

#endif /* _HAVE_AFL_DEMO_COMPAT_H */
