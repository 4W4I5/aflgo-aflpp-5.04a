#
# aflgo - LLVM instrumentation
# ----------------------------
#
# Copyright 2015, 2016 Google LLC All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at:
#
#   http://www.apache.org/licenses/LICENSE-2.0
#

AFLGO_VERSION   ?= 2.0
BACKEND_VERSION := $(shell grep -oE '[0-9]+\.[0-9]+[a-z]?' ../afl/AFLGO-VENDOR.txt 2>/dev/null | head -1)
VERSION     = $(AFLGO_VERSION)$(if $(BACKEND_VERSION),+backend-$(BACKEND_VERSION),)

LLVM_CONFIG ?= llvm-config

# Toolchain selector for reproducible builds against a specific LLVM major:
#   make TOOLCHAIN=18     ->  llvm-config-18 + clang-18 + clang++-18
#   make TOOLCHAIN=23     ->  llvm-config-23 + clang-23 + clang++-23
# aflgo-pass.so must be built against the same LLVM major as the clang that
# aflgo-clang invokes at compile time; a cross-major plugin crashes clang at
# load time (measured: SIGSEGV or undefined-symbol dlopen failure). Explicit
# LLVM_CONFIG / CC / CXX values on the command line still take precedence.
ifdef TOOLCHAIN
  LLVM_CONFIG := llvm-config-$(TOOLCHAIN)
  ifeq "$(origin CC)" "default"
    CC  = clang-$(TOOLCHAIN)
  endif
  ifeq "$(origin CXX)" "default"
    CXX = clang++-$(TOOLCHAIN)
  endif
endif

CFLAGS      ?= -O3 -funroll-loops
CFLAGS      += -Wall -D_FORTIFY_SOURCE=2 -g -Wno-pointer-sign -DAFLGO_VERSION=\"$(VERSION)\"

CXXFLAGS    ?= -O3 -funroll-loops
CXXFLAGS    += -Wall -D_FORTIFY_SOURCE=2 -g -Wno-pointer-sign \
               -DAFLGO_VERSION=\"$(VERSION)\" -Wno-variadic-macros

ifdef AFLGO_TRACING
  CFLAGS    += -DAFLGO_TRACING=1
  CXXFLAGS  += -DAFLGO_TRACING=1
endif

# Mark nodelete to work around unload bug in upstream LLVM 5.0+
CLANG_CFL    = `$(LLVM_CONFIG) --cxxflags` -Wl,-znodelete -fno-rtti -fpic $(CXXFLAGS)
CLANG_LFL    = `$(LLVM_CONFIG) --ldflags` $(LDFLAGS)

# User teor2345 reports that this is required to make things work on MacOS X.

ifeq "$(shell uname)" "Darwin"
  CLANG_LFL += -Wl,-flat_namespace -Wl,-undefined,suppress
endif

# We were using llvm-config --bindir to get the location of clang, but
# this seems to be busted on some distros, so using the one in $PATH is
# probably better.

ifeq "$(origin CC)" "default"
  # Derive the compiler from llvm-config's bindir so a bare make cannot mix a
  # PATH clang of one LLVM major with headers/libs of another (audit F1).
  # Falls back to the plain names when the bindir has no clang.
  CC         = $(if $(wildcard $(LLVM_BINDIR)/clang),$(LLVM_BINDIR)/clang,clang)
  CXX        = $(if $(wildcard $(LLVM_BINDIR)/clang++),$(LLVM_BINDIR)/clang++,clang++)
endif

# Toolchain locations, resolved once from llvm-config (audit F1 support).
LLVM_BINDIR    = $(shell $(LLVM_CONFIG) --bindir 2>/dev/null)
LLVM_MAJOR_NUM = $(shell $(LLVM_CONFIG) --version 2>/dev/null | cut -d. -f1)

# Per-target toolchain witnesses (ISS-002 / KNOWN-ISSUES #20 residual): each
# instrument binary records the toolchain config it must be built with in a
# <target>.toolchain marker file. The pattern rule below regenerates a
# witness whenever the recorded config differs from the current request, so
# round-trips like TOOLCHAIN=18 -> 23 -> 18 always force a real rebuild. The
# recorded config also includes the AFLGO_TRACING knob, so toggling it forces
# a real rebuild of every target without make clean. A single shared stamp
# keyed by toolchain name only tracks config *changes* and misses A->B->A
# (the binary from B is left in place under an A request). Repeated builds
# with the same config leave the witness untouched, so the incremental
# behaviour is preserved.
.PHONY: .FORCE
.FORCE:

%.toolchain: .FORCE
	@req=$$(printf 'TOOLCHAIN=%s\nLLVM_CONFIG=%s\nCC=%s\nCXX=%s\nLLVM_MAJOR=%s\nAFLGO_TRACING=%s' \
	  '$(strip $(TOOLCHAIN))' '$(LLVM_CONFIG)' '$(CC)' '$(CXX)' '$(LLVM_MAJOR_NUM)' \
	  '$(strip $(AFLGO_TRACING))'); \
	if [ ! -f $@ ] || [ "$$(cat $@ 2>/dev/null)" != "$$req" ]; then \
	  printf '%s\n' "$$req" > $@.new; \
	  mv $@.new $@; \
	fi

# Stamp the LLVM major into the wrapper so it can refuse a cross-major load.
CFLAGS += -DAFL_PASS_LLVM_MAJOR=$(LLVM_MAJOR_NUM)

PROGS = aflgo-clang aflgo-pass.so aflgo-runtime.o aflgo-runtime-32.o aflgo-runtime-64.o

all: test_deps $(PROGS) test_build all_done

test_deps:
	@echo "[*] Checking for working 'llvm-config'..."
	@which $(LLVM_CONFIG) >/dev/null 2>&1 || ( echo "[-] Oops, can't find 'llvm-config'. Install clang or set \$$LLVM_CONFIG or \$$PATH beforehand."; echo "    (Sometimes, the binary will be named llvm-config-3.5 or something like that.)"; exit 1 )
	@echo "[*] Checking LLVM version (>= 14 required for pass-plugin API)..."
	@LLVM_MAJOR=`$(LLVM_CONFIG) --version | cut -d. -f1`; \
	if [ "$$LLVM_MAJOR" -lt 14 ]; then echo "[-] LLVM >= 14 required, found $$LLVM_MAJOR"; exit 1; fi
	@echo "[*] Checking the wrapper's LLVM major stamp..."
	@echo "$(LLVM_MAJOR_NUM)" | grep -q '^[0-9]\+$$' || ( echo "[-] '$(LLVM_CONFIG) --version' did not yield a numeric major (got '$(LLVM_MAJOR_NUM)')."; exit 1 )
	@echo "[*] Checking for working '$(CC)'..."
	@which $(CC) >/dev/null 2>&1 || ( echo "[-] Oops, can't find '$(CC)'. Make sure that it's in your \$$PATH (or set \$$CC and \$$CXX)."; exit 1 )
	@echo "[*] Checking clang/LLVM version match (plugin ABI)..."
	@CLANG_MAJOR=`$(CC) --version | sed -n "s/.*version \([0-9][0-9]*\).*/\1/p" | head -1`; \
	LLVM_MAJOR=`$(LLVM_CONFIG) --version | cut -d. -f1`; \
	if [ -z "$$CLANG_MAJOR" ]; then echo "[-] Cannot parse clang version from '$(CC) --version'."; exit 1; fi; \
	if [ "$$CLANG_MAJOR" != "$$LLVM_MAJOR" ]; then \
	  echo "[-] $(CC) is LLVM $$CLANG_MAJOR but $(LLVM_CONFIG) is LLVM $$LLVM_MAJOR."; \
	  echo "    aflgo-pass.so built against one LLVM major crashes a clang of another."; \
	  echo "    Use a matched pair, e.g.:"; \
	  echo "      make TOOLCHAIN=$$LLVM_MAJOR"; \
	  echo "      make CC=clang-$$LLVM_MAJOR CXX=clang++-$$LLVM_MAJOR LLVM_CONFIG=llvm-config-$$LLVM_MAJOR"; \
	  exit 1; \
	fi; \
	echo "[+] Toolchain match: $(CC) + $(LLVM_CONFIG) (both LLVM $$LLVM_MAJOR)"
	@echo "[*] Checking for '../afl/afl-showmap'..."
	@test -f ../afl/afl-showmap || ( echo "[-] Oops, can't find '../afl/afl-showmap'. Be sure to compile AFL++ first (make -C afl binary-only)."; exit 1 )
	@echo "[+] All set and ready to build."

aflgo-clang: aflgo-clang.c aflgo-clang.toolchain | test_deps
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)
	ln -sf aflgo-clang    aflgo-clang++
	ln -sf aflgo-clang    afl-clang-fast
	ln -sf afl-clang-fast afl-clang-fast++

aflgo-pass.so: aflgo-pass.so.cc aflgo-pass.so.toolchain | test_deps
	$(CXX) $(CLANG_CFL) -shared $< -o $@ $(CLANG_LFL)

aflgo-runtime.o: aflgo-runtime.o.c aflgo-runtime.o.toolchain | test_deps
	$(CC) $(CFLAGS) -fPIC -c $< -o $@

aflgo-runtime-32.o: aflgo-runtime.o.c aflgo-runtime-32.o.toolchain | test_deps
	@printf "[*] Building 32-bit variant of aflgo runtime (-m32)... "
	@$(CC) $(CFLAGS) -m32 -fPIC -c $< -o $@ 2>/dev/null; if [ "$$?" = "0" ]; then echo "success!"; else echo "failed (that's fine)"; echo "[!] WARNING: aflgo-runtime-32.o not built - -m32 projects will fall back to aflgo-runtime.o at link time; install 32-bit dev headers (e.g. gcc-multilib / libc6-dev-i386), then re-run: make TOOLCHAIN=<major>"; fi

aflgo-runtime-64.o: aflgo-runtime.o.c aflgo-runtime-64.o.toolchain | test_deps
	@printf "[*] Building 64-bit variant of aflgo runtime (-m64)... "
	@$(CC) $(CFLAGS) -m64 -fPIC -c $< -o $@ 2>/dev/null; if [ "$$?" = "0" ]; then echo "success!"; else echo "failed (that's fine)"; echo "[!] WARNING: aflgo-runtime-64.o not built - -m64 projects will fall back to aflgo-runtime.o at link time; re-run: make TOOLCHAIN=<major> once the toolchain supports -m64"; fi

test_build: $(PROGS)
	@echo "[*] Testing the CC wrapper and instrumentation output..."
	unset AFL_USE_ASAN AFL_USE_MSAN AFL_INST_RATIO; AFL_QUIET=1 AFL_CC=$(CC) ./aflgo-clang $(CFLAGS) ./test-instr.c -o test-instr $(LDFLAGS)
# Use /dev/null to avoid problems with optimization messing up expected
# branches. See https://github.com/google/AFL/issues/30.
	../afl/afl-showmap -m none -q -o .test-instr0 ./test-instr < /dev/null
	echo 1 | ../afl/afl-showmap -m none -q -o .test-instr1 ./test-instr
	@rm -f test-instr
	@cmp -s .test-instr0 .test-instr1; DR="$$?"; rm -f .test-instr0 .test-instr1; if [ "$$DR" = "0" ]; then echo; echo "Oops, the instrumentation does not seem to be behaving correctly!"; echo; exit 1; fi
	@echo "[+] All right, the instrumentation seems to be working!"

all_done: test_build
	@echo "[+] All done! You can now use 'aflgo-clang' to compile programs."

.NOTPARALLEL: clean

clean:
	rm -f *.o *.so *~ a.out core core.[1-9][0-9]* test-instr .test-instr0 .test-instr1 
	rm -f $(PROGS) aflgo-clang++ afl-clang-fast afl-clang-fast++
	rm -f *.toolchain .toolchain-*.stamp*
