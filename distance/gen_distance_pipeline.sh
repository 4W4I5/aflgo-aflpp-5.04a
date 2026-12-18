#!/bin/sh
#
# gen_distance_pipeline.sh - end-to-end driver for the AFLGo distance step.
#
# Consumes the preprocessing directory written by aflgo-clang (its -outdir:
# dot-files/, BBnames.txt, BBcalls.txt, Fnames.txt, Ftargets.txt) plus the
# user's BBtargets.txt, runs the distance pipeline (gen_distance_fast.py ->
# distance.bin), validates that results are non-empty and prints a summary.
#
# KNOWN-ISSUES #18: empty or missing intermediates emit "[!] WARNING:" lines
# and a non-zero exit status instead of passing silently with RC=0.
# KNOWN-ISSUES #19: artifact names follow the canonical set emitted by
# aflgo-pass (BBnames.txt, BBcalls.txt, Fnames.txt, Ftargets.txt, dot-files/);
# no manual renaming or cleanup is required - distance.bin tolerates the raw
# name spellings the pass writes (including trailing-colon BBnames entries).
#
# Usage:   gen_distance_pipeline.sh <preprocess-dir> [-p]
#            -p  use distance.py (needs networkx + pydot) instead of distance.bin
#
# Time-boxing: set AFLGO_PIPELINE_TIMEOUT=<seconds> to bound the distance
# computation (uses timeout(1) when available); the script is also safe to
# wrap in an external `timeout`.
#
set -u

PROG=$(basename "$0")
HERE=$(cd "$(dirname "$0")" && pwd)
GEN="$HERE/gen_distance_fast.py"

warn() { printf '[!] WARNING: %s\n' "$1" >&2; }
info() { printf '%s\n' "$1"; }

if [ $# -lt 1 ] || [ $# -gt 2 ]; then
    info "Usage: $PROG <preprocess-dir> [-p]"
    exit 1
fi

DIR=$1
PYOPT=${2:-}

case "$PYOPT" in
    ""|-p) ;;
    *) warn "unknown option '$PYOPT' (expected -p or nothing)"; exit 1 ;;
esac

[ -d "$DIR" ] || { warn "preprocess dir not found: $DIR"; exit 1; }
[ -f "$GEN" ] || { warn "distance driver not found: $GEN"; exit 1; }
command -v python3 >/dev/null 2>&1 || { warn "python3 is required but not in PATH"; exit 1; }

# --- Pre-flight inventory of the canonical artifact set (KNOWN-ISSUES #19) ---
MISSING=0
for f in BBnames.txt BBcalls.txt Fnames.txt Ftargets.txt BBtargets.txt; do
    if [ ! -f "$DIR/$f" ]; then
        warn "missing $f in $DIR (run the aflgo-clang preprocessing build with -targets=... -outdir=$DIR first)"
        MISSING=1
    elif [ ! -s "$DIR/$f" ]; then
        warn "$f is empty in $DIR (the distance step has nothing to consume from it)"
    fi
done
if [ ! -d "$DIR/dot-files" ]; then
    warn "missing dot-files/ directory in $DIR (did the preprocessing build run?)"
    MISSING=1
else
    NC=$(ls "$DIR"/dot-files/cg-*.dot 2>/dev/null | wc -l)
    NF=$(ls "$DIR"/dot-files/cfg.*.dot 2>/dev/null | wc -l)
    [ "$NC" -gt 0 ] || warn "no cg-*.dot call-graph files in $DIR/dot-files"
    [ "$NF" -gt 0 ] || warn "no cfg.*.dot control-flow graphs in $DIR/dot-files (per-BB distances will be empty)"
fi
if [ "$MISSING" -eq 1 ]; then
    warn "pre-flight found missing artifacts; the pipeline below reports the concrete failure"
fi

# --- Run the distance pipeline (time-boxable) ---
RC=0
if [ -n "${AFLGO_PIPELINE_TIMEOUT:-}" ]; then
    if command -v timeout >/dev/null 2>&1; then
        timeout "$AFLGO_PIPELINE_TIMEOUT" python3 "$GEN" "$DIR" $PYOPT || RC=$?
        if [ "$RC" -eq 124 ]; then
            warn "distance computation exceeded AFLGO_PIPELINE_TIMEOUT=${AFLGO_PIPELINE_TIMEOUT}s (killed by timeout)"
        fi
    else
        warn "AFLGO_PIPELINE_TIMEOUT is set but timeout(1) is unavailable; running unbounded"
        python3 "$GEN" "$DIR" $PYOPT || RC=$?
    fi
else
    python3 "$GEN" "$DIR" $PYOPT || RC=$?
fi

if [ "$RC" -ne 0 ]; then
    warn "distance pipeline failed (RC=$RC); inspect the output above and $DIR/step*.log"
    exit "$RC"
fi

# --- Post-conditions: results must be non-empty (KNOWN-ISSUES #18) ---
if [ ! -s "$DIR/callgraph.distance.txt" ]; then
    warn "callgraph.distance.txt is missing or empty after the run; call-graph distances were not computed"
    exit 1
fi
if [ ! -s "$DIR/distance.cfg.txt" ]; then
    warn "distance.cfg.txt is missing or empty after the run; zero usable BB distance entries"
    exit 1
fi

# --- Summary ---
CG_N=$(wc -l < "$DIR/callgraph.distance.txt")
CFG_N=$(wc -l < "$DIR/distance.cfg.txt")
NDIST=$(ls "$DIR"/dot-files/*.distances.txt 2>/dev/null | wc -l)
NC=$(ls "$DIR"/dot-files/cg-*.dot 2>/dev/null | wc -l)
NF=$(ls "$DIR"/dot-files/cfg.*.dot 2>/dev/null | wc -l)

info "[+] distance pipeline OK"
info "    preprocess dir : $DIR"
info "    call graphs    : cg-*.dot x$NC merged into dot-files/callgraph.dot"
info "    CFGs           : cfg.*.dot x$NF ($NDIST *.distances.txt written)"
info "    distances      : callgraph.distance.txt ($CG_N entries), distance.cfg.txt ($CFG_N entries)"
exit 0
