#!/bin/bash
#
# directed-smoke.sh - self-contained end-to-end test of the AFLGo pipeline
# on the AFL++ backend. No network access and no large subjects: it builds
# a tiny target, extracts call/control-flow graphs, computes distances,
# instruments with distances, and runs a short directed fuzzing session.
#
# Usage: examples/directed-smoke.sh [fuzz-seconds]   (default: 90)
#
set -u

AFLGO=${AFLGO:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
FUZZ_SECS=${1:-90}
WORK=${AFLGO_WORK_DIR:-$(mktemp -d /tmp/aflgo-smoke-XXXXXX)}

say()  { printf '\n=== %s ===\n' "$1"; }
fail() { printf '\n[-] SMOKE FAILED: %s\n    work dir kept for inspection: %s\n' \
         "$1" "$WORK"; exit 1; }

say "0. Preconditions"
test -x "$AFLGO/afl/afl-fuzz"               || fail "afl/afl-fuzz not built (run ./build.sh)"
test -x "$AFLGO/instrument/aflgo-clang"     || fail "instrument/aflgo-clang not built"
test -x "$AFLGO/distance/distance_calculator/distance.bin" \
                                            || fail "distance.bin not built"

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
if ! "$AFLGO/instrument/aflgo-clang" $ADDITIONAL -g -O1 smoke-target.c -o smoke-pre \
      >build-pre.log 2>&1; then
  cat build-pre.log
  if grep -q "Wrong API version" build-pre.log; then
    echo "[-] Hint: aflgo-pass.so was built against a different LLVM major than" >&2
    echo "    the clang in PATH (aflgo-clang calls plain 'clang'). Rebuild it:" >&2
    echo "      make -C instrument clean all LLVM_CONFIG=llvm-config-<major>" >&2
  fi
  fail "preprocessing build failed"
fi

test -s temp/BBnames.txt  || fail "BBnames.txt missing or empty"
test -s temp/Ftargets.txt || fail "Ftargets.txt missing (target function not found?)"
test -d temp/dot-files    || fail "dot-files directory missing"
ls temp/dot-files/cg-*.dot  >/dev/null 2>&1 || fail "no cg-*.dot call graph files written by the pass"
ls temp/dot-files/cfg.*.dot >/dev/null 2>&1 || fail "no cfg.*.dot files written by the pass"

# The preprocessing binary must still run standalone (runtime sanity).
./smoke-pre in/seed4 || fail "preprocessing binary does not run"

say "3. Clean name lists (same steps as the other examples)"
cat temp/BBnames.txt | grep -v "^$" | rev | cut -d: -f2- | rev | sort | uniq \
  > temp/BBnames2.txt && mv temp/BBnames2.txt temp/BBnames.txt
if [ -s temp/BBcalls.txt ]; then
  cat temp/BBcalls.txt | sort | uniq > temp/BBcalls2.txt && mv temp/BBcalls2.txt temp/BBcalls.txt
fi

say "4. Distance computation"
"$AFLGO/distance/gen_distance_fast.py" "$WORK/temp" || fail "gen_distance_fast.py failed (see temp/step*.log)"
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
AFLGO_DEBUG=1 "$AFLGO/instrument/aflgo-clang" -g -O1 "-distance=$WORK/temp/distance.cfg.txt" \
  smoke-target.c -o smoke-final >build-final.log 2>&1 \
  || { cat build-final.log; fail "final instrumented build failed"; }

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
grep "\[aflgo-pass\]" build-final.log | sed 's/^/    /' | head -14

./smoke-final in/seed4 || fail "instrumented binary does not run standalone"

say "6. Short directed fuzzing run (${FUZZ_SECS}s)"
export AFLGO_DEBUG=1
# WSL/systemd systems pipe core dumps to an external handler; AFL++ aborts on
# that unless told it may ignore missing crash cores (fine for a smoke test).
export AFL_I_DONT_CARE_ABOUT_MISSING_CRASHES=1
timeout "$FUZZ_SECS" "$AFLGO/afl/afl-fuzz" -z exp -c 1m -i in -o out -- \
  ./smoke-final @@ >fuzz-stdout.log 2>fuzz-stderr.log
# timeout exit code 124 means "killed after FUZZ_SECS", which is expected.

grep -q 'aflgo (yeah!)' fuzz-stdout.log || fail "AFLGo banner missing from fuzzer output"
grep -q 'Directed mode' fuzz-stdout.log || fail "directed-mode status line missing"

# AFL++ v5 writes per-instance subdirectories: find the queue dir.
QDIR=$(find out -maxdepth 2 -type d -name queue | head -1)
QUEUED=0
[ -n "$QDIR" ] && QUEUED=$(ls "$QDIR" | wc -l)

# Structural target-hit check: the per-exec distance is an average over all
# hit BBs, so a reaching input shows up as queued bytes that pass every gate
# (G, O, len >= 4, buf[2] == buf[3]) rather than as a zero-distance line.
GATE_OK=0
if [ -n "$QDIR" ]; then
  if python3 - "$QDIR" <<'PYEOF'
import glob, os, sys
qdir = sys.argv[1]
for f in glob.glob(os.path.join(qdir, "*")):
    try:
        data = open(f, "rb").read()
    except OSError:
        continue
    if len(data) >= 4 and data[0] == 0x47 and data[1] == 0x4f \
            and data[2] == data[3]:
        sys.exit(0)
sys.exit(1)
PYEOF
  then GATE_OK=1; fi
fi

grep -q '\[AFLGO t=' fuzz-stderr.log \
  || fail "no AFLGO_DEBUG distance tracing in fuzzer output (distance plumbing broken?)"

grep 'distance improved' fuzz-stderr.log | tail -2 || true

if [ "$GATE_OK" = "1" ]; then
  echo "[+] PASS signal: queued input passes all gates - deep path explored"
elif [ "$QUEUED" -gt 3 ]; then
  echo "[+] Note: no gate-passing input within ${FUZZ_SECS}s; queue still grew ($QUEUED entries)"
else
  fail "fuzzer produced almost no queue entries - forkserver or instrumentation broken?"
fi

say "7. Result"
CG_DOTS=$(ls temp/dot-files/cg-*.dot 2>/dev/null | wc -l)
CFG_DOTS=$(ls temp/dot-files/cfg.*.dot 2>/dev/null | wc -l)
DIST_ENTRIES=$(wc -l < temp/distance.cfg.txt)
TRACE_LINES=$(grep -c "\[AFLGO t=" fuzz-stderr.log)
echo "[+] PASS: full directed pipeline works on the AFL++ backend"
echo "    artifacts in $WORK:"
echo "      graphs      : temp/dot-files/ (cg-*.dot x$CG_DOTS, cfg.*.dot x$CFG_DOTS, BBnames/Ftargets lists)"
echo "      distances   : temp/distance.cfg.txt ($DIST_ENTRIES BB entries, target distance 0 present;"
echo "                    computed by distance/distance_calculator/distance.bin via gen_distance_fast.py)"
echo "      instrumented: smoke-final ($ANNOTATED distance-annotated sites; evidence in build-final.log)"
echo "      fuzzing     : ${QDIR:-no queue dir} with $QUEUED entries; gate-passing input: $([ "$GATE_OK" = "1" ] && echo yes || echo no)"
echo "      tracing     : $TRACE_LINES AFLGO_DEBUG '[AFLGO t=' distance lines in fuzz-stderr.log"
exit 0