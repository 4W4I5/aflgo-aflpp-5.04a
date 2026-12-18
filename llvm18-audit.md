# LLVM 18 compatibility audit — AFLGo instrumenter and clang wrapper

Task: t_1678092d. Date: 2026-12-18. Repo: `/home/architect/aflgo` (WSL Ubuntu 24.04.5).
Audited against commit `3a0209f` ("Production hardening after audit", landed mid-audit at
15:33) plus the working tree as of ~15:45, which carries uncommitted edits to
`instrument/aflgo-pass.so.cc` (AFLGO_DEBUG logging). All build evidence below was
re-verified against that current state; see "Concurrent changes during the audit". No
changes were committed by this audit; `llvm18-audit.md` is its only addition.

## Verdict

**An LLVM 18 build is achievable with zero changes to the pass logic or the wrapper.**
A forced clean build against LLVM 18 succeeded: RC=0, no errors, no warnings, and the
built-in `test_build` end-to-end instrumentation test passed under clang-18. The same tree
also builds clean against LLVM 23 (RC=0, four deprecation warnings only).

No fork of the pass is needed. The source is already version-portable: the
`__has_include` gate at `instrument/aflgo-pass.so.cc:46-50` picks the right `PassPlugin.h`
location per LLVM version, and every IR-builder call used is valid on both 18 and 23.

The real risks are not compile errors. They are toolchain mismatches at build time and at
plugin-load time. A plugin built against one LLVM major crashes clang when a different
major loads it (measured, both directions, see F2). The fixes below are Makefile-level
consistency checks plus documentation, not source forks.

## Toolchains recorded (step 1)

| Component | Version | Location |
|---|---|---|
| OS | Ubuntu 24.04.5 LTS (WSL2) | — |
| LLVM 18 (apt, distro default) | clang 18.1.3 (1ubuntu1), llvm-config-18 → 18.1.3 | `/usr/lib/llvm-18`, libs `/lib/x86_64-linux-gnu/libLLVM.so.18.1` |
| LLVM 23 (apt.llvm.org) | clang 23.1.8 (++2024...+8bd1f7f0e771-1~exp1~20261215074251.108), llvm-config-23 → 23.1.8 | `/usr/lib/llvm-23`, libs `/usr/lib/llvm-23/lib/libLLVM.so.23.1` |

No install was needed; both toolchains were already present.

**Two different "defaults" exist on this host.** `~/.bashrc:120-122` prepends
`/usr/lib/llvm-23/bin` to PATH for interactive shells, so an interactive shell gets LLVM 23.
Non-interactive shells (`wsl -e bash -lc`, used by automation) get the distro default,
LLVM 18.1.3, because `/usr/bin/clang` and `/usr/bin/llvm-config` are the apt-18 binaries.
The same bare `make` therefore builds against different LLVM versions depending on how the
shell was started.

Current tree state: the committed `instrument/aflgo-pass.so` binary is an **LLVM 18** build,
not an LLVM 23 build. Evidence: disassembly of `llvmGetPassPluginInfo` shows
`movl $0x1,(%rdi)` (APIVersion=1) and writes only the four 18-era struct fields
(offsets 0x00-0x18). The live session's "default toolchain" build used the non-interactive
PATH, i.e. LLVM 18.

## Breakage list (steps 2-4)

Method: copied the tree to `/tmp/aflgo-audit-ee1uLd/src` (excluding `.git`), ran forced
clean builds (`make clean` first; a first attempt without `make clean` silently reused the
copied artifacts and proved nothing — worth knowing when reproducing), then ran a
plugin-vs-loader cross matrix. Full logs: `/tmp/aflgo-audit-ee1uLd/build18-full.log`,
`build23-full.log`, `caseC.log`.

### F1 — Makefile tool defaults follow PATH; no version-consistency check (high)

- File: `instrument/Makefile:18` (`LLVM_CONFIG ?= llvm-config`) and
  `instrument/Makefile:46-49` (`ifeq "$(origin CC)" "default"` → `CC = clang`,
  `CXX = clang++`).
- Error text: none at build time — the failure is silent. The same command produces
  different toolchains in interactive vs non-interactive shells (see above). Worse, a
  user-supplied `LLVM_CONFIG` is never checked against `CC`: both mixed-header compiles
  below succeed silently.
  - `clang++-23` + `llvm-config-18 --cxxflags` → RC=0, produces an APIVersion=1 plugin.
  - `clang++-18` + `llvm-config-23 --cxxflags` → RC=0 with the F4 warnings, produces an
    APIVersion=2 plugin.
- Classification: Makefile hardcoding of unversioned binary names (the inverse of an
  `llvm-config-23` literal; same effect). Not a source API issue.
- Minimal fix (pick one, both are Makefile-only):
  1. Add a consistency check to `test_deps` (after the existing >=14 check):
     ```make
     @CLANG_MAJOR=`$(CC) --version | sed -n "s/.*version \([0-9][0-9]*\).*/\1/p"`; \
     LLVM_MAJOR=`$(LLVM_CONFIG) --version | cut -d. -f1`; \
     if [ "$$CLANG_MAJOR" != "$$LLVM_MAJOR" ]; then \
       echo "[-] CC ($$CLANG_MAJOR) does not match $(LLVM_CONFIG) ($$LLVM_MAJOR)."; \
       echo "    Use a matched pair, e.g. CC=clang-18 CXX=clang++-18 LLVM_CONFIG=llvm-config-18"; \
       exit 1; fi
     ```
  2. Or derive the defaults from llvm-config instead of PATH: inside the existing
     `origin default` block, set `CC = $(shell $(LLVM_CONFIG) --bindir)/clang` (and likewise
     CXX). `/usr/lib/llvm-{18,23}/bin` both contain `clang`/`clang++`, verified.
- Documented invocation for LLVM 18 (verified RC=0):
  `make LLVM_CONFIG=llvm-config-18 CC=clang-18 CXX=clang++-18`

### F2 — Cross-major plugin loading crashes clang, both directions (critical, ABI)

- Files involved: none in the pass source (the header gate at
  `instrument/aflgo-pass.so.cc:46-50` already handles the move); this is a runtime ABI
  property of the plugin interface.
- Struct drift between releases:
  - LLVM 18: `/usr/lib/llvm-18/include/llvm/Passes/PassPlugin.h:33` →
    `#define LLVM_PLUGIN_API_VERSION 1`; `PassPluginLibraryInfo` has 4 fields.
  - LLVM 23: `/usr/lib/llvm-23/include/llvm/Plugins/PassPlugin.h:36` →
    `#define LLVM_PLUGIN_API_VERSION 2`; struct gained a 5th field
    (`PreCodeGenCallback`, defaulting to nullptr).
  - The header comment says the driver checks the version and "A mismatch is an error".
    Measured behavior is a crash, not a clean rejection. Do not rely on a loader-side
    guard.
- Measured cross matrix (wrapper-driven, `AFL_QUIET=1 AFL_CC=<loader> ./aflgo-clang
  test-instr.c`):

  | Plugin built against | Loader clang | Result |
  |---|---|---|
  | 18 | clang-18 | RC=0, instrumentation works |
  | 23 | clang-23 | RC=0, instrumentation works |
  | 18 | clang-23 | **SIGSEGV**, RC=134, `clang-23: error: unable to execute command: Segmentation fault (core dumped)` |
  | 23 | clang-18 | **dlopen failure**, RC=1: `symbol lookup error: ./aflgo-pass.so: undefined symbol: _ZN4llvm2cl6OptionC2ENS0_18NumOccurrencesFlagENS0_12OptionHiddenE` |

- The undefined symbol demangles to
  `llvm::cl::Option::Option(llvm::cl::NumOccurrencesFlag, llvm::cl::OptionHidden)`.
  It is exported by libLLVM-23 (`@@LLVM_23.1`, verified with `nm -D`) and is absent from
  `/lib/x86_64-linux-gnu/libLLVM.so.18.1` — a changed/removed signature between releases.
  Ubuntu clangs link LLVM dynamically (`ldd /usr/bin/clang-18` shows `libLLVM.so.18.1`,
  `libclang-cpp.so.18.1`), so the plugin resolves its symbols against the host clang's
  libraries at load time. That is the whole ABI story: same-major works, cross-major dies.
- Classification: ABI/soname issue plus changed signature (`cl::Option` ctor, struct
  layout). Not fixable inside `aflgo-pass.so.cc`; must be prevented by pairing toolchains
  at build time (F1) and at fuzz-compile time (F3).
- Minimal fix: none in the pass. Enforcement lives in F1 (build) and F3 (runtime).

### F3 — Wrapper execs plain `clang`/`clang++` from PATH at user compile time (medium)

- File: `instrument/aflgo-clang.c:95-103`. C++ mode (`aflgo-clang++`, `afl-clang-fast++`)
  defaults to `"clang++"` (line 99); C mode defaults to `"clang"` (line 102); both respect
  `AFL_CXX`/`AFL_CC` env overrides; `execvp` at line 372 resolves via PATH.
- Finding for step 4: there are **no hardcoded versioned clang binary names** in the
  wrapper — good. The version assumption is "whatever `clang` PATH finds must be the same
  major LLVM that built `aflgo-pass.so`", and nothing enforces it. If it differs, the user
  hits F2's crash at instrument time, far from the cause.
- Related checks that pass on both toolchains: `-fpass-plugin=` plugin loading
  (`aflgo-clang.c:118-121`) requires clang >= 14 — true for 18 and 23. `find_obj`
  (lines 36-80) only locates `aflgo-runtime.o`, no LLVM coupling.
- All 15 `examples/*.sh` set `CC=$AFLGO/instrument/aflgo-clang` but none set `AFL_CC`, so
  example runs inherit PATH's clang at fuzz-compile time.
- Existing mitigations (already in the tree): `Readme.md:254-255` and
  `instrument/README.md:31-34` document the match requirement; `build.sh:58-100` resolves
  a matched clang/llvm-config pair (`pick_pair`, newest-first over versions 23..14) and
  prints the exact `export AFL_CC=... AFL_CXX=...` lines when PATH's clang differs.
- Minimal fix (optional hardening, wrapper-only): bake the build-time compiler in as a
  fallback default, e.g. compile with
  `-DAFL_DEFAULT_CC=\"$(shell $(LLVM_CONFIG) --bindir)/clang\"` and use it at line 102 when
  `AFL_CC` is unset (same for C++). Trade-off: changes behavior for users who intentionally
  rely on PATH's clang. Recommendation: keep the wrapper as-is (PATH + env override matches
  AFL++ convention), land the F1 check, and keep the README guidance.

### F4 — Four deprecation warnings, LLVM 23 side only (low; no build breakage)

- File/lines (current working tree; the committed `b50f08e` numbering is in parentheses —
  uncommitted AFLGO_DEBUG edits shifted lines by +11):
  `instrument/aflgo-pass.so.cc:517` (506) and `:591` (580) —
  `warning: 'get' is deprecated: PointerType::get with pointee type is pending removal.
  Use Context overload. [-Wdeprecated-declarations]`;
  `instrument/aflgo-pass.so.cc:629` (618) and `:642` (631) —
  `warning: 'getPointerTo' is deprecated: Use PointerType::get instead [-Wdeprecated-declarations]`.
- LLVM 18 build produces **zero** warnings (verified). The Makefile does not use `-Werror`,
  so nothing breaks today. These are listed because a future `-Werror` gate would fail the
  23 build.
- Minimal fix if `-Werror` is ever added: version-gate the replacements, e.g.
  `#if LLVM_VERSION_MAJOR >= 23` around the new-form calls. Do not unify unconditionally —
  verify each replacement overload exists in 18 before landing (the suggested "Context
  overload" may not exist there). This is t_7246260e territory, not required for the 18
  build.

### Verified non-issues (checked, no action)

- No hardcoded versioned paths or libraries anywhere in `instrument/`, `build.sh`, or the
  wrapper: no `llvm-config-23` literal, no `-lLLVM-23` flag (grepped). The task brief's
  hypothesized `-lLLVM-23` hardcoding does not exist.
- `llvm-config-18 --cxxflags` includes `-I/usr/lib/llvm-18/include -std=c++17 ...`;
  `--ldflags` is `-L/usr/lib/llvm-18/lib` only. The `-shared` link tolerates undefined LLVM
  symbols; the loading clang resolves them at runtime. No include-path patching needed.
- `test_deps` gate "LLVM >= 14 required" (`Makefile:58-60`) passes on 18.1.3.
- Source API usage is version-portable as committed: `__has_include` PassPlugin.h gate
  (lines 46-50); typed IR-builder forms (`CreateLoad(Ty, ptr)`, `CreateGEP(Int8Ty, base,
  {idx})`, `PointerType::get(Int8Ty, 0)`) valid on 18 and 23; `MDNode::get(C, {})` needs
  >= 12; `Module::getModuleIdentifier()` returning `std::string` needs >= 15;
  `registerPipelineStartEPCallback` present in both.
- `-Wl,-znodelete` (`Makefile:33`) works with GNU ld on Ubuntu for both toolchains.
- The distance calculator is Boost-based with no LLVM coupling (out of scope here, not
  re-audited).

## Build results (step 2 evidence)

All from a clean tree copy; commands run inside `instrument/`:

1. `make clean && make LLVM_CONFIG=llvm-config-18 CC=clang-18 CXX=clang++-18`
   → **RC=0**. Zero errors, zero warnings. Plugin compile line used
   ``clang++-18 `llvm-config-18 --cxxflags` ... -shared aflgo-pass.so.cc `llvm-config-18 --ldflags` ``.
   `test_build` instrumented `test-instr.c` under clang-18 and both showmap runs differed:
   "[+] All right, the instrumentation seems to be working!"
2. `make clean && make LLVM_CONFIG=llvm-config-23 CC=clang-23 CXX=clang++-23`
   → **RC=0**. Four `-Wdeprecated-declarations` warnings (F4), nothing else. `test_build`
   passed under clang-23.
3. Cross matrix and mixed-header probes: see F2/F1 tables above.

Note for reproducers: always `make clean` first in a copied tree. Tar-copied artifacts can
end up newer than their sources, and make will skip the plugin rebuild while still printing
a success-looking log (this produced one false RC=0 before it was caught).

## Concurrent changes during the audit

Another live session (the directed-smoke / hardening lane) worked on this tree in parallel:

- Commit `3a0209f` "Production hardening after audit" landed at 15:33, mid-audit. It
  committed the build.sh pair-selection/warning logic and the Readme/instrument-README
  toolchain notes this audit cites (F3 mitigations), and added `NO_NYX/NO_UNICORN/NO_FRIDA=1`
  to the backend make call. The cited line anchors in build.sh (58-100) are unchanged.
- Uncommitted edits to `instrument/aflgo-pass.so.cc` add `AFLGO_DEBUG` logging in distance
  mode (`errs()` writes: loaded-entry count, per-BB distances, module summary with
  min/max). No new LLVM APIs — `errs()` comes from already-included
  `llvm/Support/raw_ostream.h`. Line numbers shift +11 versus the committed numbering.
- **Re-verified after these changes**: fresh copy of the current tree, forced clean builds
  against LLVM 18 → RC=0, zero warnings/errors, and against LLVM 23 → RC=0 with the same
  four F4 deprecation warnings at the shifted lines 517/591/629/642; `test_build` passed
  under both clangs (logs: `/tmp/aflgo-audit2-ReVkeo/build18-current.log`,
  `build23-current.log`). All conclusions in this audit hold for the current tree state.
- Stray untracked files observed at ~15:40, not touched by this audit: `directed-smoke.sh`
  at the repo root (looks like a misplaced copy of `examples/directed-smoke.sh`) and
  `distance/__pycache__/`. Flagged for the orchestrator / hardening lane.

## Recommendations for t_7246260e (landing the fixes)

1. Add the F1 consistency check (or bindir-derived CC/CXX defaults) to
   `instrument/Makefile` — this is the only change that prevents a whole class of silent
   misbuilds.
2. Keep `build.sh` as the documented entry point; it already selects matched pairs and
   warns about AFL_CC/AFL_CXX. Consider exposing the same selector for bare `make` users
   via README (e.g. `make LLVM_CONFIG=llvm-config-18 CC=clang-18 CXX=clang++-18`).
3. No changes needed in `aflgo-pass.so.cc` for LLVM 18 support. Optional, only if `-Werror`
   is introduced: version-gated cleanup of the four F4 warnings.
4. Rebuild both artifacts after landing fixes so the tree ships a plugin matching whichever
   toolchain is declared primary; today's committed binary is an LLVM 18 build while
   interactive shells default to LLVM 23.

## Appendix — reproduction commands

```bash
# in WSL, non-interactive shell (system LLVM 18 on PATH)
D=$(mktemp -d /tmp/aflgo-audit-XXXXXX); mkdir -p "$D/src"
cd /home/architect/aflgo && tar cf - --exclude=./.git . | tar xf - -C "$D/src"
cd "$D/src/instrument"
make clean
make LLVM_CONFIG=llvm-config-18 CC=clang-18 CXX=clang++-18   # RC=0, no warnings
make clean
make LLVM_CONFIG=llvm-config-23 CC=clang-23 CXX=clang++-23   # RC=0, 4 deprecations

# cross-load matrix (inside instrument/, swapping aflgo-pass.so)
AFL_QUIET=1 AFL_CC=clang-23 ./aflgo-clang test-instr.c -o /tmp/x   # per plugin above

# API version identifiers
grep -n "define LLVM_PLUGIN_API_VERSION" \
  /usr/lib/llvm-18/include/llvm/Passes/PassPlugin.h \
  /usr/lib/llvm-23/include/llvm/Plugins/PassPlugin.h
# 18 -> 1 (4-field struct), 23 -> 2 (5-field struct, +PreCodeGenCallback)

# which LLVM the committed binary was built against
objdump -d instrument/aflgo-pass.so | sed -n '/<llvmGetPassPluginInfo>:/,/ret/p'
# movl $0x1,(%rdi)  => APIVersion 1 => LLVM 18 build

# re-verification against the live tree (post 3a0209f + AFLGO_DEBUG edits)
D2=$(mktemp -d /tmp/aflgo-audit2-XXXXXX); mkdir -p "$D2/src"
cd /home/architect/aflgo && tar cf - --exclude=./.git . | tar xf - -C "$D2/src"
cd "$D2/src/instrument" && make clean
make LLVM_CONFIG=llvm-config-18 CC=clang-18 CXX=clang++-18   # RC=0, zero warnings
```