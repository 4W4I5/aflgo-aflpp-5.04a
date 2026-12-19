#!/bin/bash
#
# AFLGo build script - AFL++ backend on a system LLVM/clang.
#
# Unlike the old script, this does not build LLVM from source and it does
# not need the Gold linker plugin or LTO save-temps: call graphs and CFGs
# are emitted by the AFLGo instrumentation pass at compile time.
#
# Requirements: a clang + llvm-config pair of the same LLVM major version
# (14 through 23; tested with 18 and 23), Boost headers/libs for the
# distance calculator, cmake, make. gcc-multilib is installed as well so
# -m32 targets (e.g., the cb-multios examples) can link.
#
set -euo pipefail

cd "$( dirname "${BASH_SOURCE[0]}" )" # go to where build.sh is located

# Resolve how to install packages without ever blocking on a password
# prompt (non-interactive shells, CI): root uses apt-get directly; anyone
# else with passwordless sudo gets "sudo apt-get"; otherwise dependency
# installation is skipped with a warning and the build proceeds anyway.
if [ "$(id -u)" = "0" ]; then
    apt_get="apt-get"          # already root (e.g., wsl -u root)
elif sudo -n true 2>/dev/null; then
    apt_get="sudo apt-get"     # passwordless sudo available
else
    apt_get=""                 # no usable sudo: skip installation
    echo "[!] WARNING: skipping dependency installation (no usable sudo);"
    echo "    required: build-essential cmake clang libboost-all-dev gcc-multilib"
    echo "    Install them manually, or rerun as root / with passwordless sudo."
fi

export DEBIAN_FRONTEND=noninteractive # jump over "Configuring tzdata"
export LC_ALL=C

major_of_clang() { clang --version | sed -n "s/.*version \([0-9][0-9]*\).*/\1/p" | head -1; }
major_of_llvmcfg() { "$1" --version | cut -d. -f1; }

######################################
### 1. Prerequisite packages       ###
######################################

if [ -n "$apt_get" ]; then
    # </dev/null so any interactive prompt fails fast instead of hanging.
    $apt_get update </dev/null || \
        echo "[!] apt-get update failed; see messages above."

    $apt_get install -y </dev/null \
        build-essential make cmake git pkg-config \
        autoconf automake libtool-bin gawk \
        clang python3 python3-dev \
        gcc-multilib libboost-all-dev || \
        echo "[!] Some packages are missing; see messages above."
fi

# Note: gcc-multilib provides the 32-bit libc/dev headers that -m32 targets
# (e.g., the cb-multios examples) need to link. The --python-only distance
# mode (distance.py) additionally needs the python packages networkx and
# pydot; the default mode (distance.bin) needs nothing beyond what is
# installed above.

######################################
### 2. Toolchain selection         ###
######################################

# The pass plugin must link against the same LLVM major version as the
# clang that aflgo-clang calls at compile time: plain "clang" from PATH,
# or AFL_CC / AFL_CXX. Resolve a matching pair. Prefer the system clang
# when its version equals llvm-config's; otherwise try versioned pairs,
# newest first. Set TOOLCHAIN=<major>, LLVM_CONFIG, or CC/CXX to override:
#   TOOLCHAIN=18 ./build.sh  ->  clang-18 + clang++-18 + llvm-config-18
# The same selector works for the instrumenter alone:
#   make -C instrument clean all TOOLCHAIN=18

# TOOLCHAIN=<major> selects a versioned pair, matching `make TOOLCHAIN=<major>`
# in instrument/. Explicit CC/CXX/LLVM_CONFIG values still win over it.
if [ -n "${TOOLCHAIN:-}" ] && [ -z "${LLVM_CONFIG:-}" ]; then
  export LLVM_CONFIG="llvm-config-${TOOLCHAIN}"
  export CC="${CC:-clang-${TOOLCHAIN}}"
  export CXX="${CXX:-clang++-${TOOLCHAIN}}"
fi

if [ -z "${LLVM_CONFIG:-}" ]; then

  pick_pair() {
    local v cv lv
    if command -v clang >/dev/null 2>&1 && command -v llvm-config >/dev/null 2>&1; then
      cv=$(major_of_clang)
      lv=$(major_of_llvmcfg llvm-config)
      if [ -n "$cv" ] && [ "$cv" = "$lv" ]; then
        echo "clang clang++ llvm-config"
        return 0
      fi
    fi
    for v in 23 22 21 20 19 18 17 16 15 14; do
      if command -v "clang-$v" >/dev/null 2>&1 && command -v "llvm-config-$v" >/dev/null 2>&1; then
        echo "clang-$v clang++-$v llvm-config-$v"
        return 0
      fi
    done
    return 1
  }

  if ! read -r CC_FOUND CXX_FOUND LLVM_CONFIG <<< "$(pick_pair)"; then
    echo "[-] No usable clang/llvm-config pair found." >&2
    echo "    Install clang and the LLVM dev tools (e.g. apt install clang llvm-dev)," >&2
    echo "    or set LLVM_CONFIG, CC and CXX manually." >&2
    exit 1
  fi

  export CC="$CC_FOUND" CXX="$CXX_FOUND" LLVM_CONFIG

  # aflgo-clang calls plain "clang" from PATH at user compile time. Warn
  # when that compiler differs from the one used for this build, and print
  # the exports that fix it.
  if command -v clang >/dev/null 2>&1; then
    sys_major=$(major_of_clang)
    build_major=$(major_of_llvmcfg "$LLVM_CONFIG")
    if [ "$sys_major" != "$build_major" ]; then
      echo "[!] WARNING: PATH clang is major $sys_major, but this build uses"
      echo "    LLVM $build_major ($LLVM_CONFIG). At compile time set:"
      echo "      export AFL_CC=\"$(command -v "$CC")\" AFL_CXX=\"$(command -v "$CXX")\""
      echo "    or put the matching clang first in PATH."
    fi
  fi

else
  # User-supplied LLVM_CONFIG: keep an explicit CC/CXX, else default.
  export CC="${CC:-clang}" CXX="${CXX:-clang++}"
  if command -v clang >/dev/null 2>&1; then
    sys_major=$(major_of_clang)
    build_major=$(major_of_llvmcfg "$LLVM_CONFIG")
    if [ -n "$sys_major" ] && [ "$sys_major" != "$build_major" ]; then
      echo "[!] WARNING: PATH clang is major $sys_major, but LLVM_CONFIG is"
      echo "    major $build_major. The pass may fail to load at compile time."
      echo "    Fix this with AFL_CC/AFL_CXX exports or a matching PATH."
    fi
  fi
fi

if ! command -v "$CC" >/dev/null 2>&1; then
  echo "[-] Compiler '$CC' not found in PATH." >&2
  exit 1
fi

echo "[+] Toolchain: $CC + $LLVM_CONFIG (LLVM $("$LLVM_CONFIG" --version))"

######################################
### 3. Build the AFL++ backend     ###
######################################

# binary-only builds afl-fuzz, afl-showmap, afl-tmin and friends with
# -DAFLGO_IMPL=1 (patched into afl/GNUmakefile). Binaries land in afl/.
# The NO_* flags skip the optional modes (QEMU, nyx, unicorn, frida):
# AFLGo instruments targets with its own LLVM pass, so they are not needed
# here. Skipping also keeps fresh-clone builds deterministic and offline:
# without it, make re-clones multi-hundred-MB QEMU trees over the network.
# Run `make binary-only` in afl/ by hand if you want those modes.
pushd afl
make clean >/dev/null 2>&1 || true
make binary-only NO_QEMU=1 NO_NYX=1 NO_UNICORN=1 NO_FRIDA=1
popd

######################################
### 4. Build the AFLGo instrumenter ###
######################################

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