# AFLGo example scripts

Each script is a self-contained recipe for one directed-fuzzing target: clone
the upstream project at a pinned commit, extract basic-block targets into
`BBtargets.txt`, build with the instrumented wrappers, compute distances with
`distance/gen_distance_fast.py`, then run `afl/afl-fuzz`.

## Common conventions (all scripts)

- `AFLGO` must point at this repository root; the scripts reference
  `$AFLGO/instrument/...`, `$AFLGO/distance/...` and `$AFLGO/afl/afl-fuzz`.
- Compilation goes through `$AFLGO/instrument/aflgo-clang` / `aflgo-clang++`,
  which call plain `clang`/`clang++` from PATH. In non-interactive shells that
  may be a different LLVM major than the one `instrument/aflgo-pass.so` was
  built against (a cross-major plugin crashes clang at load time). Export a
  matched pair first, e.g.:

      export AFL_CC=clang-23 AFL_CXX=clang++-23

- Distance files are generated from the preprocessing build's
  `BBnames.txt`/`BBcalls.txt` and passed back to the target build via
  `-distance=$TMP_DIR/distance.cfg.txt`.
- The vendored backend is the AFL++ `stable` tip — commit `d798677`, version
  string `++5.04a` (the 5.04a line; latest tagged release remains v5.03c,
  published 2026-09-02); provenance in `afl/AFLGO-VENDOR.txt`.
- The remaining examples (giflib, jasper, libming, libxml2, lrzip, mjs,
  objdump, cxxfilt) follow the same conventions against their own upstreams.

## cb-multios examples: Palindrome.sh, LMS.sh, KTY_Pretty_Printer.sh

These clone trailofbits/cb-multios and drive its own `build.sh`, which makes
two environment assumptions worth knowing (see KNOWN-ISSUES.md #16b):

1. **Python gate.** cb-multios requires a `python` binary (not necessarily
   python3) that can `import xlsxwriter` and `import Crypto`
   (pycrypto/pycryptodome); otherwise it aborts with "Please install required
   python packages". Escape hatch: set the documented variable
   `NO_PYTHON_I_KNOW_WHAT_I_AM_DOING_I_SWEAR` to skip the check entirely --
   it is inherited by cb-multios' build.sh, e.g.:

       NO_PYTHON_I_KNOW_WHAT_I_AM_DOING_I_SWEAR=1 ./Palindrome.sh

2. **Ninja under WSL interop.** cb-multios prefers `ninja` as the CMake
   generator when one is on PATH. A Windows ninja picked up from
   `/mnt/c/...` often has CRLF shebangs (`bash\r`) and fails; sanitize PATH
   (exclude `/mnt/c` entries) so CMake falls back to Make.

## Built-in self-test

`examples/directed-smoke.sh [fuzz-seconds]` (default 90) runs the whole
pipeline -- preprocessing build, distance computation, instrumented rebuild
and a short directed fuzz run -- on the tiny built-in target
(`smoke-target.c`) with assertions at each stage. No network access and no
subject clone required; run it after `./build.sh` to verify the toolchain
end-to-end.

## Automated sweep: scripts/run_examples.sh

`scripts/run_examples.sh` reads `build/example_inventory.json` and runs every
listed example sequentially, each in its own isolated directory under
`build/example_runs/<name>/`. For each run it records the exit status,
wall-clock runtime, verbatim combined output (`output.log`) and produced
`.dot` artifacts, then merges the evidence by name into
`build/example_results.json`.

Useful options:

- `AFLGO_EXAMPLE=Palindrome scripts/run_examples.sh` -- run one example only;
  its entry replaces the previous one in the results file.
- `AFLGO_TIMEOUT_SECONDS=N scripts/run_examples.sh` -- cap each example's
  wall-clock time (a killed run is recorded as fail, exit 124).
- `scripts/run_examples.sh --list` -- print the parsed example names only.

Extra arguments pass through to the example scripts (for example the
fuzz-seconds value of `directed-smoke`). The harness exports `AFLGO` (repo
root), `AFLGO_WORK_DIR` (`<run>/work`) and `AFL_CC`/`AFL_CXX` matching the
LLVM major stamped in `instrument/aflgo-pass.so.toolchain`.
