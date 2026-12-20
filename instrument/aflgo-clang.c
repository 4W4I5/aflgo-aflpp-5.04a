/*
   aflgo compiler
   --------------

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at:

     http://www.apache.org/licenses/LICENSE-2.0

 */

#define AFL_MAIN

#include "../afl/include/config.h"
#include "../afl/include/types.h"
#include "../afl/include/debug.h"
#include "../afl/include/alloc-inl.h"

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#ifndef AFLGO_VERSION
#define AFLGO_VERSION "dev"
#endif

static u8*  obj_path;               /* Path to runtime libraries         */
static u8** cc_params;              /* Parameters passed to the real CC  */
static u32  cc_par_cnt = 1;         /* Param count, including argv0      */


/* Try to find the runtime libraries. If that fails, abort. */

static void find_obj(u8* argv0) {

  u8 *afl_path = getenv("AFLGO");
  u8 *slash, *tmp;

  if (afl_path) {

    tmp = alloc_printf("%s/instrument/aflgo-runtime.o", afl_path);

    if (!access(tmp, R_OK)) {
      obj_path = alloc_printf("%s/instrument", afl_path);
      ck_free(tmp);
      return;
    }

    ck_free(tmp);

  }

  slash = strrchr(argv0, '/');

  if (slash) {

    u8 *dir;

    *slash = 0;
    dir = ck_strdup(argv0);
    *slash = '/';

    tmp = alloc_printf("%s/aflgo-runtime.o", dir);

    if (!access(tmp, R_OK)) {
      obj_path = dir;
      ck_free(tmp);
      return;
    }

    ck_free(tmp);
    ck_free(dir);

  }

  FATAL("Unable to find 'aflgo-runtime.o' or 'aflgo-pass.so'.");
 
}


/* Copy argv to cc_params, making the necessary edits. */

static void edit_params(u32 argc, char** argv) {

  u8 fortify_set = 0, asan_set = 0, x_set = 0, maybe_linking = 1, bit_mode = 0;
  u8 *name;

  cc_params = ck_alloc((argc + 128) * sizeof(u8*));

  name = strrchr(argv[0], '/');
  if (!name) name = argv[0]; else name++;

  if (!strcmp(name, "afl-clang-fast++") ||
      !strcmp(name, "aflgo-clang++"))
  {
    u8* alt_cxx = getenv("AFL_CXX");
    cc_params[0] = alt_cxx ? alt_cxx : (u8*)"clang++";
  } else {
    u8* alt_cc = getenv("AFL_CC");
    cc_params[0] = alt_cc ? alt_cc : (u8*)"clang";
  }

#ifdef AFL_PASS_LLVM_MAJOR
  {
    /* Audit F3 guard: aflgo-pass.so was built against one LLVM major. A
       cross-major plugin load crashes clang (plugin API v1 vs v2, changed
       cl::Option signature), so fail here with an actionable message. */
    char gcmd[512], gbuf[160];
    int vmajor = -1;
    FILE *gf = NULL;

    snprintf(gcmd, sizeof gcmd, "%s --version 2>/dev/null | head -1", cc_params[0]);
    gf = popen(gcmd, "r");

    if (gf) {
      if (fgets(gbuf, sizeof gbuf, gf)) {
        char *vp = strstr(gbuf, "version ");
        if (vp) vmajor = atoi(vp + 8);
      }
      pclose(gf);
    }

    if (vmajor > 0 && vmajor != AFL_PASS_LLVM_MAJOR) {
      fprintf(stderr,
              "[-] aflgo-pass.so targets LLVM %d, but '%s' reports LLVM %d.\n"
              "    Cross-major plugin loading crashes clang. Fix one of:\n"
              "      export AFL_CC=clang-%d AFL_CXX=clang++-%d\n"
              "    or rebuild: make -C instrument clean all LLVM_CONFIG=llvm-config-%d\n",
              AFL_PASS_LLVM_MAJOR, cc_params[0], vmajor, AFL_PASS_LLVM_MAJOR, AFL_PASS_LLVM_MAJOR, vmajor);
      exit(1);
    } else if (vmajor <= 0) {
      /* Version parse failed: make the skipped check visible. */
      fprintf(stderr, "[-] Could not parse LLVM major from '%s' --version; "
                      "skipping plugin ABI check.\n", cc_params[0]);
    }
  }
#endif

  /* There are two ways to compile afl-clang-fast. In the traditional mode, we
     use afl-llvm-pass.so to inject instrumentation. In the experimental
     'trace-pc-guard' mode, we use native LLVM instrumentation callbacks
     instead. The latter is a very recent addition - see:

     http://clang.llvm.org/docs/SanitizerCoverage.html#tracing-pcs-with-guards */

#ifdef USE_TRACE_PC
  /* trace-pc-guard coverage mode via clang's built-in SanitizerCoverage
     (valid on LLVM 18+). The old '-mllvm -sanitizer-coverage-block-threshold=0'
     knob does not exist in LLVM 18/23 (clang rejects it), so only the
     driver-level mode flag is passed; clang applies built-in defaults. */
  cc_params[cc_par_cnt++] = "-fsanitize-coverage=trace-pc-guard";
#  error AFLGO has not supported trace-pc-guard yet
#else
  /* Modern clang (>= 14) loads pass plugins with -fpass-plugin; the old
     '-Xclang -load -Xclang' form was replaced. */
  cc_params[cc_par_cnt++] =
      alloc_printf("-fpass-plugin=%s/aflgo-pass.so", obj_path);
#endif /* ^USE_TRACE_PC */

  cc_params[cc_par_cnt++] = "-Qunused-arguments";

  /* Detect stray -v calls from ./configure scripts. */

  /* ISS-013: main() guarantees argc >= 2 by the time we get here, so the
     bare "-v" probe is the two-element argv; the old argc == 1 test could
     never fire and configure probes always linked the runtime. */

  if (argc == 2 && !strcmp(argv[1], "-v")) maybe_linking = 0;

  u8 *pending_env = NULL;    /* env var waiting for its value (space form) */
  u8 *pending_opt = NULL;    /* the option flag itself, for diagnostics   */

  while (--argc) {
    u8* cur = *(++argv);

    if (pending_env) { setenv(pending_env, (char*)cur, 1); pending_env = pending_opt = NULL; continue; }

    /* AFLGo options: forward them to aflgo-pass.so through the environment.
       Under -fpass-plugin the plugin's cl::opt objects may not be registered
       yet when clang parses its -mllvm arguments, so env vars are the
       reliable channel. Both "-opt=value" and "-opt value" forms work.

       ISS-014: only the exact option token or "<opt>=<value>" matches; a
       longer flag that merely starts with the same letters (e.g.
       "-distancex=y") falls through to clang unchanged instead of being
       swallowed. */

    if (!strncmp(cur, "-distance", 9) && (cur[9] == '\0' || cur[9] == '=')) {
      u8 *eq = (u8*)strchr((char*)cur, '=');
      if (eq) setenv("AFLGO_DISTANCE_FILE", (char*)eq + 1, 1);
      else  { pending_env = (u8*)"AFLGO_DISTANCE_FILE"; pending_opt = cur; }
      continue;
    }

    if (!strncmp(cur, "-targets", 8) && (cur[8] == '\0' || cur[8] == '=')) {
      u8 *eq = (u8*)strchr((char*)cur, '=');
      if (eq) setenv("AFLGO_TARGETS_FILE", (char*)eq + 1, 1);
      else  { pending_env = (u8*)"AFLGO_TARGETS_FILE"; pending_opt = cur; }
      continue;
    }

    if (!strncmp(cur, "-outdir", 7) && (cur[7] == '\0' || cur[7] == '=')) {
      u8 *eq = (u8*)strchr((char*)cur, '=');
      if (eq) setenv("AFLGO_OUTDIR", (char*)eq + 1, 1);
      else  { pending_env = (u8*)"AFLGO_OUTDIR"; pending_opt = cur; }
      continue;
    }

    if (!strcmp(cur, "-m32")) bit_mode = 32;
    if (!strcmp(cur, "-m64")) bit_mode = 64;

    if (!strcmp(cur, "-x")) x_set = 1;

    if (!strcmp(cur, "-c") || !strcmp(cur, "-S") || !strcmp(cur, "-E"))
      maybe_linking = 0;

    if (!strcmp(cur, "-fsanitize=address") ||
        !strcmp(cur, "-fsanitize=memory")) asan_set = 1;

    if (strstr(cur, "FORTIFY_SOURCE")) fortify_set = 1;

    if (!strcmp(cur, "-shared")) maybe_linking = 0;

    if (!strcmp(cur, "-Wl,-z,defs") ||
        !strcmp(cur, "-Wl,--no-undefined")) continue;

    cc_params[cc_par_cnt++] = cur;

  }

  /* ISS-017: a space-form option at the very end of argv never received its
     value; fail loudly instead of dropping the flag silently. */

  if (pending_env)
    FATAL("option %s requires a value (e.g. %s <file>)",
          (char*)pending_opt, (char*)pending_opt);

  if (getenv("AFL_HARDEN")) {

    cc_params[cc_par_cnt++] = "-fstack-protector-all";

    if (!fortify_set)
      cc_params[cc_par_cnt++] = "-D_FORTIFY_SOURCE=2";

  }

  if (!asan_set) {

    if (getenv("AFL_USE_ASAN")) {

      if (getenv("AFL_USE_MSAN"))
        FATAL("ASAN and MSAN are mutually exclusive");

      if (getenv("AFL_HARDEN"))
        FATAL("ASAN and AFL_HARDEN are mutually exclusive");

      cc_params[cc_par_cnt++] = "-U_FORTIFY_SOURCE";
      cc_params[cc_par_cnt++] = "-fsanitize=address";

    } else if (getenv("AFL_USE_MSAN")) {

      if (getenv("AFL_USE_ASAN"))
        FATAL("ASAN and MSAN are mutually exclusive");

      if (getenv("AFL_HARDEN"))
        FATAL("MSAN and AFL_HARDEN are mutually exclusive");

      cc_params[cc_par_cnt++] = "-U_FORTIFY_SOURCE";
      cc_params[cc_par_cnt++] = "-fsanitize=memory";

    }

  }

#ifdef USE_TRACE_PC

  if (getenv("AFL_INST_RATIO"))
    FATAL("AFL_INST_RATIO not available at compile time with 'trace-pc'.");

#endif /* USE_TRACE_PC */

  if (!getenv("AFL_DONT_OPTIMIZE")) {

    cc_params[cc_par_cnt++] = "-g";
    // cc_params[cc_par_cnt++] = "-O3";
    cc_params[cc_par_cnt++] = "-funroll-loops";

  }

  if (getenv("AFL_NO_BUILTIN")) {

    cc_params[cc_par_cnt++] = "-fno-builtin-strcmp";
    cc_params[cc_par_cnt++] = "-fno-builtin-strncmp";
    cc_params[cc_par_cnt++] = "-fno-builtin-strcasecmp";
    cc_params[cc_par_cnt++] = "-fno-builtin-strncasecmp";
    cc_params[cc_par_cnt++] = "-fno-builtin-memcmp";

  }

  cc_params[cc_par_cnt++] = "-D__AFL_HAVE_MANUAL_CONTROL=1";
  cc_params[cc_par_cnt++] = "-D__AFL_COMPILER=1";
  cc_params[cc_par_cnt++] = "-DFUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION=1";

  /* When the user tries to use persistent or deferred forkserver modes by
     appending a single line to the program, we want to reliably inject a
     signature into the binary (to be picked up by afl-fuzz) and we want
     to call a function from the runtime .o file. This is unnecessarily
     painful for three reasons:

     1) We need to convince the compiler not to optimize out the signature.
        This is done with __attribute__((used)).

     2) We need to convince the linker, when called with -Wl,--gc-sections,
        not to do the same. This is done by forcing an assignment to a
        'volatile' pointer.

     3) We need to declare __afl_persistent_loop() in the global namespace,
        but doing this within a method in a class is hard - :: and extern "C"
        are forbidden and __attribute__((alias(...))) doesn't work. Hence the
        __asm__ aliasing trick.

   */

  cc_params[cc_par_cnt++] = "-D__AFL_LOOP(_A)="
    "({ static volatile char *_B __attribute__((used)); "
    " _B = (char*)\"" PERSIST_SIG "\"; "
#ifdef __APPLE__
    "__attribute__((visibility(\"default\"))) "
    "int _L(unsigned int) __asm__(\"___afl_persistent_loop\"); "
#else
    "__attribute__((visibility(\"default\"))) "
    "int _L(unsigned int) __asm__(\"__afl_persistent_loop\"); "
#endif /* ^__APPLE__ */
    "_L(_A); })";

  cc_params[cc_par_cnt++] = "-D__AFL_INIT()="
    "do { static volatile char *_A __attribute__((used)); "
    " _A = (char*)\"" DEFER_SIG "\"; "
#ifdef __APPLE__
    "__attribute__((visibility(\"default\"))) "
    "void _I(void) __asm__(\"___afl_manual_init\"); "
#else
    "__attribute__((visibility(\"default\"))) "
    "void _I(void) __asm__(\"__afl_manual_init\"); "
#endif /* ^__APPLE__ */
    "_I(); } while (0)";

  if (maybe_linking) {

    if (x_set) {
      cc_params[cc_par_cnt++] = "-x";
      cc_params[cc_par_cnt++] = "none";
    }

    switch (bit_mode) {

      /* ISS-006: prefer the bitness-specific runtime object when it exists,
         but fall back to the default aflgo-runtime.o when it was not built
         (e.g., 32-bit dev headers missing at make time) instead of
         misattributing the absence to compiler capability. */

      case 0:
        cc_params[cc_par_cnt++] = alloc_printf("%s/aflgo-runtime.o", obj_path);
        break;

      case 32: {

        u8 *rt32 = alloc_printf("%s/aflgo-runtime-32.o", obj_path);

        if (!access(rt32, R_OK)) {

          cc_params[cc_par_cnt++] = rt32;

        } else {

          WARNF("-m32 requested but aflgo-runtime-32.o is missing; falling "
                "back to aflgo-runtime.o (install 32-bit dev headers and "
                "re-run make in instrument/ for a true 32-bit runtime)");

          cc_params[cc_par_cnt++] = alloc_printf("%s/aflgo-runtime.o", obj_path);

        }

        break;
      }

      case 64: {

        u8 *rt64 = alloc_printf("%s/aflgo-runtime-64.o", obj_path);

        if (!access(rt64, R_OK)) {

          cc_params[cc_par_cnt++] = rt64;

        } else {

          WARNF("-m64 requested but aflgo-runtime-64.o is missing; falling "
                "back to aflgo-runtime.o (re-run make in instrument/ to "
                "build the bitness-specific runtime objects)");

          cc_params[cc_par_cnt++] = alloc_printf("%s/aflgo-runtime.o", obj_path);

        }

        break;
      }

    }

  }

  cc_params[cc_par_cnt] = NULL;

}


/* Main entry point */

int main(int argc, char** argv) {

  if (isatty(2) && !getenv("AFL_QUIET")) {

#ifdef USE_TRACE_PC
    SAYF(cCYA "aflgo-compiler (yeah!) [tpcg] " cBRI AFLGO_VERSION  cRST "\n");
#else
    SAYF(cCYA "aflgo-compiler (yeah!) " cBRI AFLGO_VERSION  cRST "\n");
#endif /* ^USE_TRACE_PC */

  }

  if (argc < 2) {

    SAYF("\n"
         "This is a helper application for aflgo. It serves as a drop-in replacement\n"
         "for clang, letting you recompile third-party code with the required runtime\n"
         "instrumentation. A common use pattern would be one of the following:\n\n"

         "  CC=aflgo-clang ./configure\n"
         "  CXX=aflgo-clang++ ./configure\n\n"

         "In contrast to the traditional afl-clang tool, this version is implemented as\n"
         "an LLVM pass and tends to offer improved performance with slow programs.\n\n"

         "You can specify custom next-stage toolchain via AFL_CC and AFL_CXX. Setting\n"
         "AFL_HARDEN enables hardening optimizations in the compiled code.\n\n");

    exit(1);

  }


  find_obj(argv[0]);

  edit_params(argc, argv);

  execvp(cc_params[0], (char**)cc_params);

  FATAL("Oops, failed to execute '%s' - check your PATH", cc_params[0]);

  return 0;

}
