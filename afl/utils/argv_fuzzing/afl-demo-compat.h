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

static unsigned char fuzz_buf[FUZZ_BUF_SIZE];

#endif /* _HAVE_AFL_DEMO_COMPAT_H */
