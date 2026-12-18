#!/bin/bash
#
# AFLGo build script - AFL++ backend on a system LLVM/clang.
#
# Unlike the old script, this does not build LLVM from source and it does
# not need the Gold linker plugin or LTO save-temps: call graphs and CFGs
# are emitted by the AFLGo instrumentation pass at compile time.
#
# Requirements: clang + llvm-config (LLVM >= 14, tested with 18 and 23),
# Boost headers/libs for the distance calculator, cmake, make.
#
set -euo pipefail

cd "$( dirname "${BASH_SOURCE[0]}" )" # go to where build.sh is located

if sudo -n true 2>/dev/null; then
    apt_get="sudo apt-get"
elif [ "$(id -u)" = "0" ]; then
    apt_get="apt-get"          # already root (e.g., wsl -u root)
else
    apt_get="sudo apt-get"     # will prompt or fail; rerun as root if needed
fi

export DEBIAN_FRONTEND=noninteractive # jump over "Configuring tzdata"
export LC_ALL=C

######################################
### 1. Prerequisite packages       ###
######################################

$apt_get update

$apt_get install -y \
    build-essential make cmake git pkg-config \
    autoconf automake libtool-bin gawk \
    clang python3 python3-dev \
    libboost-all-dev || \
    echo "[!] Some packages are missing; see messages above."

# Note: the --python-only distance mode (distance.py) additionally needs
# the python packages networkx and pydot. The default mode (distance.bin)
# needs nothing beyond what is installed above.

######################################
### 2. LLVM / clang selection      ###
######################################

# Point LLVM_CONFIG at a specific toolchain if you need one, for example:
#   export LLVM_CONFIG=llvm-config-18
if [ -z "${LLVM_CONFIG:-}" ]; then
  for candidate in llvm-config llvm-config-18 llvm-config-19 \
                   llvm-config-20 llvm-config-21; do
    if command -v "$candidate" >/dev/null 2>&1; then
      LLVM_CONFIG="$candidate"
      break
    fi
  done
fi

if [ -z "${LLVM_CONFIG:-}" ] || ! command -v "$LLVM_CONFIG" >/dev/null 2>&1; then
  echo "[-] llvm-config not found. Install clang+llvm, or set LLVM_CONFIG." >&2
  exit 1
fi

export LLVM_CONFIG

echo "[+] Using $LLVM_CONFIG ($($LLVM_CONFIG --version))"

# The aflgo-clang wrapper calls clang/clang++ from PATH (or AFL_CC/AFL_CXX).
if ! command -v clang >/dev/null 2>&1; then
  echo "[-] clang not found in PATH." >&2
  exit 1
fi

######################################
### 3. Build the AFL++ backend     ###
######################################

# binary-only builds afl-fuzz, afl-showmap, afl-tmin and friends with
# -DAFLGO_IMPL=1 (patched into afl/GNUmakefile). Binaries land in afl/.
pushd afl
make clean >/dev/null 2>&1 || true
make binary-only
popd

######################################
### 4. Build the AFLGo instrumenter ###
######################################

export CC=${CC:-clang}
export CXX=${CXX:-clang++}

pushd instrument
make clean all LLVM_CONFIG="$LLVM_CONFIG"
popd

######################################
### 5. Build the distance calculator ###
######################################

pushd distance/distance_calculator
cmake .
cmake --build .
popd

test -x distance/distance_calculator/distance.bin || \
  echo "[-] distance.bin was not built; check the Boost installation." >&2

echo -e '\x1b[0;36mAFLGo (yeah!) \x1b[0;32mbuild is done \x1b[0m'
echo "Backend: $(cat afl/AFLGO-VENDOR.txt)"
echo ""
echo "Next steps:"
echo "  sudo sh -c 'echo core > /proc/sys/kernel/core_pattern'"
echo "  Self-contained pipeline test:  examples/directed-smoke.sh"