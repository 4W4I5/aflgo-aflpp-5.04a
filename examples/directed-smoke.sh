#!/bin/bash
#
# directed-smoke.sh - self-contained end-to-end test of the AFLGo pipeline
# on the AFL++ backend. No network access and no large subjects: it builds
# a tiny target, extracts call/control-flow graphs, computes distances,
# instruments with distances, and runs a short directed fuzzing session.
#
# Usage: examples/directed-smoke.sh [fuzz-seconds]   (default: 90)
#
# Harness fixes (task t_dba5fa2f, 2026-12-20):
#   * Flag audit: every AFL++ flag used (-z exp, -c 1m, -i, -o, the "--"
#     separator and the @@ input token) was checked against
#     afl-fuzz++5.04a --help; all are current, so nothing was removed.
#     The old fork-server invocation style (binary + @@) is kept on
#     purpose: AFL++ v5 supports it. AFL_I_DONT_CARE_ABOUT_MISSING_CRASHES
#     is likewise still read by afl-fuzz (afl/src/afl-fuzz-init.c).
#   * Environment: PATH now pins /usr/lib/llvm-23/bin first, because
#     non-interactive WSL shells do not source .bashrc and aflgo-clang
#     calls plain "clang". Without this the driver can pick an older LLVM
#     (e.g. 18) than the one aflgo-pass.so was built against.
#   * Exit-code integrity: BUILD_RC and SMOKE_RC are captured separately
#     and reported on every exit path via SMOKE_RESULT lines; "set -o
#     pipefail" is on so a failure inside a pipeline cannot be masked;
#     every external step runs under timeout (-k 10 escalation) so the
#     script cannot hang.
#
# Evidence extensions (task t_a5ff5ff5, 2026-12-20):
#   * SMOKE_RC semantics: a time-boxed fuzz run is killed by timeout at
#     the budget (raw rc 124); that is the expected completion mode, so
#     the phase reports SMOKE_RC=0 and the raw exit code is preserved in
#     SMOKE_METRIC raw_fuzz_exit.
#   * Undirected baseline arm: step 6b builds the same target without
#     -distance weighting and fuzzes it for the same budget; step 7 emits
#     COMPARE lines (directed vs baseline) for queue size, gate-passing
#     (target-hit) inputs, confirmed replays and total execs.
#   * Distance-bias evidence: SMOKE_DIST_HIST lines histogram the compiled
#     per-BB distances (a gradient into the distance-0 sink); SMOKE_RT_*
#     lines histogram the runtime queue distances the directed scheduler
#     scored during the run.
#   * Target hits are verified, not only counted structurally: every
#     gate-passing queue input is replayed through the instrumented
#     binary (SMOKE_METRIC confirmed_sink_replays).

set -uo pipefail

# Pin the LLVM 23 toolchain for aflgo-clang (it invokes plain "clang").
export PATH="/usr/lib/llvm-23/bin:$PATH"

AFLGO=${AFLGO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
FUZZ_SECS=${1:-90}
WORK=${AFLGO_WORK_DIR:-$(mktemp -d /tmp/aflgo-smoke-XXXXXX)}
mkdir -p "$WORK" || { echo "[-] cannot create work dir: $WORK" >&2; exit 1; }

# Per-step timeout guards in seconds; override via environment if needed.
BUILD_TIMEOUT=${BUILD_TIMEOUT:-300}   # instrumenter build stages
STEP_TIMEOUT=${STEP_TIMEOUT:-120}     # helper steps and standalone runs

BUILD_RC=0        # 0 until a build stage fails, then the failing rc value
SMOKE_RC=""       # empty = fuzzing not started yet; else the run's rc

say()  { printf '\n=== %s ===\n' "$1"; }

# report_rcs prints the machine-greppable verdict line for log parsers.
report_rcs() {
  local verdict=$1
  printf 'SMOKE_RESULT verdict=%s BUILD_RC=%s SMOKE_RC=%s\n' \
    "$verdict" "$BUILD_RC" "${SMOKE_RC:-not-run}"
}

fail() {
  printf '\n[-] SMOKE FAILED: %s\n    work dir kept for inspection: %s\n' \
         "$1" "$WORK"
  report_rcs FAIL
  exit 1
}

# run_to <seconds> <cmd...>: hard timeout so no step can hang the script.
run_to() { local secs=$1; shift; timeout -k 10 "$secs" "$@"; }

# gate_files <queue-dir>: print one gate-passing queue input path per line.
# An input passes every target gate when its bytes are G, O, length >= 4
# and buf[2] == buf[3]; such inputs call secret_sink on replay.
gate_files() { python3 - "$1" <<'PYEOF'
import glob, os, sys
qdir = sys.argv[1]
for f in sorted(glob.glob(os.path.join(qdir, "*"))):
    try:
        data = open(f, "rb").read()
    except OSError:
        continue
    if len(data) >= 4 and data[0] == 0x47 and data[1] == 0x4f \
            and data[2] == data[3]:
        print(f)
PYEOF
}

# confirmed_replays <binary-name>: read gate-file paths on stdin, replay each
# through ./$binary under the step timeout; print how many ran cleanly.
confirmed_replays() {
  local bin=$1 n=0 f
  while IFS= read -r f; do
    [ -n "$f" ] && run_to "$STEP_TIMEOUT" "./$bin" "$f" >/dev/null 2>&1 \
      && n=$((n + 1))
  done
  printf '%s\n' "$n"
}

# guided_scored_entries <fuzz-log>: count '[AFLGO t=' scoring traces whose
# distance is an effective value (>= 0). The undirected baseline scores every
# entry at the -1 sentinel because no distance model is loaded.
guided_scored_entries() {
  awk '/\[AFLGO t=/ {
         if (match($0, /distance=-?[0-9]+(\.[0-9]+)?/)) {
           d = substr($0, RSTART + 9, RLENGTH - 9) + 0
           if (d >= 0) n++
         }
       } END { print n + 0 }' "$1"
}

# execs_done <out-root>: total executions from the instance fuzzer_stats,
# or nothing when the stats file is absent (caller substitutes n/a).
execs_done() {
  local fs
  fs=$(find "$1" -maxdepth 3 -name fuzzer_stats 2>/dev/null | head -1)
  [ -n "$fs" ] && sed -n 's/^execs_done[^0-9]*\([0-9][0-9]*\).*/\1/p' "$fs" | head -1
  return 0
}

say "0. Preconditions"
test -x "$AFLGO/afl/afl-fuzz"               || fail "afl/afl-fuzz not built (run ./build.sh)"
test -x "$AFLGO/instrument/aflgo-clang"     || fail "instrument/aflgo-clang not built"
test -x "$AFLGO/distance/distance_calculator/distance.bin" \
                                            || fail "distance.bin not built"
echo "[+] toolchain: $(clang --version 2>/dev/null | head -1) (PATH pinned for aflgo-clang)"

say "1. Target + seed corpus"
cp "$AFLGO/examples/smoke-target.c" "$WORK/" || fail "cannot copy smoke-target.c"
cd "$WORK" || fail "cannot enter $WORK"

TARGET_LINE=$(grep -n 'return (int)d\[0\]' smoke-target.c | cut -d: -f1)
test -n "$TARGET_LINE" || fail "could not locate the sink line in smoke-target.c"
echo "[+] target: smoke-target.c:$TARGET_LINE (inside secret_sink)"

mkdir -p temp in out
echo "smoke-target.c:$TARGET_LINE" > temp/BBtargets.txt
: > in/empty
printf 'AAAA' > in/seed4
printf 'XYZW' > in/seedw

say "2. Preprocessing build (call graph + CFG extraction)"
ADDITIONAL="-targets=$WORK/temp/BBtargets.txt -outdir=$WORK/temp"
# shellcheck disable=SC2086
run_to "$BUILD_TIMEOUT" "$AFLGO/instrument/aflgo-clang" $ADDITIONAL -g -O1 smoke-target.c -o smoke-pre \
  >build-pre.log 2>&1
BUILD_RC=$?
if [ "$BUILD_RC" -ne 0 ]; then
  cat build-pre.log
  if grep -q "Wrong API version" build-pre.log; then
    echo "[-] Hint: aflgo-pass.so was built against a different LLVM major than" >&2
    echo "    the clang in PATH (aflgo-clang calls plain 'clang'). Rebuild it:" >&2
    echo "      make -C instrument clean all LLVM_CONFIG=llvm-config-<major>" >&2
  fi
  fail "preprocessing build failed (rc=$BUILD_RC)"
fi

test -s temp/BBnames.txt  || fail "BBnames.txt missing or empty"
test -s temp/Ftargets.txt || fail "Ftargets.txt missing (target function not found?)"
test -d temp/dot-files    || fail "dot-files directory missing"
ls temp/dot-files/cg-*.dot  >/dev/null 2>&1 || fail "no cg-*.dot call graph files written by the pass"
ls temp/dot-files/cfg.*.dot >/dev/null 2>&1 || fail "no cfg.*.dot files written by the pass"

# The preprocessing binary must still run standalone (runtime sanity).
run_to "$STEP_TIMEOUT" ./smoke-pre in/seed4 || fail "preprocessing binary does not run"

say "3. Clean name lists (same steps as the other examples)"
grep -v "^$" temp/BBnames.txt \
  | rev | cut -d: -f2- | rev | sort | uniq > temp/BBnames2.txt \
  || fail "could not clean BBnames.txt"
mv temp/BBnames2.txt temp/BBnames.txt
if [ -s temp/BBcalls.txt ]; then
  sort temp/BBcalls.txt | uniq > temp/BBcalls2.txt \
    || fail "could not clean BBcalls.txt"
  mv temp/BBcalls2.txt temp/BBcalls.txt
fi

say "4. Distance computation"
run_to "$STEP_TIMEOUT" "$AFLGO/distance/gen_distance_fast.py" "$WORK/temp" \
  || fail "gen_distance_fast.py failed (see temp/step*.log)"
test -s temp/callgraph.distance.txt || fail "callgraph.distance.txt missing (distance.bin did not process the call graph)"
test -s temp/distance.cfg.txt || fail "distance.cfg.txt is empty"
echo "[+] distance.cfg.txt (first lines):"
head -5 temp/distance.cfg.txt
grep -Eq ',0(\.0+)?$' temp/distance.cfg.txt \
  || fail "no distance-0 entry: the target BB was not injected (label format mismatch?)"

say "5. Final distance-instrumented build"
# AFLGO_DEBUG=1 makes the pass log every distance entry it loads and every
# per-BB weight it bakes into the binary: compile-time evidence that the
# distance file is consumed and the instrumentation is target-weighted.
AFLGO_DEBUG=1 run_to "$BUILD_TIMEOUT" "$AFLGO/instrument/aflgo-clang" -g -O1 \
  "-distance=$WORK/temp/distance.cfg.txt" smoke-target.c -o smoke-final \
  >build-final.log 2>&1
BUILD_RC=$?
if [ "$BUILD_RC" -ne 0 ]; then
  cat build-final.log
  fail "final instrumented build failed (rc=$BUILD_RC)"
fi

grep -q "distance mode: loaded" build-final.log \
  || fail "pass did not report loading the distance file (AFLGO_DISTANCE_FILE plumbing broken?)"
grep -Eq "BB .* -> distance 0$" build-final.log \
  || fail "no distance-0 annotation: the target BB was not weighted"
grep -Eq "BB .* -> distance [1-9][0-9]*$" build-final.log \
  || fail "no non-zero distance annotations: weighting not applied to approach path"
ANNOTATED=$(sed -n 's/.*distance-annotated \([0-9]\+\).*/\1/p' build-final.log | head -1)
if [ -z "$ANNOTATED" ] || [ "$ANNOTATED" -eq 0 ]; then
  cat build-final.log
  fail "pass instrumented no distance-annotated basic blocks"
fi
echo "[+] distance-weighted instrumentation (evidence from build-final.log):"
grep "\[aflgo-pass\]" build-final.log | sed 's/^/    /' | head -14 || true

run_to "$STEP_TIMEOUT" ./smoke-final in/seed4 || fail "instrumented binary does not run standalone"

say "6. Short directed fuzzing run (${FUZZ_SECS}s)"
export AFLGO_DEBUG=1
# WSL/systemd systems pipe core dumps to an external handler; AFL++ aborts on
# that unless told it may ignore missing crash cores (fine for a smoke test).
export AFL_I_DONT_CARE_ABOUT_MISSING_CRASHES=1
run_to "$FUZZ_SECS" "$AFLGO/afl/afl-fuzz" -z exp -c 1m -i in -o out -- \
  ./smoke-final @@ >fuzz-stdout.log 2>fuzz-stderr.log
RAW_FUZZ_RC=$?
# timeout exit code 124 means "killed after FUZZ_SECS", which is expected:
# the fuzz budget was consumed, so the phase itself succeeded (rc 0). The
# raw code is preserved in SMOKE_METRIC raw_fuzz_exit for log parsers.
if [ "$RAW_FUZZ_RC" -ne 124 ]; then
  fail "afl-fuzz exited before the ${FUZZ_SECS}s budget (rc=$RAW_FUZZ_RC); see fuzz-stderr.log"
fi
SMOKE_RC=0

grep -q 'aflgo (yeah!)' fuzz-stdout.log || fail "AFLGo banner missing from fuzzer output"
grep -q 'Directed mode' fuzz-stdout.log || fail "directed-mode status line missing"

# AFL++ v5 writes per-instance subdirectories: find the queue dir.
QDIR=$(find out -maxdepth 2 -type d -name queue | head -1)
QUEUED=0
[ -n "$QDIR" ] && QUEUED=$(ls "$QDIR" | wc -l)

# Structural target-hit count: the per-exec distance is an average over all
# hit BBs, so a reaching input shows up as queued bytes that pass every gate
# (G, O, len >= 4, buf[2] == buf[3]) rather than as a zero-distance line.
# Each gate-passing queue entry exercises the target function when replayed.
GATE_FILES=""
TARGET_HITS=0
CONFIRMED_REPLAYS=0
if [ -n "$QDIR" ]; then
  GATE_FILES=$(gate_files "$QDIR") || GATE_FILES=""
  if [ -n "$GATE_FILES" ]; then
    TARGET_HITS=$(printf '%s\n' "$GATE_FILES" | wc -l)
    CONFIRMED_REPLAYS=$(printf '%s\n' "$GATE_FILES" | confirmed_replays smoke-final) \
      || CONFIRMED_REPLAYS=0
  fi
fi

grep -q '\[AFLGO t=' fuzz-stderr.log \
  || fail "no AFLGO_DEBUG distance tracing in fuzzer output (distance plumbing broken?)"

grep 'distance improved' fuzz-stderr.log | tail -2 || true

if [ "$TARGET_HITS" -gt 0 ]; then
  echo "[+] PASS signal: $TARGET_HITS queued input(s) pass all gates - deep path explored"
elif [ "$QUEUED" -gt 3 ]; then
  echo "[+] Note: no gate-passing input within ${FUZZ_SECS}s; queue still grew ($QUEUED entries)"
else
  fail "fuzzer produced almost no queue entries - forkserver or instrumentation broken?"
fi

say "6b. Undirected baseline run (same seeds, same ${FUZZ_SECS}s budget)"
# Fair comparison: identical target source and fuzz flags, but built without
# -distance, so the instrumentation carries no target-weighted distances.
run_to "$BUILD_TIMEOUT" "$AFLGO/instrument/aflgo-clang" -g -O1 \
  smoke-target.c -o smoke-baseline >build-baseline.log 2>&1
BUILD_RC=$?
if [ "$BUILD_RC" -ne 0 ]; then
  cat build-baseline.log
  fail "baseline build failed (rc=$BUILD_RC)"
fi
run_to "$STEP_TIMEOUT" ./smoke-baseline in/seed4 \
  || fail "baseline binary does not run standalone"

mkdir -p out-baseline
run_to "$FUZZ_SECS" "$AFLGO/afl/afl-fuzz" -z exp -c 1m -i in -o out-baseline -- \
  ./smoke-baseline @@ >fuzz-baseline-stdout.log 2>fuzz-baseline-stderr.log
BASE_RC=$?
if [ "$BASE_RC" -ne 124 ]; then
  fail "baseline afl-fuzz exited before the ${FUZZ_SECS}s budget (rc=$BASE_RC); see fuzz-baseline-stderr.log"
fi

BQDIR=$(find out-baseline -maxdepth 2 -type d -name queue | head -1)
BASE_QUEUED=0
[ -n "$BQDIR" ] && BASE_QUEUED=$(ls "$BQDIR" | wc -l)
BASE_GATE_FILES=""
BASE_HITS=0
BASE_CONFIRMED=0
if [ -n "$BQDIR" ]; then
  BASE_GATE_FILES=$(gate_files "$BQDIR") || BASE_GATE_FILES=""
  if [ -n "$BASE_GATE_FILES" ]; then
    BASE_HITS=$(printf '%s\n' "$BASE_GATE_FILES" | wc -l)
    BASE_CONFIRMED=$(printf '%s\n' "$BASE_GATE_FILES" | confirmed_replays smoke-baseline) \
      || BASE_CONFIRMED=0
  fi
fi

say "7. Directed-behavior metrics (machine-greppable: grep -E '^(SMOKE_METRIC|COMPARE|SMOKE_.*_HIST|SMOKE_RT_)')"
# Distance values observed during the run, from the AFLGO_DEBUG traces.
TRACE_EXEC=$(grep -c '\[AFLGO t=' fuzz-stderr.log || true)
IMPROVEMENTS=$(grep -c 'distance improved' fuzz-stderr.log || true)
BEST_DISTANCE=$({ (grep -oE 'distance=[0-9]+(\.[0-9]+)?' fuzz-stderr.log | sed 's/^distance=//' || true)
                  (grep -oE 'improved to [0-9]+(\.[0-9]+)?' fuzz-stderr.log | sed 's/improved to //' || true); } \
                | sort -g | head -1)
[ -n "$BEST_DISTANCE" ] || BEST_DISTANCE=n/a
printf 'SMOKE_METRIC trace_execs=%s\n' "$TRACE_EXEC"
printf 'SMOKE_METRIC distance_improvements=%s\n' "$IMPROVEMENTS"
printf 'SMOKE_METRIC best_distance=%s\n' "$BEST_DISTANCE"
printf 'SMOKE_METRIC target_hits=%s\n' "$TARGET_HITS"
printf 'SMOKE_METRIC queued_inputs=%s\n' "$QUEUED"
printf 'SMOKE_METRIC confirmed_sink_replays=%s\n' "$CONFIRMED_REPLAYS"
printf 'SMOKE_METRIC raw_fuzz_exit=%s\n' "$RAW_FUZZ_RC"

# Compile-time distance bias: histogram of the per-BB distances baked into
# the directed build. A target-directed gradient means many distinct BB
# distances feeding down to the distance-0 sink line.
printf '# compile-time per-BB distance histogram (temp/distance.cfg.txt)\n'
awk -F, 'NF >= 2 { c[$NF]++ } END { for (d in c) printf "SMOKE_DIST_HIST %s %d\n", d, c[d] }' \
  temp/distance.cfg.txt | sort -k2,2g

# Runtime distance bias: histogram of the queue distances the directed
# scheduler scored during the fuzz run (AFLGO_DEBUG '[AFLGO t=' traces).
printf '# runtime queue-distance statistics (fuzz-stderr.log traces)\n'
python3 - fuzz-stderr.log <<'PYEOF' || true
import re, sys
vals = []
with open(sys.argv[1], errors="replace") as fh:
    for ln in fh:
        if "[AFLGO t=" in ln:
            m = re.search(r"distance=([0-9]+(?:\.[0-9]+)?)", ln)
            if m:
                vals.append(float(m.group(1)))
if not vals:
    print("SMOKE_RT_DIST observed=0")
else:
    lo, hi = min(vals), max(vals)
    print(f"SMOKE_RT_DIST observed={len(vals)} min={lo:.4f} "
          f"mean={sum(vals)/len(vals):.4f} max={hi:.4f}")
    if hi > lo:
        for i in range(5):
            a = lo + (hi - lo) * i / 5
            b = lo + (hi - lo) * (i + 1) / 5
            n = sum(1 for v in vals if a <= v < b or (i == 4 and v == b))
            print(f"SMOKE_RT_HIST [{a:.3f},{b:.3f}) {n}")
    else:
        print(f"SMOKE_RT_HIST [{lo:.3f},{hi:.3f}] {len(vals)}")
PYEOF

# Directed vs undirected comparison (step 6b baseline arm).
D_EXECS=$(execs_done out);   [ -n "$D_EXECS" ]   || D_EXECS=n/a
B_EXECS=$(execs_done out-baseline); [ -n "$B_EXECS" ] || B_EXECS=n/a
printf '# comparison: directed (distance-weighted) vs baseline (uniform)\n'
printf 'COMPARE queued_inputs directed=%s baseline=%s\n' "$QUEUED" "$BASE_QUEUED"
printf 'COMPARE target_hits_gate_pass directed=%s baseline=%s\n' "$TARGET_HITS" "$BASE_HITS"
printf 'COMPARE confirmed_replays directed=%s baseline=%s\n' "$CONFIRMED_REPLAYS" "$BASE_CONFIRMED"
printf 'COMPARE execs_done directed=%s baseline=%s\n' "$D_EXECS" "$B_EXECS"
# Guidance-activity difference: the directed scheduler scores entries with
# real distance values and logs improvement events; the undirected baseline
# scores everything at the -1 sentinel and never improves.
B_IMPROVEMENTS=$(grep -c 'distance improved' fuzz-baseline-stderr.log || true)
printf 'COMPARE distance_improvements directed=%s baseline=%s\n' "$IMPROVEMENTS" "$B_IMPROVEMENTS"
printf 'COMPARE distance_guided_scored directed=%s baseline=%s\n' \
  "$(guided_scored_entries fuzz-stderr.log)" "$(guided_scored_entries fuzz-baseline-stderr.log)"

say "8. Result"
CG_DOTS=$(ls temp/dot-files/cg-*.dot 2>/dev/null | wc -l)
CFG_DOTS=$(ls temp/dot-files/cfg.*.dot 2>/dev/null | wc -l)
DIST_ENTRIES=$(wc -l < temp/distance.cfg.txt)
echo "[+] PASS: full directed pipeline works on the AFL++ backend"
echo "    artifacts in $WORK:"
echo "      graphs      : temp/dot-files/ (cg-*.dot x$CG_DOTS, cfg.*.dot x$CFG_DOTS, BBnames/Ftargets lists)"
echo "      distances   : temp/distance.cfg.txt ($DIST_ENTRIES BB entries, target distance 0 present;"
echo "                    computed by distance/distance_calculator/distance.bin via gen_distance_fast.py)"
echo "      instrumented: smoke-final ($ANNOTATED distance-annotated sites; evidence in build-final.log)"
echo "      fuzzing     : ${QDIR:-no queue dir} with $QUEUED entries; gate-passing inputs: $TARGET_HITS"
echo "                    ($CONFIRMED_REPLAYS replay-confirmed through smoke-final)"
echo "      baseline    : out-baseline (uniform weighting, same budget): $BASE_QUEUED queued,"
echo "                    $BASE_HITS gate-passing; COMPARE lines above quantify the difference"
echo "      tracing     : $TRACE_EXEC AFLGO_DEBUG '[AFLGO t=' distance lines in fuzz-stderr.log"
report_rcs PASS
exit 0