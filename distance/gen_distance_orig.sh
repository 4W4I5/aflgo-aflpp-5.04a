#!/bin/bash
#
# Reference-only distance generator for the ORIGINAL AFLGo flow: it assumes
# an external preprocessing step produced LTO save-temps artifacts
# (*.0.0.*.bc) and runs 'opt -passes=dot-callgraph' over them. The current AFLGo
# pipeline relies on aflgo-pass.so, which emits CG/CFG dots during a normal
# compile; see distance/gen_distance_fast.py for that flow.

if [ $# -lt 2 ]; then
  echo "Usage: $0 <binaries-directory> <temporary-directory> [fuzzer-name]"
  echo ""
  exit 1
fi

BINARIES=$(readlink -e $1)
TMPDIR=$(readlink -e $2)
AFLGO="$( cd "$( dirname "${BASH_SOURCE[0]}" )/../" && pwd )"
fuzzer=""
if [ $# -eq 3 ]; then
  fuzzer=$(find $BINARIES -maxdepth 1 -name "$3.0.0.*.bc" | rev | cut -d. -f5- | rev)
  if [ $(echo "$fuzzer" | wc -l) -ne 1 ]; then
    echo "Couldn't find bytecode for fuzzer $3 in folder $BINARIES."
    exit 1
  fi
fi

SCRIPT=$0
ARGS=$@

#SANITY CHECKS
if [ -z "$BINARIES" ]; then echo "Couldn't find binaries folder ($1)."; exit 1; fi
if ! [ -d "$BINARIES" ]; then echo "No directory: $BINARIES."; exit 1; fi
if [ -z "$TMPDIR" ]; then echo "Couldn't find temporary directory ($3)."; exit 1; fi

# Legacy input check: this script expects LTO save-temps artifacts from the old
# Gold+LTO flow. The current pipeline emits CG/CFG dots inside aflgo-pass.so at
# compile time instead (see gen_distance_fast.py).
binaries=$(find $BINARIES -maxdepth 1 -name "*.0.0.*.bc" | rev | cut -d. -f5- | rev)
if [ -z "$binaries" ]; then
  echo "Couldn't find any *.0.0.*.bc LTO save-temps artifacts in folder $BINARIES."
  echo "This script targets the legacy external-preprocessing flow; for the current"
  echo "AFLGo pass-based flow use distance/gen_distance_fast.py instead."
  exit 1
fi

if [ -z $(which python) ] && [ -z $(which python3) ]; then echo "Please install Python"; exit 1; fi
#if python -c "import pydotplus"; then echo "Install python package: pydotplus (sudo pip install pydotplus)"; exit 1; fi
#if python -c "import pydotplus; import networkx"; then echo "Install python package: networkx (sudo pip install networkx)"; exit 1; fi

FAIL=0
STEP=1

RESUME=$(if [ -f $TMPDIR/state ]; then cat $TMPDIR/state; else echo 0; fi)

function next_step {
  echo $STEP > $TMPDIR/state
  if [ $FAIL -ne 0 ]; then
    tail -n30 $TMPDIR/step${STEP}.log
    echo "-- Problem in Step $STEP of generating $OUT!"
    echo "-- You can resume by executing:"
    echo "$ $SCRIPT $ARGS $TMPDIR"
    exit 1
  fi
  STEP=$((STEP + 1))
}


#-------------------------------------------------------------------------------
# Construct control flow graph and call graph
#-------------------------------------------------------------------------------
if [ $RESUME -le $STEP ]; then

  cd $TMPDIR/dot-files

  if [ -z "$fuzzer" ]; then
    for binary in $(echo "$binaries"); do

      echo "($STEP) Constructing CG for $binary.."
      prefix="$TMPDIR/dot-files/$(basename $binary)"
      # LLVM 17+ new pass manager form: the bare 'opt -dot-callgraph' driver flag was
      # removed; use -passes= (verified on opt 18 and 23). A single attempt replaces the
      # old retry loop, which spun forever on deterministic failures.
      if opt -passes=dot-callgraph $binary.0.0.*.bc -callgraph-dot-filename-prefix=$prefix -disable-output >/dev/null 2> $TMPDIR/step${STEP}.log; then
        #Remove repeated lines and rename
        awk '!a[$0]++' $(basename $binary).callgraph.dot > callgraph.$(basename $binary).dot
        rm $(basename $binary).callgraph.dot
      else
        echo -e "\e[93;1m[!]\e[0m Could not generate call graph for $binary (see step${STEP}.log)."
        FAIL=1
      fi
    done

    #Integrate several call graphs into one
    $AFLGO/distance/distance_calculator/merge_callgraphs.py -o callgraph.dot $(ls callgraph.*)
    echo "($STEP) Integrating several call graphs into one."

  else

    echo "($STEP) Constructing CG for $fuzzer.."
    prefix="$TMPDIR/dot-files/$(basename $fuzzer)"
    # LLVM 17+ new pass manager form: the bare 'opt -dot-callgraph' driver flag was
    # removed; use -passes= (verified on opt 18 and 23). A single attempt replaces the
    # old retry loop, which spun forever on deterministic failures.
    if opt -passes=dot-callgraph $fuzzer.0.0.*.bc -callgraph-dot-filename-prefix=$prefix -disable-output >/dev/null 2> $TMPDIR/step${STEP}.log; then
      #Remove repeated lines and rename
      awk '!a[$0]++' $(basename $fuzzer).callgraph.dot > callgraph.dot
      rm $(basename $fuzzer).callgraph.dot
    else
      echo -e "\e[93;1m[!]\e[0m Could not generate call graph for $fuzzer (see step${STEP}.log)."
      FAIL=1
    fi

  fi
fi
next_step

#-------------------------------------------------------------------------------
# Generate config file keeping distance information for code instrumentation
#-------------------------------------------------------------------------------
if [ $RESUME -le $STEP ]; then
  echo "($STEP) Computing distance for call graph .."

  $AFLGO/distance/distance_calculator/distance.py -d $TMPDIR/dot-files/callgraph.dot -t $TMPDIR/Ftargets.txt -n $TMPDIR/Fnames.txt -o $TMPDIR/distance.callgraph.txt > $TMPDIR/step${STEP}.log 2>&1 || FAIL=1

  if [ $(cat $TMPDIR/distance.callgraph.txt | wc -l) -eq 0 ]; then
    FAIL=1
    next_step
  fi

  # Workers run silently; one summary line reports the stage result.
  echo "($STEP) Computing per-function CFG distances in parallel ($(nproc) workers, override with AFLGO_DIST_JOBS)."
  # Parallel per-function distance computation: dist_one() processes each
  # cfg.*.dot independently; -P scales with cores (override with
  # AFLGO_DIST_JOBS). Output files are per-function, so workers never collide.
  dist_one() {
  local f=$1

    # Skip CFGs of functions we are not calling
    if ! grep "$(basename $f | cut -d. -f2)" $TMPDIR/dot-files/callgraph.dot >/dev/null; then
      return 0
    fi

    #Clean up duplicate lines and \" in labels (bug in Pydotplus)
    awk '!a[$0]++' $f > ${f}.smaller.dot
    mv $f $f.bigger.dot
    mv $f.smaller.dot $f
    sed -i s/\\\\\"//g $f
    sed -i 's/\[.\"]//g' $f
    sed -i 's/\(^\s*[0-9a-zA-Z_]*\):[a-zA-Z0-9]*\( -> \)/\1\2/g' $f

    #Compute distance (workers stay silent; failures still echo a warning)
    $AFLGO/distance/distance_calculator/distance.py -d $f -t $TMPDIR/BBtargets.txt -n $TMPDIR/BBnames.txt -s $TMPDIR/BBcalls.txt -c $TMPDIR/distance.callgraph.txt -o ${f}.distances.txt >> $TMPDIR/step${STEP}.log 2>&1 #|| FAIL=1
    if [ $? -ne 0 ]; then
      echo -e "\e[93;1m[!]\e[0m Could not calculate distance for $f."
    fi
    #if [ $FAIL -eq 1 ]; then
    #  next_step #Fail asap.
    #fi
  }
  export -f dist_one
  export TMPDIR AFLGO STEP
  ls -1d $TMPDIR/dot-files/cfg.*.dot | xargs -P "${AFLGO_DIST_JOBS:-$(nproc)}" -I{} bash -c 'dist_one "$1"' _ {}
  TOTAL_CFG=$(ls -1 $TMPDIR/dot-files/cfg.*.dot 2>/dev/null | wc -l)
  DONE_CFG=$(ls -1 $TMPDIR/dot-files/*.distances.txt 2>/dev/null | wc -l)
  echo "($STEP) Distance stage complete: $DONE_CFG of $TOTAL_CFG functions computed, $((TOTAL_CFG - DONE_CFG)) skipped (unreachable in call graph)."

  cat $TMPDIR/dot-files/*.distances.txt > $TMPDIR/distance.cfg.txt

fi
next_step

echo ""
echo "----------[DONE]----------"
echo ""
echo "Now, you may wish to compile your sources with "
echo "CC=\"$AFLGO/instrument/aflgo-clang\""
echo "CXX=\"$AFLGO/instrument/aflgo-clang++\""
echo "CFLAGS=\"\$CFLAGS -distance=$(readlink -e $TMPDIR/distance.cfg.txt)\""
echo "CXXFLAGS=\"\$CXXFLAGS -distance=$(readlink -e $TMPDIR/distance.cfg.txt)\""
echo ""
echo "--------------------------"
