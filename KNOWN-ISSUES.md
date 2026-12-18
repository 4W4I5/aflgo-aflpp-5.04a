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
