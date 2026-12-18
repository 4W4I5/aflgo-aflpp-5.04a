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
- **Status:** Fixed; documented in `mirror-plan.md`.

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
- **Status:** Fixed — landed in 277c4ea (`instrument/Makefile` stamp plus
  `clean` rule); supervisor-verified live on 2026-12-19.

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
