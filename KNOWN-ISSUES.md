# KNOWN-ISSUES — AFLGo port to AFL++ v5.03c

Record of mistakes found and fixed during the port from frozen AFL 2.57b to the
vendored AFL++ v5.03c under `afl/`. Each entry lists the problem, root cause,
fix, and status. Findings F1–F3 below refer to `llvm18-audit.md`.

## 1. Makefile stamp syntax error

- **Problem:** The aflgo-clang build rule failed with
  `/bin/sh: Syntax error: ')' unexpected`.
- **Root cause:** An extra closing parenthesis in the rule that derived the
  LLVM major version: `-DAFL_PASS_LLVM_MAJOR=*** cut -d. -f1))`.
- **Fix:** Flatten the command into plain shell variables `LLVM_BINDIR` and
  `LLVM_MAJOR_NUM` in `instrument/Makefile`, then use
  `-DAFL_PASS_LLVM_MAJOR=$(LLVM...UM)` (audit F1 support).
- **Status:** Fixed.

## 2. Duplicate toolchain-consistency check

- **Problem:** `instrument/Makefile` had two overlapping checks: a weaker
  generic version check and no clear plugin-ABI guidance on mismatch.
- **Root cause:** Historical layering; the original AFL checks predated the
  LLVM plugin ABI work.
- **Fix:** Removed the duplicate weaker check. Kept one stronger plugin-ABI
  check (clang/LLVM version match) with an empty-major guard, plus advice for
  matched pairs: `make TOOLCHAIN=$$LLVM_MAJOR`.
- **Status:** Fixed.

## 3. Cross-major plugin ABI crash (audit F2)

- **Problem:** Loading a pass plugin built against one LLVM major into clang of
  another major crashes clang, in both directions.
- **Root cause:** LLVM 18 plugins use plugin API v1; LLVM 23 uses v2. The
  `cl::Option` signature changed between the two API generations.
- **Fix:** Guard added in `instrument/aflgo-clang.c`: the build stamps
  `-DAFL_PASS_LLVM_MAJOR=$(LLVM...M)`, and the wrapper runs a runtime
  `--version` check before compiling. On mismatch it exits with an actionable
  message (set `AFL_CC`/`AFL_CXX` to matching versions, or rebuild against the
  matching `llvm-config`).
- **Status:** Fixed; compile verified on LLVM 18 and LLVM 23 (see Verification).

## 4. Wrapper PATH hazard (audit F3)

- **Problem:** The wrapper execs plain `clang`/`clang++` from `PATH`. Those may
  be a different LLVM major than the `llvm-config` used to build headers and
  libraries, triggering the F2 crash at instrument time, far from the cause.
- **Root cause:** No version pinning between plugin build and user compile.
- **Fix:** Guard in `aflgo-clang.c` (same runtime check as item 3) plus
  Toolchain selection documentation in `Readme.md` and a `TOOLCHAIN=<major>`
  selector in `build.sh` that sets the matching `LLVM_CONFIG`, `CC`, and `CXX`
  triple.
- **Status:** Fixed; documented.

## 5. Line-ending drift (LF normalization)

- **Problem:** Shell/Python/Make sources can pick up CRLF on Windows mirrors
  (`core.autocrlf=true`), and WSL bash then fails on the line endings.
- **Root cause:** No `.gitattributes` policy for text files.
- **Fix:** Added `.gitattributes` pinning `*.sh`, `*.py`, `*.c`, `*.h`, `*.cc`,
  `*.pl`, `Makefile`, `GNUmakefile`, and `*.mk` to LF (`text eol=lf`).
- **Status:** Fixed.

## 6. Mirror clone quirk (Windows UNC paths)

- **Problem:** Cloning/mirroring via the `\wsl$\...` path form fails with
  "repository does not exist".
- **Root cause:** Git on Windows resolves `\\wsl$\...` differently from the
  newer `//wsl.localhost/...` UNC form; additionally, for UNC repos, git's
  `safe.directory` entries must include the `/.git` suffix to match.
- **Fix:** Use `//wsl.localhost/Ubuntu-24.04/home/architect/aflgo` as the
  remote URL, and add both plain and `/.git`-suffixed paths to `safe.directory`.
- **Status:** Fixed; documented in `mirror-plan.md` (that file was a dangling
  reference until fix-wave 2 created it — see entry 30).

## 7. F3 guard failed open without a trace

- **Problem:** When the `--version` parse left `vmajor <= 0`, the plugin ABI
  check was silently skipped: no output told the user the check never ran.
- **Root cause:** The guard only had a mismatch branch; no failure branch.
- **Fix:** Added an `else if (vmajor <= 0)` branch in
  `instrument/aflgo-clang.c` that prints one line,
  `[-] Could not parse LLVM major from '<cc>' --version; skipping plugin ABI
  check`, so the skipped check is visible.
- **Status:** Fixed.

## 8. Missing trailing newline in instrument/.gitignore

- **Problem:** The file ended without a newline after the `llvm_tools`
  pattern, so any future appended pattern would concatenate onto the last line.
- **Root cause:** The last pattern was written without a terminating newline.
- **Fix:** Appended a single trailing newline after `llvm_tools`.
- **Status:** Fixed.

## 9. SHM accumulator layout not documented at its definition

- **Problem:** `AFLGO_SHM_EXTRA=16` in `afl/include/config.h` covers both
  accumulator layouts, but the comment only described the 64-bit case.
- **Root cause:** The hit-count offset differs by target width (x86_64 counts
  at `MAP_SIZE + 8`, 32-bit at `MAP_SIZE + 4`; see `MapCntLoc` in
  `instrument/aflgo-pass.so.cc`) and this was not stated near the define.
- **Fix:** Extended the AFLGo SHM comment in `afl/include/config.h` to cover
  both layouts, with a pointer to `MapCntLoc`. One location, comment-only.
- **Status:** Fixed.

## 10. Untracked audit document referenced by the docs

- **Problem:** `Readme.md` and `instrument/README.md` reference
  `llvm18-audit.md`, but the file was untracked; the references dangled.
- **Root cause:** The audit document was never staged.
- **Fix:** Staged `llvm18-audit.md` alongside this integration commit.
- **Status:** Fixed.

## 11. `build.sh` missing the execute bit

- **Problem:** A fresh clone cannot run `./build.sh`: exit 126,
  `bash: line 1: ./build.sh: Permission denied`. Found during the t1
  fresh-clone test.
- **Root cause:** `build.sh` is committed as mode `100644`. All
  `examples/*.sh` scripts are `100755`, so only the root build script is
  inconsistent.
- **Fix:** Set the execute bit in the index: `chmod +x build.sh && git
  update-index --chmod=+x build.sh`.
- **Status:** Fixed — `build.sh` is mode `100755` in the index; landed in
  0ad8a13.

## 12. `demo-so.c` stored as a CRLF blob

- **Problem:** A fresh clone reports a spurious diff on
  `afl/utils/qbdi_mode/demo-so.c`; git warns "CRLF will be replaced by LF the
  next time Git touches it". The diff is line endings only.
- **Root cause:** The file was committed with CRLF endings while
  `.gitattributes` pins `*.c` to LF; the blob was never renormalized.
- **Fix:** Renormalize the file to LF: `git add --renormalize
  afl/utils/qbdi_mode/demo-so.c`.
- **Status:** Fixed — blob renormalized to LF (`i/lf w/lf`, matching
  `.gitattributes` `*.c eol=lf`); landed in 0ad8a13.

## 13. Sub-minute `-c` produces a NaN schedule

- **Problem:** `afl-fuzz -c 30s` (any value below one minute) reports
  "time-to-exploitation 0 minute(s)" and per-seed scoring goes NaN:
  `[AFLGO t=0s] seed=0 distance=1056.0000 T=-nan factor=-nan score=0.0`
  (seen with `-c 15s` under `AFLGO_DEBUG=1`).
- **Root cause:** The exploitation time is truncated to whole minutes, so a
  sub-minute `-c` collapses to 0 and the cooling-schedule math divides by
  zero.
- **Fix:** Accept sub-minute precision (or guard the zero case) in the `-c`
  parsing and schedule computation.
- **Status:** Fixed — sub-minute `-c` accepted with a finite schedule;
  verified by acceptance check 3 (`-c 15s`, 144 trace lines, all
  T/distance/factor values finite); landed in 0ad8a13.

## 14. Silent degradation on missing, malformed, or empty inputs

- **Problem:** Three t5 negative cases all return RC=0 but give no feedback:
  (a) no `-targets`/`-distance` at all -> generic instrumentation with no
  directed artifacts; (b) targets that point nowhere -> empty `Ftargets.txt`,
  same silent fallback; (c) malformed distance lines (no comma) -> silently
  folded into distance 0 via `atof`.
- **Root cause:** The input-validation path has no warning branch; every bad
  or missing input degrades quietly instead of telling the user.
- **Fix:** Emit a one-line warning per case: neither targets nor distance
  provided; empty/unmatched target list; unparseable distance line.
- **Status:** Fixed — `[!] WARNING:` branches for missing/empty/malformed
  inputs (pass plus pipeline driver); landed in 277c4ea, building on the
  0ad8a13 input-validation work.

## 15. Parallel-build append corruption + strict `distance.bin` assert

- **Problem:** In the t4 libxml2 sweep, `make -j4` corrupted the pass's
  append-mode artifacts: fused lines (`xmlBufGetInputBasedebugXML.c:1354`),
  empty first lines, missing fields (8 malformed of 72,631 `BBcalls.txt`
  lines). `distance.bin` then aborted on its strict `assert(splits.size()==2)`
  at the distance step.
- **Root cause:** Concurrent parallel-make jobs append to shared
  `BBcalls.txt`/`BBnames.txt` without serialization, and the calculator
  rejects any line that is not exactly `name,name`.
- **Fix:** Serialize (or lock) the append writes and make line parsing
  tolerant of optional fields, warning instead of aborting.
- **Status:** Fixed — `distance.bin` now normalizes BB names
  (whitespace/trailing-colon tolerant) and skips/warns on fused or truncated
  artifact lines instead of aborting; landed in 277c4ea; acceptance check 7
  verifies the tolerant parsing.

## 16. Cosmetic notes from the t4/t5 sweep

- **(a) Demo target error ignored by design.** The `argv_fuzz_persistent_demo`
  rule fails with `Error 127` (command not found: it calls `../../afl-cc`,
  which is not resolvable in that sub-make context), and GNUmakefile's
  binary-only target marks the failure `(ignored)`, so the build still exits
  RC=0. *Root cause:* demo utilities are optional; the failure is swallowed.
  *Fix:* none required; optionally guard or silence the demo rule so the
  ignored error stays intentional and visible. *Status:* Fixed — demo rule now uses `DEMO_CC` (prefers
  `../../../instrument/aflgo-clang`, falls back to `$(CC)`) plus
  `DEMO_CFLAGS` and the new `afl-demo-compat.h` shim, with the GNUmakefile
  ignored-failure semantics preserved; landed in 277c4ea.
- **(b) cb-multios environment assumptions undocumented.** `Palindrome.sh`
  inherits cb-multios expectations: its build gates on a `python` binary plus
  the `xlsxwriter` and `Crypto` modules, and cmake can pick up a Windows
  `ninja` from `/mnt/c/.../depot_tools` whose shebang has CRLF endings
  (`bash\r`) under WSL interop. *Root cause:* the example script documents
  neither assumption nor sanitizes the host environment. *Fix:* document them
  in the example README; use the documented escape hatch
  `NO_PYTHON_I_KNOW_WHAT_I_AM_DOING_I_SWEAR` and a sanitized PATH (exclude
  `/mnt/c`) so cmake falls back to make. *Status:* Fixed — assumptions documented in the new `examples/README.md`
  and per-script headers (python gates,
  `NO_PYTHON_I_KNOW_WHAT_I_AM_DOING_I_SWEAR` escape hatch, WSL PATH
  sanitization excluding `/mnt/c`); landed in 277c4ea.
- **(c) Stale CMake remnants on repo copies.** `build/CMakeCache.txt`,
  `build/CMakeFiles/`, and similar files are carried as untracked remnants on
  working copies. *Root cause:* no ignore rule covers the cmake/build output
  directory. *Fix:* add the cmake remnants to `.gitignore` if they stay
  untracked. *Status:* Fixed — CMake/build remnants are covered by the added ignore rules
  (`examples/.gitignore`, `instrument/.gitignore`); landed in 277c4ea.

## 17. Build artifacts swept into the fix commit

- **Problem:** The test-phase fix commit was created with `git add -A` while the
  repo had no root `.gitignore`. It pulled ~20 MB of regeneratable build output
  into version control: CMake trees for both toolchains (240 remnant files) and
  audit evidence directories.
- **Root cause:** No repository-level ignore policy, so `git add -A` staged every
  file present in the worktree.
- **Fix:** Added a root `.gitignore` (per-toolchain build directories with an
  exception for the curated `build/example_inventory.json`, `/audit/`, CMake
  remnants, objects), untracked regeneratable build output from the index while
  keeping curated files, and committed the cleanup as an additive follow-up —
  history stays append-only since nothing was pushed at that point.
- **Status:** Fixed.

## 18. Silent empty intermediates in the directed pipeline

- **Problem:** During the hello-world directed-fuzz wave (2026-12-19) the
  distance step exited RC=0 while writing an empty distances file, and a
  separately derived target list came back as an empty `Ftargets.txt` — with
  no warning explaining either. Both failure modes look like success at the
  shell level.
- **Root cause:** Two matching gaps with no feedback branch. (a) The node
  matcher in `distance/distance_calculator/distance.bin.cc` (`node_name()`)
  wraps queries as `{name}` (call graph) / `{name:` (CFG), while the pass's
  `BBnames.txt` entries carry a trailing colon (`hello.c:6:`), producing
  `{hello.c:6::}`, which never matches CFG labels. (b) Target matching runs at
  instruction debug-location granularity, so bare signature/attribute-only
  lines match nothing (compare #14).
- **Fix:** Clean the name lists before distance computation (strip trailing
  colons, dedupe) — the step `examples/directed-smoke.sh` already performs
  (`rev | cut -d: -f2- | rev | sort | uniq`) — and give targets lines that
  carry instructions (signature plus body lines). The new acceptance harness
  `/tmp/ossfuzz-hello-checks/checks.sh` encodes both steps. No source change
  committed; a warning branch would complement the #14 work.
- **Status:** Fixed — name lists are cleaned (trailing colons stripped,
  deduped) before distance computation, target matching reports partial/total
  misses via `[!] WARNING:` instead of failing silently, and the new
  `distance/gen_distance_pipeline.sh` driver sequences the steps; landed in
  277c4ea. The earlier workaround remains verified by the acceptance harness
  (7/7 checks, 2026-12-19).

## 19. Preprocessing artifact filenames are convention-only

- **Problem:** Hand-wiring `distance.bin` / `gen_distance_fast.py` can pick
  inconsistent artifact names (e.g. asking for `BBCalls.txt` when the pass
  emits `BBcalls.txt`); mismatches surface only as file-not-found errors or,
  worse, silently empty intermediates at distance time.
- **Root cause:** The tools consume explicit paths with no shared defaults or
  schema validation; nothing in the repo enforces one naming scheme (verified
  by repo-wide grep: no hardcoded `BBCalls` literal exists anywhere).
- **Fix:** Treat the pass's emitted set as canonical — `BBnames.txt`,
  `BBcalls.txt`, `Fnames.txt`, `Ftargets.txt`, plus `dot-files/`
  (`cg-*.dot`, `cfg.*.dot`) — and wire consumers to those names, or add a
  small end-to-end driver so callers stop hand-assembling the steps that
  `examples/directed-smoke.sh` already sequences.
- **Status:** Fixed — the pass-emitted canonical name set is now wired through
  the consumers, with tolerant name normalization on both producer and consumer
  sides and the end-to-end driver `distance/gen_distance_pipeline.sh` removing
  manual assembly; landed in 277c4ea. Acceptance checks 10-12 verify naming
  consistency without renames.

## 20. Makefile toolchain stamp: switching TOOLCHAIN did not force a rebuild

- **Problem:** Rebuilding with a different `TOOLCHAIN` while sources stayed
  unchanged left the previous toolchain's artifacts in place: make saw the
  binaries as up-to-date, skipped the recompile, and stale
  `-DAFL_PASS_LLVM_MAJOR` stamps stayed baked into `aflgo-clang` and
  `aflgo-pass.so`. A mixed-major tree then crashes clang at plugin load (or
  fails loudly at `test_build`).
- **Root cause:** `instrument/Makefile` had no toolchain-dependent
  prerequisite; the instrument binary targets depended only on sources, so a
  `TOOLCHAIN` change alone never invalidated them.
- **Fix:** Add a per-toolchain stamp file (`.toolchain-<major>.stamp`) that
  records `TOOLCHAIN`, `LLVM_CONFIG`, `CC`, `CXX` and the resolved LLVM major;
  every instrument binary target now depends on it. The stamp recipe rewrites
  it only when the recorded configuration actually changes, so repeated builds
  with the same toolchain stay incremental, and `clean` removes all stamps.
- **Verified:** bare `make TOOLCHAIN=18 all` after an LLVM-23 state forced a
  full clang-18 recompile (RC=0) and re-stamped; an identical rerun stayed
  incremental; acceptance check 11 covers the switch; both
  `TOOLCHAIN=18 ./build.sh` and `TOOLCHAIN=23 ./build.sh` returned RC=0.
- **Known limitation:** returning to a previously used toolchain whose stamp
  file still exists with identical content does not re-touch it, so an
  away-and-back switch (23 -> 18 -> 23) can leave intermediate-toolchain
  binaries; the `test_build` cross-major guard catches this loudly.
  Workaround: `make clean all TOOLCHAIN=<major>` or remove the stale stamp.
- **Update (fix-wave 2):** the residual gap above is resolved by per-target
  `<target>.toolchain` witness files, which force a real rebuild at every
  toolchain switch including A -> B -> A round-trips — see entry 22.
- **Status:** Fixed — landed in 277c4ea (`instrument/Makefile` stamp plus
  `clean` rule); supervisor-verified live on 2026-12-19.

## 21. Basic-block identifiers collide across BBs on one source line

- **Problem:** The instrumentation pass named every basic block
  `<file>:<line>` from only the first debug-bearing instruction; clang splits
  one source line into several BBs, so distinct BBs collided on identical
  names — duplicate keys appeared in `BBnames.txt` and `distance.cfg.txt` and
  distances could land on the wrong site.
- **Root cause:** The naming scheme had no per-BB disambiguator.
- **Fix:** A shared `make_bb_name()` helper appends a per-function BB index
  (`<file>:<line>.<idx>`) and is used in BOTH the preprocessing and distance
  branches, keeping the `<file>:<line>` prefix so target matching is
  unaffected. The same pass work adds an existence check before creating
  `__afl_area_ptr`/`__afl_prev_loc`, fixes a latent uninitialized local in the
  naming loop, and escapes function names in call-graph DOT output via a
  shared `dot_escape()` helper.
- **Verified:** harness check 13 (BB-name uniqueness) plus directed-smoke
  showing indexed names (two BBs on one line -> `smoke-target.c:25.7` and
  `:25.8`); ISS-001/019/030/032.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 22. Toolchain round-trips left the intermediate toolchain's binaries in place

- **Problem:** With a single shared `.toolchain-<major>.stamp`, an
  away-and-back switch (18 -> 23 -> 18) reported "up to date" even though the
  binaries had been built with the intermediate toolchain — the residual gap
  recorded under entry 20.
- **Root cause:** A stamp keyed by toolchain name tracks config *changes*, not
  whether the existing binaries were built with the requested config;
  returning to a previously used config defeats it.
- **Fix:** Per-target witness files: every instrument binary target depends on
  its own `<target>.toolchain` marker (`aflgo-clang.toolchain`,
  `aflgo-pass.so.toolchain`, `aflgo-runtime.o.toolchain`,
  `aflgo-runtime-32.o.toolchain`, `aflgo-runtime-64.o.toolchain`), regenerated
  whenever the recorded config differs from the current request; repeated
  builds with the same config stay incremental and `clean` removes all
  witnesses.
- **Verified:** live-tree sequence 23 -> 18 forced a full clang-18 recompile +
  re-witness, an identical rerun stayed incremental, and 18 -> 23 forced the
  rebuild again; harness check 17; ISS-002.
- **Status:** Fixed in fix-wave 2; supersedes entry 20's known limitation;
  supervisor-verified live on 2026-12-19.

## 23. Distance knobs were consumed without validation or clamping

- **Problem:** Negative distances silently wrapped to huge unsigned values,
  huge distances silently overflowed the x100 int bake, non-finite (nan/inf)
  values passed through, and `AFLGO_SELECTIVE` accepted any string.
- **Root cause:** No validation/clamp stage in the pass's knob parsing.
- **Fix:** `AFLGO_SELECTIVE` is validated against its domain (0 or 1, FATAL
  otherwise); negative distances clamp to 0 with a WARNF; values exceeding the
  int bake clamp at INT_MAX with a WARNF; non-finite distances are rejected
  with a warning and defaulted.
- **Verified:** harness checks 14 (knob validation) and 15 (distance clamping:
  negative -> 0, overflow -> INT_MAX with warnings); ISS-009/010/011/012.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 24. Wrapper CLI swallowed lookalike flags and dropped dangling options

- **Problem:** The `aflgo-clang` option parser matched prefixes, so any flag
  starting with `-distance`/`-targets`/`-outdir` (e.g. `-distancex=y`) was
  swallowed instead of passed through; a dangling option at the end of argv
  was silently dropped; the `-v` detection branch was dead code because
  configure probes always link the runtime; and the demo fallback path lacked
  persistent-mode macros.
- **Root cause:** Prefix matching without option-boundary handling, no
  trailing-option check, and an incomplete compat header for the demo target.
- **Fix:** Exact-boundary matching — both `-flag=value` and space-separated
  forms set the three `AFLGO_*` env vars while longer flags fall through to
  clang unchanged; a dangling trailing option now fails with "option %s
  requires a value"; the dead `-v` branch is handled;
  `afl/utils/argv_fuzzing/afl-demo-compat.h` supplies the argv-fuzzing macros
  on top of the core persistent-mode macros (`__AFL_LOOP`, `__AFL_INIT`,
  `__AFL_HAVE_MANUAL_CONTROL`).
- **Verified:** harness check 16 (argv shim: `-distancex=y` rejected, not
  swallowed; boundary contract proven via stubs + live lookalike rc=1);
  ISS-013/014/016/017.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 25. Distance-pipeline tools mishandled dotted paths, dotted names and unusable results

- **Problem:** `distance.bin` read out of bounds on dot-less/short `-d` paths
  (`splits.end()[-2]`); `gen_distance_fast.py` truncated multi-dot function
  names at the last dot, silently dropping that CFG's distances with RC=0;
  `distance.bin` exited 0 with NO output file when results were unusable;
  resume crashed on a non-integer state file; and merged `callgraph.dot`
  re-emitted the graph-level label as a node-classified line.
- **Root cause:** Unguarded token indexing, last-dot-segment name extraction,
  silent no-match branches, and unfiltered attribute lines in node bucketing.
- **Fix:** Size-guarded caller extraction falling back to the full basename;
  known `cfg.` prefix / `.dot` suffix stripped instead of `split('.')[-2]`,
  with an explanatory warning + rc=1 when a CFG name matches no call-graph
  node (and rc=1 + message for an empty `cg_distance` in CFG mode); resume
  warns and defaults STEP=0 on a non-integer state file; `label=` attribute
  lines are skipped so they are not bucketed as nodes.
- **Verified:** lane-A probe runs (dot-less `-d` paths, dotted CFG names,
  malformed state file) plus harness checks 9-10 for warning/naming
  conventions; ISS-003/004/015/018/031.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 26. Build portability: non-interactive installs and 32-bit support

- **Problem:** `build.sh` assumed an interactive sudo or root session and
  could hang on a password prompt in non-interactive shells/CI; `-m32`
  support was inconsistent across build deps, Makefile, wrapper and examples
  (no 32-bit dev dependency declared; the wrapper FATALed instead of falling
  back when bitness-specific runtime objects were absent).
- **Root cause:** Unconditional privileged install path and an all-or-nothing
  runtime-object switch.
- **Fix:** Dependency installation resolves non-interactively — root uses
  `apt-get`, passwordless sudo uses `sudo apt-get`, otherwise installation is
  skipped with a printed WARNING listing the required packages (build-essential
  cmake clang libboost-all-dev gcc-multilib); every apt invocation is guarded
  and redirected `</dev/null` so prompts fail fast, and `apt-get update`
  failures are non-fatal. `gcc-multilib` added to the dependency list;
  `-m32`/`-m64` runtime objects WARNF-fall back to `aflgo-runtime.o` when the
  bitness-specific object is absent instead of FATAL.
- **Verified:** both live-tree `TOOLCHAIN=18`/`TOOLCHAIN=23` `./build.sh` runs
  RC=0; ISS-005/006.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 27. Root CMakeLists diverged from the Makefile build posture

- **Problem:** The root `CMakeLists.txt` used a different warning posture than
  `instrument/Makefile` and left the CMP0167 Boost-discovery policy unset,
  producing developer warnings at configure time.
- **Root cause:** The CMake path was written independently of the Makefile
  path with no policy pinning.
- **Fix:** `cmake_policy(SET CMP0167 NEW)` pinned (guarded by `if(POLICY ...)`)
  near the top before any `find_package()`; `aflgo-pass` gets
  `-fno-rtti -Wall -Wno-pointer-sign` and `aflgo-clang` gets
  `-Wall -Wno-pointer-sign`, matching the Makefile warning posture.
- **Verified:** out-of-tree CMake configure+build with LLVM 23 RC=0 without
  the CMP0167 warning (lane-B copy verification) and clean live-tree builds;
  ISS-024.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 28. Fuzzer dry run gave up on slow targets; PFATAL appended misleading OS messages

- **Problem:** Targets slower than ~1s/exec aborted during the dry run with no
  adaptation; `PFATAL` appended a misleading errno-derived "OS message" to
  pure parse errors.
- **Root cause:** A fixed default exec timeout with no calibration feedback,
  and unconditional errno text on every PFATAL.
- **Fix:** In the dry-run `FSRV_RUN_TMOUT` else-branch (gated by
  `#ifdef AFLGO_IMPL`), `afl->fsrv.exec_tmout` is auto-raised from calibration
  data (observed = exec_us rounded up, else slowest_exec_ms, else old*4; new =
  observed*3+500 or old*4 fallback; minimum 2x old, capped at
  `AFLGO_DRYRUN_TMOUT_CAP` = 60000 ms) with a WARNF suggesting an explicit
  `-t`; `++cal_failures` keeps the all-seeds-timeout guard working. Parse
  errors no longer carry errno noise.
- **Verified:** lane-A runtime probes (slow-target dry run); ISS-020/033;
  live-tree builds RC=0 on both toolchains.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 29. Example scripts were not portable to modern clang defaults / dependencies

- **Problem:** The jasper example could not build under modern clang defaults
  (implicit function declarations, pointer-type mismatches and format-string
  issues are errors by default in C99+); the libming examples required a
  freetype dependency the scripts neither installed nor disabled ("Could not
  detect freetype-config!").
- **Root cause:** Legacy targets assumed era-typical compiler leniency and an
  unguarded configure-time dependency.
- **Fix:** jasper exports `COMPAT_FLAGS`
  (`-Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types
  -Wno-error=format`) applied to CFLAGS/CXXFLAGS of BOTH configure
  invocations, with a rationale comment; libming configures with
  `--disable-freetype` in both rounds unless the user explicitly enables it.
- **Verified:** harness check 18 — 3/3 example scripts carry the required fix
  elements and stub-driven builds are green; ISS-007/008.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 30. Documentation drift and unpinned markdown line endings

- **Problem:** `FEATURES-COMPARISON.md` currency claims were stale;
  `Readme.md`'s "Patched files" list was incomplete (`src/afl-fuzz-run.c`
  missing) and its Requirements under-specified the Boost components;
  `instrument/README.md` symlink wording was inaccurate; `examples/README.md`
  omitted the `directed-smoke.sh` harness; Readme step-5 BBcalls cleanup was
  stricter than any example uses with a leftover debug comment; KNOWN-ISSUES
  entry 6 referenced a non-existent `mirror-plan.md`; and markdown line
  endings were unpinned (KNOWN-ISSUES.md committed CRLF while other docs were
  LF).
- **Root cause:** Docs drifted from the tree across waves and no
  line-ending attribute governed markdown.
- **Fix:** All named documents refreshed to match the tree; `mirror-plan.md`
  created (remote URL forms, safe.directory with the `/.git` suffix,
  line-ending notes); `.gitattributes` gained `*.md text eol=lf` and the
  markdown files were renormalized once with `git add --renormalize '*.md'`.
- **Verified:** lane-B doc pass + this file's entries;
  ISS-021/022/023/025/026/027/028/029.
- **Status:** Fixed in fix-wave 2; supervisor-verified live on 2026-12-19.

## 31. Vendored backend refresh dropped AFLGo integration points on the stable-tip update

- **Problem:** Refreshing the vendored AFL++ backend from dbaf119 (v5.03c) to
  the `stable` tip d798677 ("Merge pull request #2939 from AFLplusplus/dev",
  self-reported version "++5.04a") collided with upstream restructuring: the
  directed-fuzzing hooks risked being silently lost or half-overwritten in
  exactly the files upstream refactored (forkserver distance tracking, queue
  seeding, dry-run handling, CLI option parsing).
- **Root cause:** A wholesale vendor sync replaces upstream files without a
  downstream-patch reconciliation step; AFLGo's changes live as `AFLGO_IMPL`
  hunks inside those same files.
- **Fix:** Reconciled the port's hunks against the new base and re-landed
  them: `include/config.h` (AFLGO_IMPL block), `include/debug.h` (PARSEFATAL),
  `src/afl-fuzz-bitmap.c` (aflgo_track_distance + has_new_bits hook),
  `src/afl-fuzz-init.c` (dry-run timeout auto-raise gated by AFLGO_IMPL,
  capped by AFLGO_DRYRUN_TMOUT_CAP), `src/afl-fuzz-queue.c` (q->distance
  seeding + annealing power schedule), `src/afl-fuzz-run.c` (calibration
  distance backfill), `src/afl-fuzz.c` (-c/-z/-k/-q options, unit-aware
  banner, PARSEFATAL at -z); the hunks in untouched files were verified to
  survive (`src/afl-fuzz-state.c`, `src/afl-sharedmem.c`,
  `utils/argv_fuzzing/Makefile` DEMO_CC, `utils/qbdi_mode/demo-so.c`).
- **Verified:** Lane-A patch diff vs the dbaf119 base copy; clean
  TOOLCHAIN=18 and TOOLCHAIN=23 builds on the live tree (RC=0, no new
  warnings); directed-smoke green (distance improved to 1040, deep-path gate
  PASS).
- **Status:** Fixed in the stable-tip port wave, 2026-12-19.

## 32. Backend version bump did not propagate to provenance and docs

- **Problem:** After the vendored tree moved to the AFL++ `stable` tip, the
  version/provenance strings still described the old base: no stable-tip SHA
  or "++5.04a" version string in `afl/AFLGO-VENDOR.txt`, and the docs
  (Readme.md, FEATURES-COMPARISON.md) still pinned "AFL++ v5.03c / dbaf119".
- **Root cause:** The vendor refresh changed `afl/` content, but nothing
  enforced propagating the version bump into the provenance file, the VERSION
  macro, and the doc currency rows.
- **Fix:** Updated `afl/AFLGO-VENDOR.txt` to pin
  d798677805de81b50aa8f45beb0342ae1617b9d8 (AFL++ stable tip, version string
  "++5.04a"; noted that no v5.04* tag exists and the latest published release
  tag remains v5.03c=dbaf119, 2026-09-02), set `#define VERSION "++5.04a"` in
  `afl/include/config.h`, and refreshed the Readme/FEATURES-COMPARISON/README
  currency rows to match. Added harness check 19 (vendored provenance:
  40-hex SHA + "AFL++" mention + version-like token on the first line of
  `afl/AFLGO-VENDOR.txt`, with an `AFLGO_EXPECT_VENDOR` exact-pin override) so
  future bumps cannot land without provenance.
- **Verified:** Consistency grep across the VERSION macro, the provenance
  file and every doc mention (all agree on d798677 / "++5.04a"); harness
  check 19 PASSes with the exact-pin override against the committed tree.
- **Status:** Fixed in the stable-tip port wave, 2026-12-19.

## 33. Stale cross-references in the refreshed docs

- **Problem:** The doc refresh surfaced three broken/stale references:
  `instrument/README.md` pointed at `afl/docs/env_variables.txt` (the vendored
  file is `env_variables.md`), a dangling reference to
  `afl/experimental/persistent_demo/` (no such directory exists in the vendor
  tree), and FEATURES-COMPARISON.md carried a stale KNOWN-ISSUES entry count
  ("20 entries" when the file held 30).
- **Root cause:** References were written against an assumed upstream layout
  and never re-validated after the vendored tree changed.
- **Fix:** Corrected the references to paths that exist in the vendored tree
  (`afl/docs/env_variables.md`,
  `afl/utils/persistent_mode/persistent_demo.c`), updated the entry count, and
  lane C's audit confirmed mirror-plan.md carries no backend-version strings
  and needs no edits.
- **Verified:** Each referenced path exists in the live vendor tree; greps for
  the old spellings return nothing; the count row matches the actual number of
  entries in this file.
- **Status:** Fixed in the stable-tip port wave, 2026-12-19 (lane C candidate
  DOC-1 folded in).

## 34. Polish-wave follow-ups: three minor port-wave defects left open

- **Problem:** Three small items remained after the stable-tip port wave:
  (a) clang-23 emits -Wunused-but-set-global for `__tokencap_pid` in
  `afl/utils/libtokencap/libtokencap.so.c`, because on Linux the variable
  is set but never read (it is read only via the BSD sysctl mib arrays);
  (b) the distance-file parser warned about lines starting with '#' instead
  of treating them as comments; (c) harness check 19 applied
  AFLGO_EXPECT_VENDOR to synthetic stub fixtures, so pinning an exact SHA
  failed the fixture branch.
- **Root cause:** Platform-conditional reads left the Linux path set-only;
  the parser loop lacked a comment-line case; the pin test ran on both
  fixture and live branches without mode awareness.
- **Fix:** (a) annotated `__tokencap_pid` with `__attribute__((unused))`
  plus a rationale comment - no behavior change; (b) the distance-file loop
  skips leading-'#' lines silently and counts them in the existing skipped
  counter, like blank lines; (c) check 19 tracks fixture mode with an
  `in_stub` flag, so the pin enforces on the live tree only while stubs
  keep the generic SHA+version contract.
- **Verified:** TOOLCHAIN=18 and TOOLCHAIN=23 builds RC=0 with zero compiler
  warnings on both stacks; directed-smoke RC=0; harness 23/23 PASS unpinned
  and 23/23 PASS with the exact SHA pin; selftest 47/47 (see the
  polish-wave verification paragraph below).
- **Status:** Fixed in the polish wave, 2026-12-19.

## Verification (final sign-off)

All items below were verified with real captured command output after the last
source edits:

1. `instrument/aflgo-clang.c` compiles cleanly with
   `-DAFL_PASS_LLVM_MAJOR=*** on LLVM 18 and LLVM 23: both builds returned
   RC=0 with zero compiler warnings (`/tmp/final-build18.log`,
   `/tmp/final-build23.log`; the only WARNING lines in the logs are AFL++
   runtime notes about the "Old fork server model").
2. `directed-smoke.sh` is green on both toolchains: distance mode loaded 8
   entries, 13 annotated sites, and the queue grew to 7 with a gate-passing
   input (`/tmp/final-smoke18.log`, `/tmp/final-smoke23.log`).
3. All artifacts (`aflgo-pass.so`, wrappers, runtime objects) were rebuilt
   from exactly the committed sources on both toolchains; build artifacts are
   gitignored and stay out of the commit.

Fix-wave verification (2026-12-19, branch `directed-smoke-green-20261218`,
commit 277c4ea): `TOOLCHAIN=18 ./build.sh` and `TOOLCHAIN=23 ./build.sh` both
RC=0; toolchain-switch rebuild proven via the `.toolchain-<major>.stamp`
mechanism; acceptance harness `/tmp/aflgo-fix-checks/checks.sh` 12/12 PASS
plus `--selftest` 14/14 against the integrated tree;
`examples/directed-smoke.sh` standalone RC=0 (8 distance entries loaded, 13
annotated sites, deep-path gate passed) and the companion
`/tmp/ossfuzz-hello-checks/checks.sh` re-run 7/7.

Fix-wave-2 verification (2026-12-19, branch `directed-smoke-green-20261218`,
consolidated 33-issue report `/tmp/aflgo-hunt-report/CONSOLIDATED.json`):
live-tree `TOOLCHAIN=18 ./build.sh` and `TOOLCHAIN=23 ./build.sh` both RC=0
with zero wave-introduced compiler warnings (the single LLVM-23-only warning
in the vendored, untouched `afl/utils/libtokencap/libtokencap.so.c` is a
pre-existing upstream diagnostic); ISS-002 round-trip proven incrementally on
the live tree (23 -> 18 forced full rebuild + re-witness, identical rerun
incremental, 18 -> 23 forced rebuild again); acceptance harness
`/tmp/aflgo-fix-checks/checks.sh /home/architect/aflgo` 18/18 PASS;
`examples/directed-smoke.sh` RC=0 (12 distance-annotated BBs with indexed
names, queue grew to 7 entries, gate-passing input); and
`/tmp/ossfuzz-hello-checks/checks.sh` 7/7 PASS against the live tree.

Stable-tip port wave verification (2026-12-19, branch `directed-smoke-green-20261218`,
commit 4cb07f6): live-tree `TOOLCHAIN=18 ./build.sh` and `TOOLCHAIN=23 ./build.sh`
both RC=0 with zero port-introduced compiler warnings (the single LLVM-23-only
warning at `libtokencap.so.c:98` — `__tokencap_pid` set but not used — reproduces
on the byte-identical dbaf119 base and is pre-existing upstream); toolchain
round-trip witnessed via the per-target `.toolchain` stamps (the 18 -> 23 flip
forced full recompiles; witnesses re-stamped `LLVM_MAJOR=18` then `LLVM_MAJOR=23`).
Vendored backend refreshed to the AFL++ `stable` tip
d798677805de81b50aa8f45beb0342ae1617b9d8 (version string `++5.04a`); the
provenance file, the `VERSION` macro and every doc currency row agree on that
SHA/version pair. Acceptance harness `/tmp/aflgo-fix-checks/checks.sh` 23/23
PASS (checks 19-23 are the new port-acceptance ones) plus `--selftest` 47/47
against the final tree; `examples/directed-smoke.sh` RC=0 (queue 7, gate-passing
input, 19 `[AFLGO t=` distance lines); companion `/tmp/ossfuzz-hello-checks/checks.sh`
canonical stub invocation 7/7.

Polish-wave verification (2026-12-19, branch `directed-smoke-green-20261218`):
live-tree `TOOLCHAIN=18 ./build.sh` and `TOOLCHAIN=23 ./build.sh` both RC=0
with zero compiler warnings on both stacks (the pre-existing libtokencap
diagnostic is now silenced by the pl1 annotation); `examples/directed-smoke.sh`
RC=0; acceptance harness `/tmp/aflgo-fix-checks/checks.sh /home/architect/aflgo`
23/23 PASS unpinned and 23/23 PASS with the exact SHA pin
`AFLGO_EXPECT_VENDOR=d798677805de81b50aa8f45beb0342ae1617b9d8`; selftest 47/47.
Evidence logs: /tmp/pl-certify-summary.log and /tmp/pl-cert-*.log.
