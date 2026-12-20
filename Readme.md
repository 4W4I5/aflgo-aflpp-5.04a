# AFLGo: Directed Greybox Fuzzing

[![](https://mboehme.github.io/paper/CCS17.png)](https://mboehme.github.io/paper/CCS17.pdf)
AFLGo is an extension of [American Fuzzy Lop (AFL)](https://lcamtuf.coredump.cx/afl/). Given a set of target locations (e.g., `folder/file.c:582`), AFLGo generates inputs specifically with the objective to exercise these target locations.

Unlike AFL, AFLGo spends most of its time budget on reaching specific target locations without wasting resources stressing unrelated program components. This is particularly interesting in the context of

- **patch testing** by setting changed statements as targets. When a critical component is changed, we would like to check whether this introduced any vulnerabilities. AFLGo, a directed fuzzer that can focus on those changes, has a higher chance of exposing the regression.
- **static analysis report verification** by setting statements as targets that a static analysis tool reports as potentially dangerous or vulnerability-inducing. When assessing the security of a program, static analysis tools might identify dangerous locations, such as critical system calls. AFLGo can generate inputs that actually show that this is indeed no false positive.
- **information flow detection** by setting sensitive sources and sinks as targets. To expose data leakage vulnerabilities, a directed fuzzer can be used to generate such executions efficiently.
- **crash reproduction** by setting method calls in the stack trace as targets. When in-field crashes are reported, only the stack trace and some environmental parameters are sent to the in-house development team. AFLGo could help the in-house team to swiftly reproduce these crashes.

AFLGo is based on [AFL](http://lcamtuf.coredump.cx/afl/) from Michał Zaleski <[lcamtuf@coredump.cx](mailto:lcamtuf@coredump.cx)>. Checkout the project [awesome-directed-fuzzing](https://github.com/strongcourage/awesome-directed-fuzzing) for related work on directed greybox/whitebox fuzzing.

# What changed in this fork

The backend is now the **AFL++ stable tip** — commit `d798677`, self-reported version
`++5.04a` (the 5.04a line; the latest tagged release remains v5.03c) — instead of
vanilla AFL 2.57b (frozen since 2018).
All directed-fuzzing mechanics are preserved:

- Basic-block distance instrumentation and the SHM accumulator slots
  (total distance at `MAP_SIZE`, hit count at `MAP_SIZE + 8`).
- The annealing-based power schedule (`-z exp`) and the time-to-exploitation
  parameter (`-c`).
- The call-graph and control-flow-graph distance calculators.

The instrumentation pass uses the modern LLVM Pass Manager API
(`PassInfoMixin` + `-fpass-plugin`). It requires LLVM 18 or newer
(verified with 18 and 23). Call graphs and CFGs are emitted by the pass at
compile time, so the old LTO + Gold linker + `save-temps` workflow is gone.

Layout:

| Path         | Content                                                            |
|--------------|--------------------------------------------------------------------|
| `afl/`       | Vendored AFL++ stable tip `d798677` / `++5.04a` (see `afl/AFLGO-VENDOR.txt`) + AFLGo patches  |
| `instrument/`| LLVM pass plugin, `aflgo-clang` wrapper, runtime object             |
| `distance/`  | Distance calculator and generation scripts                          |
| `examples/`  | Real-world fuzzing scripts + `directed-smoke.sh` self-test          |

Backend patches are gated behind `-DAFLGO_IMPL=1` (set in `afl/GNUmakefile`).
The upstream code paths stay intact under `#else`, which makes rebasing onto
newer AFL++ releases straightforward. Patched files (relative to `afl/`): `GNUmakefile`,
`include/config.h`, `include/afl-fuzz.h`, `src/afl-fuzz-state.c`,
`src/afl-sharedmem.c`, `src/afl-forkserver.c`, `src/afl-fuzz.c`,
`src/afl-fuzz-bitmap.c`, `src/afl-fuzz-queue.c`, `src/afl-fuzz-run.c`.

The target runtime keeps the AFL 2.57b fork-server model. AFL++ supports this
model ("Old fork server model is used by the target, this still works though"),
so no runtime protocol changes were needed.

# Getting Started

Build everything and run the self-contained pipeline test:

```bash
git clone <this-repo> aflgo && cd aflgo
export AFLGO=$PWD

sudo ./build.sh          # installs deps if needed, builds backend + instrumenter + calculator

# When you fuzz for the very first time...
sudo sh -c 'echo core > /proc/sys/kernel/core_pattern'

# End-to-end smoke test (tiny target, ~2 minutes, no network):
./examples/directed-smoke.sh
```

Then fuzz a real target:

```bash
cd examples
./libxml2-ef709ce2.sh    # or any other example script
```

# Requirements

- clang + llvm-config, LLVM 18 or newer (verified with 18.1.3 and 23.1.x)
- Boost (headers + program_options, graph, regex) for `distance.bin`
- cmake, make, python3
- No Gold linker plugin, no LTO save-temps, no LLVM source build

## Toolchain selection

`build.sh` auto-detects a matched clang/llvm-config pair (newest first). To
build against a specific LLVM major, use the `TOOLCHAIN` selector:

```bash
TOOLCHAIN=18 ./build.sh     # clang-18 + llvm-config-18
TOOLCHAIN=23 ./build.sh     # clang-23 + llvm-config-23
```

The instrumenter alone accepts the same selector, plus the explicit form:

```bash
make -C instrument clean all TOOLCHAIN=18
make -C instrument clean all LLVM_CONFIG=llvm-config-18 CC=clang-18 CXX=clang++-18
```

`aflgo-pass.so` must be built against the same LLVM major as the clang that
`aflgo-clang` invokes at compile time (PATH `clang`, or `AFL_CC` / `AFL_CXX`):
a plugin built against a different major crashes clang when it is loaded.
The Makefile refuses mismatched CC/llvm-config pairs, and `build.sh` prints
the matching `export AFL_CC=<clang> AFL_CXX=<clang++>` lines when PATH's
clang differs from the build toolchain. Measured failure modes: F1-F3 in
`llvm18-audit.md`.

# Environment Variables

- **AFLGO_INST_RATIO** -- The proportion of basic blocks instrumented with distance values (default: 100).
- **AFLGO_SELECTIVE** -- Add AFL-trampoline only to basic blocks with distance values? (default: off).
- **AFLGO_PROFILER_FILE** -- When CFG-tracing is enabled, the data will be stored here. (See `instrument/README.md`)
- **AFLGO_DEBUG** -- Set to 1 to make afl-fuzz print per-execution distance and energy-factor lines on stderr.

# How to instrument a Binary with AFLGo

Steps 4 to 8 below use [libxml2](http://xmlsoft.org/) as an example. You can
also run the [libxml2 fuzzing script](examples/libxml2-ef709ce2.sh).

Before you start, set `AFLGO` to this repository root:

```bash
export AFLGO=$PWD
```

1. Build AFLGo (see Getting Started above). This replaces the old manual
   LLVM 11 source build.

2. Download subject [libxml2](http://xmlsoft.org/):

   ```bash
   git clone https://gitlab.gnome.org/GNOME/libxml2
   export SUBJECT=$PWD/libxml2
   ```

3. Set targets (e.g., changed statements in commit `ef709ce2`). Writes `BBtargets.txt`:

   ```bash
   mkdir temp && export TMP_DIR=$PWD/temp

   wget https://raw.githubusercontent.com/jay/showlinenum/develop/showlinenum.awk
   chmod +x showlinenum.awk && mv showlinenum.awk $TMP_DIR

   pushd $SUBJECT
     git checkout ef709ce2
     git diff -U0 HEAD^ HEAD > $TMP_DIR/commit.diff
   popd
   cat $TMP_DIR/commit.diff | $TMP_DIR/showlinenum.awk show_header=0 path=1 | grep -e "\.[ch]:[0-9]*:+" -e "\.cpp:[0-9]*:+" -e "\.cc:[0-9]*:+" | cut -d+ -f1 | rev | cut -c2- | rev > $TMP_DIR/BBtargets.txt

   echo "Targets:" && cat $TMP_DIR/BBtargets.txt
   ```

   **Note**: If there are no targets, there is nothing to instrument!

4. Generate call graphs and intra-procedural CFGs (preprocessing build):

   There is no separate external preprocessing step. `aflgo-clang`
   injects the AFLGo pass (`aflgo-pass.so`) into a normal clang compile
   with `-fpass-plugin`. The pass emits the call-graph and CFG
   artifacts during that compile.

   ```bash
   export CC=$AFLGO/instrument/aflgo-clang
   export CXX=$AFLGO/instrument/aflgo-clang++

   export COPY_CFLAGS=$CFLAGS
   export COPY_CXXFLAGS=$CXXFLAGS
   export ADDITIONAL="-targets=$TMP_DIR/BBtargets.txt -outdir=$TMP_DIR"
   export CFLAGS="$CFLAGS $ADDITIONAL"
   export CXXFLAGS="$CXXFLAGS $ADDITIONAL"

   export LDFLAGS=-lpthread
   pushd $SUBJECT
     ./autogen.sh
     ./configure --disable-shared
     make clean
     make xmllint
   popd
   ```

   The pass writes `BBnames.txt`, `BBcalls.txt`, `Fnames.txt`, `Ftargets.txt`
   and `dot-files/` (per-function `cfg.*.dot` + per-module `cg-*.dot`) into
   `$TMP_DIR`. Check the extraction:

   ```bash
   $SUBJECT/xmllint --valid --recover $SUBJECT/test/dtd3
   ls $TMP_DIR/dot-files | head
   cat $TMP_DIR/Ftargets.txt
   ```

5. Generate the distance file. First clean up `BBnames.txt` and `BBcalls.txt`:

   ```bash
   cat $TMP_DIR/BBnames.txt | grep -v "^$" | rev | cut -d: -f2- | rev | sort | uniq > $TMP_DIR/BBnames2.txt && mv $TMP_DIR/BBnames2.txt $TMP_DIR/BBnames.txt
   cat $TMP_DIR/BBcalls.txt | sort | uniq > $TMP_DIR/BBcalls2.txt && mv $TMP_DIR/BBcalls2.txt $TMP_DIR/BBcalls.txt
   ```

   This plain `sort | uniq` cleanup matches what all the example scripts do;
   `distance.bin` tolerates malformed lines (see KNOWN-ISSUES.md #15), so a
   stricter regex filter is optional.

   Then compute distances (this may take a while):

   ```bash
   $AFLGO/distance/gen_distance_fast.py $TMP_DIR
   ```

   The script merges the per-module call graphs into `callgraph.dot`, runs
   `distance.bin` over the call graph and every CFG, and writes
   `$TMP_DIR/distance.cfg.txt`. Check it:

   ```bash
   head -n5 $TMP_DIR/distance.cfg.txt
   tail -n5 $TMP_DIR/distance.cfg.txt
   ```

   **Note**: If `distance.cfg.txt` is empty, see `$TMP_DIR/step*.log`.
   For reference, `gen_distance_orig.sh` targets the legacy
   external-preprocessing flow. It expects `*.0.0.*.bc` LTO save-temps
   artifacts and runs `opt -passes=dot-callgraph`, the supported LLVM 18+
   form. Use `gen_distance_fast.py` for the pass-based flow. Add `-p`
   to use `distance.py` instead of `distance.bin` (needs python networkx
   + pydot).

6. Instrument the subject with distances:

   ```bash
   export CFLAGS="$COPY_CFLAGS -distance=$TMP_DIR/distance.cfg.txt"
   export CXXFLAGS="$COPY_CXXFLAGS -distance=$TMP_DIR/distance.cfg.txt"

   pushd $SUBJECT
     make clean
     ./configure --disable-shared
     make xmllint
   popd
   ```

# How to fuzz the instrumented binary

```bash
mkdir in
cp -r $SUBJECT/test/dtd* in
cp $SUBJECT/test/dtds/* in

$AFLGO/afl/afl-fuzz -S ef709ce2 -z exp -c 45m -i in -o out -- $SUBJECT/xmllint --valid --recover @@
```

Directed-mode options (added by AFLGo, on top of AFL++ v5):

| Option        | Meaning                                                                 |
|---------------|-------------------------------------------------------------------------|
| `-z sched`    | Cooling schedule: `exp` (default), `log`, `lin`, `quad`. Upstream AFL++ uses `-z` for "skip deterministic"; here that moved to `-q`. |
| `-c <time>`   | Time-to-exploitation (default `10m`). Upstream AFL++ uses `-c` for CmpLog; here that moved to `-k`. |
| `-k <path>`   | CmpLog binary (AFL++ feature, preserved).                                |
| `-q`          | Skip the deterministic stage.                                            |

The energy factor for each queued input follows the AFLGo paper: inputs close
to a target get boosted (`factor > 1`) and far inputs get suppressed, with the
cooling schedule annealing the influence over time (tracked via
`-c`). Set `AFLGO_DEBUG=1` to see per-execution distance traces on stderr.

**Tipp**: Concurrently fuzz the most recent version as master with classical AFL++:

```bash
$AFL/afl-fuzz -M master -i in -o out $MASTER/xmllint --valid --recover @@
```

- Run more [fuzzing scripts](examples) of various real programs like *Binutils*, *jasper*, *lrzip*, *libming* and *DARPA CGC*. Those scripts don't install dependencies yet. Check the READMEs of those projects first.
- `examples/directed-smoke.sh` tests the whole pipeline on a tiny built-in target. It needs no network access.

# Technical notes: distance plumbing

The instrumentation pass adds, per instrumented basic block, accumulators in
the shared fuzzing map right after the coverage bitmap:

```
[0 .. MAP_SIZE)              coverage bitmap (AFL++ semantics unchanged)
[MAP_SIZE .. MAP_SIZE+8)     total distance of executed BBs (sum over hits)
[MAP_SIZE+8 .. MAP_SIZE+16)  hit counter
```

`afl_shm_init()` enlarges every allocation by 16 bytes, and the fork server
clears `MAP_SIZE + 16` bytes before each run. The fuzzer computes
`cur_distance = total / count` in `has_new_bits()`, stores it per queue entry,
and applies the AFLGo power schedule in `calculate_score()`.

# Known limitations

- **Toolchain match**: aflgo-clang calls `clang` from PATH (or `AFL_CC` /
  `AFL_CXX`). This compiler must have the same LLVM major version as the
  `LLVM_CONFIG` used at build time. A mismatch makes clang refuse to load
  the pass plugin with a version error, or crashes it. `build.sh` detects
  the mismatch and prints the exports that fix it; the instrumenter wrapper
  checks the stamped major at every compile and stops with the same advice.
- **Fast resume**: resumed queue entries keep neutral energy until the fuzzer
  tracks them again, because per-entry distances are not stored on disk. New
  discoveries after a resume get directed treatment immediately.
- **Call graph scope**: the call graph covers direct calls between files
  compiled with aflgo-clang. Calls through function pointers do not appear
  in it, so distance to targets behind a function pointer relies on the
  CFG-only path.
- **Distance file freshness**: `distance.cfg.txt` matches one source
  revision. Recompile the same revision only; changed line numbers shift
  the basic-block names and silently drop stale entries.
- **gen_distance_orig.sh** is a reference implementation of the legacy
  external-preprocessing flow. It expects `*.0.0.*.bc` LTO save-temps
  artifacts and runs `opt -passes=dot-callgraph`, the supported LLVM 18+
  form. Use `gen_distance_fast.py` for the pass-based flow.
- **Optional backend modes**: `build.sh` builds the AFL++ core with
  `NO_QEMU=1 NO_NYX=1 NO_UNICORN=1 NO_FRIDA=1`. These optional modes are
  skipped, because AFLGo instruments targets with its own LLVM pass. Run
  `make binary-only` in `afl/` by hand if you need them.

# Integration into OSS-Fuzz

The easiest way to use AFLGo is as patch testing tool in OSS-Fuzz. Here is our integration:

- [https://github.com/aflgo/oss-fuzz](https://github.com/aflgo/oss-fuzz)

# Contributors

![](https://camo.githubusercontent.com/27b27f5e6a98f049cde5c28f8ceb5abbddba1389d322cdfeb90866f9d77de785/68747470733a2f2f6769746875622e636f6d2f61666c676f2f61666c676f2f6772617068732f636f6e7472696275746f72732f)

AFLGo was developed by the FLIPPA / CISPA Helmstadt University group.
This AFL++ backend port modernizes the LLVM instrumentation and fuzzer
integration while preserving the original directed-fuzzing technique.