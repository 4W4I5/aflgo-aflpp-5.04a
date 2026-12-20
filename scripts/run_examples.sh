#!/bin/bash
#
# run_examples.sh - execute every example listed in build/example_inventory.json
# and capture uniform evidence for each run.
#
# Usage:
#   scripts/run_examples.sh            # run all inventory examples, sequentially
#   scripts/run_examples.sh --list     # print parsed example names, run nothing
#   scripts/run_examples.sh [ARGS...]  # ARGS are passed through to each example
#                                      # script (e.g. directed-smoke fuzz-seconds)
#
# Environment:
#   AFLGO_EXAMPLE=<name>       run only this example (basename without .sh, or the
#                              full inventory path). Other entries keep their last
#                              results; matching entry is replaced.
#   AFLGO_TIMEOUT_SECONDS=N    optional per-example wall-clock cap via timeout(1);
#                              a killed run is recorded as fail with exit 124.
#   AFLGO=<path>               repo root for the $AFLGO refs examples expect
#                              (default: auto-detected from this script's location).
#   AFLGO_WORK_DIR             exported per example; examples may place their own
#                              working tree there (default convention: <run>/work).
#   AFL_CC / AFL_CXX           compiler overrides; default to clang-$MAJOR /
#                              clang++-$MAJOR matching instrument/aflgo-pass.so.toolchain
#                              (cross-major plugin loads crash clang - see
#                              examples/README.md).
#
# Evidence per example, in an isolated build/example_runs/<name>/ directory:
#   output.log      verbatim combined stdout+stderr of the example script
#   <outputs>       everything the example itself produces (clones, builds,
#                   fuzz dirs, .dot artifacts) - wiped and recreated each run
#
# Results merge by name into build/example_results.json with fields:
#   name, status (pass/fail), runtime_s, exit_status, dot_artifacts,
#   relevant_warnings, log, script
# .dot heuristic: cg-*.dot, cfg.*.dot and callgraph.dot are attributed to
# aflgo-pass (the names its pass writes); any other .dot file is attributed to
# downstream tooling. relevant_warnings lines are tagged ([DEPRECATION],
# [FLAG], [PREPROCESSING_ERROR]), trimmed, capped at 50 per example; raw text
# is never rewritten and stays complete in output.log.

set -uo pipefail

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
INVENTORY=$REPO/build/example_inventory.json
RESULTS=$REPO/build/example_results.json
RUNS_ROOT=$REPO/build/example_runs
TIMEOUT=${AFLGO_TIMEOUT_SECONDS:-}

LIST_ONLY=0
PASS_ARGS=()
for a in "$@"; do
  case $a in
    --list) LIST_ONLY=1 ;;
    *) PASS_ARGS+=("$a") ;;
  esac
done

[ -f "$INVENTORY" ] || { echo "error: missing $INVENTORY" >&2; exit 1; }

export AFLGO=${AFLGO:-$REPO}

# Match the wrapper compilers to the LLVM major aflgo-pass.so was built against.
PASS_MAJOR=$(sed -n 's/^LLVM_MAJOR=//p' "$REPO/instrument/aflgo-pass.so.toolchain" 2>/dev/null | head -1)
if [ -n "$PASS_MAJOR" ]; then
  export AFL_CC=${AFL_CC:-clang-$PASS_MAJOR}
  export AFL_CXX=${AFL_CXX:-clang++-$PASS_MAJOR}
fi

mapfile -t PATHS < <(python3 -c 'import json,sys
for e in json.load(open(sys.argv[1]))["examples"]: print(e["path"])' "$INVENTORY")

if [ -n "${AFLGO_EXAMPLE:-}" ]; then
  FILTERED=()
  for p in "${PATHS[@]}"; do
    if [ "$(basename "$p" .sh)" = "${AFLGO_EXAMPLE%.sh}" ] || [ "$p" = "$AFLGO_EXAMPLE" ]; then
      FILTERED+=("$p")
    fi
  done
  [ ${#FILTERED[@]} -gt 0 ] || { echo "error: AFLGO_EXAMPLE=$AFLGO_EXAMPLE matches no inventory entry" >&2; exit 1; }
  PATHS=("${FILTERED[@]}")
fi

if [ $LIST_ONLY -eq 1 ]; then
  for p in "${PATHS[@]}"; do basename "$p" .sh; done
  exit 0
fi

FAILURES=0
for p in "${PATHS[@]}"; do
  NAME=$(basename "$p" .sh)
  RUN=$RUNS_ROOT/$NAME
  rm -rf "$RUN"                       # idempotent: fresh state on every run
  mkdir -p "$RUN/work"
  echo "=== $NAME: running $p in $RUN"

  START=$(date +%s.%N)
  if [ -n "$TIMEOUT" ]; then
    (cd "$RUN" && export AFLGO_WORK_DIR="$RUN/work" && timeout "$TIMEOUT" bash "$REPO/$p" "${PASS_ARGS[@]}") >"$RUN/output.log" 2>&1
  else
    (cd "$RUN" && export AFLGO_WORK_DIR="$RUN/work" && bash "$REPO/$p" "${PASS_ARGS[@]}") >"$RUN/output.log" 2>&1
  fi
  RC=$?
  END=$(date +%s.%N)
  RUNTIME=$(awk -v a="$START" -v b="$END" 'BEGIN{printf "%.1f", b-a}')

  python3 - "$RUNS_ROOT" "$RESULTS" "$NAME" "$p" "$RC" "$RUNTIME" <<'PY'
import json, os, re, sys
runs_root, results_path, name, rel_path, rc, runtime = sys.argv[1:7]
rc = int(rc)
run_dir = os.path.join(runs_root, name)

# --- dot artifacts: aflgo-pass naming vs downstream tooling ---
dots = []
for root, _dirs, files in os.walk(run_dir):
    for f in sorted(files):
        if not f.endswith(".dot"):
            continue
        rel = os.path.relpath(os.path.join(root, f), run_dir)
        base = os.path.basename(f)
        if base.startswith("cg-"):
            kind, src = "callgraph", "aflgo-pass"
        elif base == "callgraph.dot":
            kind, src = "merged-callgraph", "aflgo-pass"
        elif re.match(r"cfg\..*\.dot$", base):
            kind, src = "cfg", "aflgo-pass"
        else:
            kind, src = "other", "downstream-or-other"
        dots.append({"path": rel, "kind": kind, "emitted_by": src})
dots.sort(key=lambda d: d["path"])

# --- triage tags over the verbatim log (raw text preserved in output.log) ---
tag_patterns = [
    ("DEPRECATION", re.compile(r"deprecat", re.I)),
    ("FLAG", re.compile(
        r"unrecogni[sz]ed|unknown (argument|option|flag)|invalid option"
        r"|no such option|unsupported option|removed", re.I)),
    ("PREPROCESSING_ERROR", re.compile(r"\berror:|fatal error|\bFAILED\b", re.I)),
]
warnings = []
with open(os.path.join(run_dir, "output.log"), errors="replace") as fh:
    for line in fh:
        line = line.strip()
        if not line:
            continue
        for tag, rx in tag_patterns:
            if rx.search(line):
                warnings.append("[%s] %s" % (tag, line[:200]))
                break
warnings = warnings[:50]  # cap per example; full text stays in output.log

entry = {
    "name": name,
    "status": "pass" if rc == 0 else "fail",
    "runtime_s": float(runtime),
    "exit_status": rc,
    "dot_artifacts": dots,
    "relevant_warnings": warnings,
    "log": "example_runs/%s/output.log" % name,
    "script": rel_path,
}

# merge by name so single-example debug runs keep the other entries
doc = {"results": []}
if os.path.exists(results_path):
    try:
        with open(results_path) as fh:
            doc = json.load(fh)
    except (json.JSONDecodeError, OSError):
        pass
res = [e for e in doc.get("results", []) if e.get("name") != name]
res.append(entry)
res.sort(key=lambda e: e["name"])
doc["results"] = res
with open(results_path, "w") as fh:
    json.dump(doc, fh, indent=2)
    fh.write("\n")

print("    %s rc=%d runtime=%.1fs dots=%d warnings=%d"
      % (entry["status"], rc, entry["runtime_s"], len(dots), len(warnings)))
PY
  [ $RC -eq 0 ] || FAILURES=$((FAILURES + 1))
done

TOTAL=${#PATHS[@]}
echo "=== done: $((TOTAL - FAILURES))/$TOTAL passed; results in build/example_results.json"
[ $FAILURES -eq 0 ]
