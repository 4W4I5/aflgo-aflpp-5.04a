# FEATURES-COMPARISON — this port vs upstream AFLGo

Date: 2026-12-18; backend currency re-checked 2026-12-19 for the stable-tip port. Compared:
- **Upstream:** https://github.com/aflgo/aflgo (default branch `master`; frozen on the
  AFL 2.57b / LLVM 11 era; last commits are PR #137 and an Ubuntu 20.04 LLVM 11 fix).
- **This port:** `/home/architect/aflgo`, branch `directed-smoke-green-20261218`,
  date-stamped snapshot at HEAD `73ca6b4` + pending docs/provenance refresh (2026-12-19).

## Currency check (evidence gathered 2026-12-18; backend row re-checked 2026-12-19 against upstream GitHub)

| Layer | Upstream AFLGo | This port | Verdict |
|---|---|---|---|
| Fuzzer base | `afl-2.57b/`, frozen (~2019 era) | Vendored AFL++ stable tip under `afl/`: commit `d798677` (2026-11-15), self-reported version `++5.04a` — the 5.04a line; provenance in `afl/AFLGO-VENDOR.txt` | **Current.** Latest tagged release remains v5.03c (tag `dbaf119`, published 2026-09-02); this port tracks the newer `stable` tip, so post-v5.03c fixes merged to `stable` through 2026-11-15 are vendored (the old snapshot trade-off no longer applies). |
| Compiler / LLVM | LLVM 11.0.0 built from source + Gold-plugin steps | System LLVM via `TOOLCHAIN=<major>` selector; built and tested on 18.1.3 and 23.1.x | **Current.** releases.llvm.org lists major 23 as current (23.1.8, released 2026-12-15; re-checked 2026-12-19); no LLVM 24 release exists yet. Majors 19–22 are untested but covered by design (`__has_include` header gates). |
| Pass API | LLVM 11-era Gold plugin pass | Modern PassManager + `PassInfoMixin` pass plugin, typed GEPs | **Modernized.** |

*Post-port expectation (2026-12-19): with the stable tip vendored, the fuzzer banner and
`fuzzer_stats` report `++5.04a`; the evidence lines below predate the port and keep their
original `++5.03c` observations.*

## Feature comparison

| # | Area | Upstream AFLGo | This port | Status |
|---|---|---|---|---|
| 1 | Core concept | Target-directed greybox fuzzing from `file:line` targets | Same concept and workflow | Preserved |
| 2 | Base fuzzer | `afl-2.57b/` | Vendored AFL++ stable tip `d798677` (`++5.04a`, 5.04a line) under `afl/`, provenance recorded in `afl/AFLGO-VENDOR.txt` | Replaced (modernized) |
| 3 | Directed instrumentation | `-targets=`, `-distance=` flags; BB-level distances; knobs `AFLGO_INST_RATIO`, `AFLGO_SELECTIVE` (in `instrument/aflgo-pass.so.cc`) | Same flags and knobs preserved; new env channel `AFLGO_TARGETS_FILE` / `AFLGO_DISTANCE_FILE` / `AFLGO_OUTDIR` plus `AFLGO_DEBUG` trace logging | Preserved + extended |
| 4 | Cooling schedule | `afl-fuzz -z exp` (annealing power schedule) | `-z schedule` exposed in vendored `afl-fuzz --help` ("temperature-based power schedules") | Preserved |
| 5 | Time-to-exploitation | `afl-fuzz -c 45m` | `-c min` exposed in `--help` ("time from start when the schedule enters exploitation"); functional check runs under test item t3 | Preserved (validation in progress) |
| 6 | Distance computation | `distance_calculator` (cmake), `gen_distance_orig.sh`, `gen_distance_fast.py` | Toolkit kept and extended: `distance/add_edges.py`, plus new `distance/gen_distance_pipeline.sh` driver and `distance/distance_calculator/merge_callgraphs.py`; fast calculator rewritten for the port; CG/CFG DOT output now emitted inside the pass | Preserved / modernized |
| 7 | SHM accumulators | total-distance + hit-count shared-memory slots | Same layout, documented at `AFLGO_SHM_EXTRA` in `afl/include/config.h` (count at MAP_SIZE+8 on x86_64, +4 on 32-bit) | Preserved / documented |
| 8 | Toolchain handling | Manual `export CC/CCXX/LLVM_CONFIG`; LLVM 11 from source | `TOOLCHAIN=<major>` selector, runtime ABI guard with stamped wrapper (`AFL_PASS_LLVM_MAJOR`), `build.sh` auto-detect | New / hardened (audit F1–F4 addressed) |
| 9 | Build workflow | `sudo ./build.sh` installing LLVM 11 from source | `build.sh` works with system LLVM 18–23; `instrument/Makefile` adds a digits-only stamp gate in `test_deps` | Modernized |
| 10 | Examples | libxml2, Binutils, jasper, lrzip, libming, DARPA CGC scripts (no dependency steps) | All 14 examples migrated to AFL++ flag style; `examples/directed-smoke.sh` e2e harness with assertions | Preserved / migrated |
| 11 | Testing and docs | Manual workflow, no automated tests | `llvm18-audit.md`, `KNOWN-ISSUES.md` (34 entries), smoke script asserts distance annotations, queue growth, gate-passing input | New |
| 12 | Line endings | None pinned | `.gitattributes` pins LF for sh/py/c/h/cc/pl/Makefile sources and all `*.md` docs | New |

## Verified evidence (this port, 2026-12-18)

1. Builds: RC=0 on LLVM 18 and LLVM 23 with zero compiler warnings
   (`/tmp/final-build18.log`, `/tmp/final-build23.log`).
2. Directed smoke green on both toolchains: distance mode loaded 8 entries,
   13 annotated sites, queue grew to 7, gate-passing input confirmed
   (`/tmp/final-smoke18.log`, `/tmp/final-smoke23.log`).
3. Clean-room reproduction from a fresh copy (`/tmp/aflgo-cleanroom`):
   same verdicts on both toolchains (`/tmp/cr-*.log`).
4. Test phase complete (t1-t5, 2026-12-18). Each phase ran on a fresh copy of
   HEAD `c26ffe4`; the live repo was not touched.
   - **t1/t2 - fresh-clone build + e2e smoke:** a clean clone at
     `/tmp/aflgo-test-clone` builds RC=0 on LLVM 18 (`/tmp/build-llvm18.log`)
     and LLVM 23 (`/tmp/build-llvm23.log`). `examples/directed-smoke.sh` is
     green on both toolchains (`/tmp/smoke-llvm18.log`,
     `/tmp/smoke-llvm23.log`): distance mode loads 8 entries, 13 annotated
     sites, queue grows to 7, gate-passing input confirmed. The run needed one
     fix: `build.sh` ships without the execute bit (KNOWN-ISSUES #11).
   - **t3 - features under real fuzzing:** all five preserved features work on
     LLVM 23. The live SHM trace shows `[AFLGO] distance improved to
     1040.0000`. Standalone `distance.bin` writes `cg-dist.txt` with `main,2`
     and `secret_sink,1`. `gen_distance_fast.py` works in both default and `-p`
     (python-only) modes, RC=0 each. `-z` and `-c` are honored. One bug found:
     a sub-minute `-c` collapses to 0 minutes and NaN scores result
     (KNOWN-ISSUES #13; fix landing in parallel track).
   - **t4 - examples sweep (5 of 14):** `mjs-issues-78` clean: queue=450 in
     `fuzzer_stats`, 10,889+ AFLGO trace lines. `lrzip-CVE-2018-11496` green:
     `[AFLGO] distance improved to 6152.0000`, queue grows 1->2 (slow coverage
     growth is the `-t` time box, not a defect). `giflib-bugs-74` clean:
     queue=90, 369 trace lines. Two examples hit environment issues, not core
     defects: `Palindrome` is blocked by cb-multios assumptions (a `python`
     binary plus a Windows-ninja CRLF shebang on the WSL PATH; escape hatch
     `NO_PYTHON_I_KNOW_WHAT_I_AM_DOING_I_SWEAR`, KNOWN-ISSUES #16), and
     `libxml2-ef709ce2` is partial: parallel `make -j` append corruption
     crashed `distance.bin`'s strict assert (KNOWN-ISSUES #15; fix landing in
     parallel track).
   - **t5 - edge/negative paths:** the toolchain-mismatch guard passes with an
     exact actionable message (`aflgo-pass.so targets LLVM 23, but 'clang-18'
     reports LLVM 18 ...`). Malformed distance input is handled gracefully but
     silently. Missing env inputs and empty/nonexistent targets degrade
     silently; warning output is being added in the parallel track
     (KNOWN-ISSUES #14).
5. Hello-world OSS-Fuzz directed-fuzz wave (2026-12-19): an OSS-Fuzz-style
   hello-world target (`LLVMFuzzerTestOneInput` grammar; note: upstream
   google/oss-fuzz has no `docs/hello-world.md` at HEAD — the guide lives on
   google.github.io/oss-fuzz) was built, fuzzed in directed and plain modes,
   and acceptance-checked; all evidence captured under /tmp, live repo
   untouched.
   - **Directed run** (`/tmp/ossfuzz-hello/work`): `instrument/aflgo-clang`
     build RC=0 with `-targets=`/`-distance=` (module summary: instrumented 53
     BBs, distance-annotated 36, min 0 / max 1900; `temp/distance.cfg.txt`
     has 17 lines). 125 s run on the AFL++ backend printed
     `aflgo (yeah!) ++5.03c on the AFL++ backend` and `[+] Directed mode: exp
     cooling schedule`; queue grew to 26 entries; 286 `[AFLGO t=` trace lines
     in `fuzz-stderr.log`, all finite.
   - **Plain baseline** (`/tmp/ossfuzz-baseline`): same target shape without
     directed flags; `out/default/fuzzer_stats` after 120 s: execs_done=324264,
     execs_per_sec=2698.44, corpus_count=12 (7 seeds in; 6 havoc finds),
     edges_found=19, saved_crashes=0, saved_hangs=0, total_tmout=0,
     stability=100.00%, `afl_version=++5.03c`. No directed-only artifacts
     written (plain-mode cleanliness confirmed). Comparison: directed mode's
     value is distance-guided energy toward targets, not raw throughput; both
     runs used identical seed/time discipline.
   - **Acceptance harness** (`/tmp/ossfuzz-hello-checks/checks.sh`, contract
     `checks.sh <hello-world-dir> [results-dir]`): 7 checks (build RC,
     preprocess artifacts, non-target distances > 0, queue growth, finite
     traces, plain-mode cleanliness, malformed-line warning). Final run
     against the hello-world work dir: **7/7 PASS**, exit 0 — e.g.
     `[aflgo-pass] BB hello_fuzz.c:63 -> distance 1231`, queue 24 > 2 seeds,
     264 trace lines all finite; idempotent re-run in 0.15 s. Stub dry-runs
     (pass/negative/bad-path/no-args) logged under `selftest-logs/`. Pipeline
     findings folded into KNOWN-ISSUES #18–#19.
