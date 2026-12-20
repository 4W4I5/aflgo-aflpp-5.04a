/*
   aflgo - LLVM instrumentation pass (new PassManager)
   ---------------------------------

   Copyright 2015, 2016 Google Inc. All rights reserved.

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at:

     http://www.apache.org/licenses/LICENSE-2.0

   Ported from the legacy ModulePass / RegisterStandardPasses interface to
   the LLVM new PassManager pass-plugin API (PassBuilder). Requires clang /
   LLVM >= 14; works with typed and opaque pointers (>= 15).

*/

#define AFL_LLVM_PASS

#include "../afl/include/config.h"
#include "../afl/include/debug.h"
#include "../afl/include/types.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <iostream>
#include <fstream>
#include <string>
#include <sstream>
#include <list>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/file.h>

#include <cerrno>
#include <cmath>     /* ISS-012: std::isfinite for distance validation */
#include <climits>   /* ISS-011: INT_MAX range check for the int bake  */
#include <cstring>

#include "llvm/Config/llvm-config.h" /* LLVM_VERSION_MAJOR gates below */
#include "llvm/ADT/Statistic.h"
#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
/* LLVM 23 moved this header; keep both locations working (same pattern as
   AFL++'s own instrumentation passes). */
#if defined(__has_include) && __has_include("llvm/Plugins/PassPlugin.h")
#include "llvm/Plugins/PassPlugin.h"
#else
#include "llvm/Passes/PassPlugin.h"
#endif
#include "llvm/Support/Debug.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <map>
#include <set>

using namespace llvm;

#ifndef AFLGO_VERSION
#define AFLGO_VERSION "dev"
#endif

/* Pointer-type helpers, version-gated (llvm18-audit.md F4): LLVM 23
   deprecates the pointee forms PointerType::get(Ty, AS) and
   Type::getPointerTo() in favour of the Context-only overload, which is
   equivalent under opaque pointers. Majors before 23 keep the original,
   warning-free forms so their IR output is unchanged. */
#if LLVM_VERSION_MAJOR >= 23

static inline PointerType *AFLGoI8PtrTy(LLVMContext &C) {
  return PointerType::get(C, /*AddressSpace=*/0);
}

static inline PointerType *AFLGoPtrTo(Type *Ty, LLVMContext &C) {
  (void)Ty; /* opaque pointers carry no pointee on this major */
  return PointerType::get(C, /*AddressSpace=*/0);
}

#else

static inline PointerType *AFLGoI8PtrTy(LLVMContext &C) {
  return PointerType::get(Type::getInt8Ty(C), /*AddressSpace=*/0);
}

static inline PointerType *AFLGoPtrTo(Type *Ty, LLVMContext &C) {
  (void)C;
  return Ty->getPointerTo();
}

#endif

cl::opt<std::string> DistanceFile(
    "distance",
    cl::desc("Distance file containing the distance of each basic block to the provided targets."),
    cl::value_desc("filename")
);

cl::opt<std::string> TargetsFile(
    "targets",
    cl::desc("Input file containing the target lines of code."),
    cl::value_desc("targets"));

cl::opt<std::string> OutDirectory(
    "outdir",
    cl::desc("Output directory where Ftargets.txt, Fnames.txt, and BBnames.txt are generated."),
    cl::value_desc("outdir"));

namespace {

/* Append text to a file under an exclusive lock so that parallel builds
   (make -j, one clang process per translation unit) appending to the same
   artifact lists cannot interleave partial lines. Falls back to plain
   O_APPEND writes where flock is unavailable. */
static void append_text_locked(const std::string &path,
                               const std::string &data) {

  /* Opens (and creates) the file even when data is empty, mirroring the
     previous always-create ofstream behavior. */
  int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);

  if (fd < 0) {
    WARNF("Could not open %s for appending: %s", path.c_str(),
          strerror(errno));
    return;
  }

#if defined(__linux__) || defined(__APPLE__)
  ::flock(fd, LOCK_EX);
#endif

  size_t off = 0;

  while (off < data.size()) {
    ssize_t n = ::write(fd, data.data() + off, data.size() - off);
    if (n <= 0) {
      WARNF("Error appending to %s: %s", path.c_str(), strerror(errno));
      break;
    }
    off += static_cast<size_t>(n);
  }

#if defined(__linux__) || defined(__APPLE__)
  ::flock(fd, LOCK_UN);
#endif

  ::close(fd);
}

/* Modern debug-info API: DILocation comes straight from the instruction. */
static void getDebugLoc(const Instruction *I, std::string &Filename,
                        unsigned &Line) {
  if (const DILocation *Loc = I->getDebugLoc()) {
    Line = Loc->getLine();
    Filename = Loc->getFilename().str();

    if (Filename.empty()) {
      const DILocation *oDLoc = Loc->getInlinedAt();
      if (oDLoc) {
        Line = oDLoc->getLine();
        Filename = oDLoc->getFilename().str();
      }
    }
  }
}

/* ISS-001: shared BB-naming helper used by BOTH the preprocessing and the
   distance-instrumentation branch. clang legitimately splits one source
   line into several basic blocks, so a bare "<file>:<line>" name collides
   across distinct BBs; appending the per-function BB index keeps every BB
   identifier unique while preserving the "<file>:<line>" prefix that target
   matching relies on. Both branches must use this so their identifiers (and
   therefore the distance-file keys derived from them) agree. */
static std::string make_bb_name(const std::string &Filename, unsigned Line,
                                unsigned BBIdx) {
  return Filename + ":" + std::to_string(Line) + "." + std::to_string(BBIdx);
}

/* ISS-032: DOT quoted-string escaping shared by the CFG and call-graph
   writers. Inside a quoted DOT string only '"' and '\' must be escaped;
   the brace-wrapped label conventions of both writers are preserved. */
static std::string dot_escape(StringRef S) {
  std::string Out;
  for (char C : S.str()) {
    if (C == '"' || C == '\\') Out += '\\';
    Out += C;
  }
  return Out;
}

static bool isBlacklisted(const Function *F) {
  static const SmallVector<std::string, 8> Blacklist = {
    "asan.",
    "llvm.",
    "sancov.",
    "__ubsan_handle_",
    "free",
    "malloc",
    "calloc",
    "realloc"
  };

  for (auto const &BlacklistFunc : Blacklist) {
    if (F->getName().starts_with(BlacklistFunc)) {
      return true;
    }
  }

  return false;
}

/* Emit a function's CFG as graphviz DOT. Node labels are brace-wrapped
   ("{file.c:58:}") because the distance calculator matches nodes by that
   pattern. This replaces llvm::WriteGraph, whose signature and output
   format changed across LLVM releases. BB names come from the caller's map:
   setName() behavior varies across LLVM releases, so we never read them
   back from the IR. */
static void writeCfgDot(raw_fd_ostream &OS, Function &F,
                        const std::map<BasicBlock *, std::string> &BBNames) {

  OS << "digraph \"CFG for '" << F.getName().str() << "' function\"\n{\n";

  std::map<BasicBlock *, unsigned> ids;
  unsigned idx = 0;
  for (auto &BB : F) ids[&BB] = idx++;

  for (auto &BB : F) {

    auto It = BBNames.find(&BB);
    std::string Label = (It != BBNames.end()) ? It->second : std::string();

    if (Label.empty())
      Label = "Node" + std::to_string(ids[&BB]);

    /* ISS-032: labels go through the shared dot_escape() helper. */
    OS << "  N" << ids[&BB] << " [label=\"{" << dot_escape(Label)
       << "}\", shape=ellipse];\n";
  }

  for (auto &BB : F) {
    for (auto SI = succ_begin(&BB), SE = succ_end(&BB); SI != SE; ++SI)
      if (*SI)
        OS << "  N" << ids[&BB] << " -> N" << ids[*SI] << ";\n";
  }

  OS << "}\n";
}

/* Per-module call graph: direct calls between the functions of one
   translation unit. Node names are function names, labels brace-wrapped
   ("{name}") to match the distance calculator's CG pattern. gen_distance_
   fast.py merges the cg-*.dot files into one callgraph.dot; this replaces
   'opt -dot-callgraph', whose legacy driver flag was removed in LLVM 17+. */
static void writeCallGraphDot(Module &M, const std::string &DotFilesDir) {

  std::string ModuleID = M.getModuleIdentifier();

  /* Sanitize the module ID and append a short FNV hash so that files with
     the same basename in different directories stay distinct. */
  std::string Safe;
  for (char C : ModuleID)
    Safe += (isalnum((unsigned char)C) || C == '.' || C == '-' || C == '_')
                ? C : '_';

  unsigned H = 2166136261u;
  for (char C : ModuleID) {
    H ^= (unsigned char)C;
    H *= 16777619u;
  }

  char HashBuf[16];
  snprintf(HashBuf, sizeof(HashBuf), "%08x", H);

  std::string CGName = DotFilesDir + "/cg-" + Safe + "-" + HashBuf + ".dot";

  std::ofstream CG(CGName, std::ofstream::out | std::ofstream::trunc);

  if (!CG.is_open()) {
    WARNF("Could not write call graph %s.", CGName.c_str());
    return;
  }

  std::set<std::string> Nodes, Edges;

  for (auto &F : M) {

    if (isBlacklisted(&F)) continue;

    Nodes.insert(F.getName().str());

    for (auto &BB : F) {
      for (auto &I : BB) {
        auto *C = dyn_cast<CallInst>(&I);
        if (!C) continue;
        auto *CalledF = C->getCalledFunction();
        if (!CalledF || isBlacklisted(CalledF)) continue;
        /* Include callees that are not defined in this module: the
           cross-TU merge unions them with their real definitions. */
        Nodes.insert(CalledF->getName().str());
        Edges.insert(F.getName().str() + " -> " + CalledF->getName().str());
      }
    }
  }

  /* The distance calculator detects call graphs by the graph-level
     label="Call graph" attribute (it maps that attribute to boost's
     graph_name property), so emit it as the first body line. */
  CG << "digraph \"Call graph\"\n{\nlabel=\"Call graph\"\n";

  /* ISS-032: node and edge names are interpolated into quoted DOT strings,
     so they go through the shared dot_escape() helper (the CFG writer had
     this; the CG writer previously emitted raw names). */

  for (auto &N : Nodes)
    CG << "  \"" << dot_escape(N) << "\" [label=\"{" << dot_escape(N)
       << "}\", shape=ellipse];\n";

  for (auto &E : Edges) {
    std::string::size_type Pos = E.find(" -> ");
    CG << "  \"" << dot_escape(E.substr(0, Pos)) << "\" -> \""
       << dot_escape(E.substr(Pos + 4)) << "\";\n";
  }

  CG << "}\n";
}

/* Option resolution: environment first (set by aflgo-clang), then cl::opt. */
static std::string envOrDefault(const char *name,
                                const cl::opt<std::string> &O) {
  if (const char *E = getenv(name))
    if (*E) return E;
  return O.getValue();
}

struct AFLGoPass : public PassInfoMixin<AFLGoPass> {

  PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {

  const std::string TargetsPath  = envOrDefault("AFLGO_TARGETS_FILE", TargetsFile);
  const std::string DistancePath = envOrDefault("AFLGO_DISTANCE_FILE", DistanceFile);
  const std::string OutDir       = envOrDefault("AFLGO_OUTDIR", OutDirectory);

  bool is_aflgo = false;
  bool is_aflgo_preprocessing = false;

  if (!TargetsPath.empty() && !DistancePath.empty()) {
    FATAL("Cannot specify both '-targets' and '-distance'!");
    return PreservedAnalyses::all();
  }

  std::list<std::string> targets;
  std::map<std::string, int> bb_to_dis;
  std::vector<std::string> basic_blocks;

  if (!TargetsPath.empty()) {

    if (OutDir.empty()) {
      FATAL("Provide output directory '-outdir <directory>'");
      return PreservedAnalyses::all();
    }

    std::ifstream targetsfile(TargetsPath);

    if (!targetsfile) {
      FATAL("Unable to find %s.", TargetsPath.c_str());
      return PreservedAnalyses::all();
    }

    std::string line;
    unsigned blank = 0;

    while (std::getline(targetsfile, line)) {

      /* Tolerate CRLF endings and stray whitespace. */
      std::size_t end = line.find_last_not_of(" \t\r\n");

      if (end == std::string::npos) {
        ++blank;
        continue;
      }

      line = line.substr(0, end + 1);

      if (line.find(':') == std::string::npos) {
        WARNF("targets file: skipping unparseable line \"%s\" "
              "(expected <file>:<line>)",
              line.c_str());
        continue;
      }

      targets.push_back(line);

    }

    targetsfile.close();

    if (blank)
      WARNF("targets file: skipped %u blank line(s).", blank);

    if (targets.empty())
      WARNF("targets file yielded no usable lines; Ftargets.txt will be "
            "empty.");

    is_aflgo_preprocessing = true;

  } else if (!DistancePath.empty()) {

    std::ifstream cf(DistancePath);
    if (cf.is_open()) {

      std::string line;
      unsigned skipped = 0;

      while (getline(cf, line)) {

        /* Tolerate CRLF endings and stray whitespace. */
        std::size_t end = line.find_last_not_of(" \t\r\n");

        if (end == std::string::npos) {
          ++skipped;
          continue;
        }

        line = line.substr(0, end + 1);

        /* Lines starting with '#' are comments: skip them silently. */
        if (line[0] == '#') {
          ++skipped;
          continue;
        }

        std::size_t pos = line.find(",");

        if (pos == std::string::npos || pos == 0 ||
            pos + 1 >= line.size()) {
          WARNF("distance file: skipping malformed line \"%s\" "
                "(expected <bb>,<distance>)",
                line.c_str());
          ++skipped;
          continue;
        }

        std::string bb_name = line.substr(0, pos);
        std::string dist_part = line.substr(pos + 1);
        char *endptr = nullptr;
        double dval = strtod(dist_part.c_str(), &endptr);

        if (endptr == dist_part.c_str()) {
          WARNF("distance file: non-numeric distance in line \"%s\"",
                line.c_str());
          ++skipped;
          continue;
        }

        /* ISS-012: strtod accepts "nan"/"inf"; the int bake below would be
           implementation-defined garbage for those. Skip non-finite values. */

        if (!std::isfinite(dval)) {
          WARNF("distance file: non-finite distance (nan/inf) in line \"%s\"; "
                "entry skipped",
                line.c_str());
          ++skipped;
          continue;
        }

        /* ISS-010: negative distances wrapped to huge unsigned values when
           baked; clamp to 0 with a warning. */

        if (dval < 0) {
          WARNF("distance file: negative distance in line \"%s\"; clamped "
                "to 0",
                line.c_str());
          dval = 0;
        }

        /* ISS-011: range-check the scaled value against the int bake before
           casting; clamp at INT_MAX on overflow. */

        double scaled = 100.0 * dval;

        if (scaled > (double)INT_MAX) {
          WARNF("distance file: distance in line \"%s\" overflows the baked "
                "int range (> %d after x100 scaling); clamped to INT_MAX",
                line.c_str(), INT_MAX);
          scaled = (double)INT_MAX;
        }

        int bb_dis = (int)scaled;

        bb_to_dis.emplace(bb_name, bb_dis);
        basic_blocks.push_back(bb_name);

      }
      cf.close();

      if (skipped)
        WARNF("distance file: skipped %u malformed/blank line(s).", skipped);

      /* KNOWN-ISSUES #18: a distance file that parses to zero usable
         entries must not pass silently. */
      if (bb_to_dis.empty())
        WARNF("distance file yielded no usable <bb>,<distance> entries; the "
              "instrumented binary will run without distance weighting "
              "(expected line format: '<file>:<line>,<number>').");

      if (getenv("AFLGO_DEBUG"))
        errs() << "[aflgo-pass] distance mode: loaded " << bb_to_dis.size()
               << " entries from " << DistancePath << "\n";

      is_aflgo = true;

    } else {
      FATAL("Unable to find %s.", DistancePath.c_str());
      return PreservedAnalyses::all();
    }

  } else {

    WARNF("Neither '-targets' nor '-distance' was given; falling back to "
          "plain AFL instrumentation (no directed-mode artifacts will be "
          "written).");

  }

  /* Show a banner */

  char be_quiet = 0;

  if (isatty(2) && !getenv("AFL_QUIET")) {

    if (is_aflgo || is_aflgo_preprocessing)
      SAYF(cCYA "aflgo-llvm-pass (yeah!) " cBRI AFLGO_VERSION cRST " (%s mode)\n",
           (is_aflgo_preprocessing ? "preprocessing" : "distance instrumentation"));
    else
      SAYF(cCYA "afl-llvm-pass " cBRI AFLGO_VERSION cRST " by <lszekeres@google.com>\n");


  } else be_quiet = 1;

  /* Decide instrumentation ratio */

  char* inst_ratio_str = getenv("AFL_INST_RATIO");
  unsigned int inst_ratio = 100;

  if (inst_ratio_str) {

    if (sscanf(inst_ratio_str, "%u", &inst_ratio) != 1 || !inst_ratio ||
        inst_ratio > 100)
      FATAL("Bad value of AFL_INST_RATIO (must be between 1 and 100)");

  }

  /* Default: Not selective */
  char* is_selective_str = getenv("AFLGO_SELECTIVE");
  unsigned int is_selective = 0;

  if (is_selective_str) {

    /* ISS-009: enforce the documented domain (0 or 1), mirroring the
       AFL_INST_RATIO / AFLGO_INST_RATIO checks below. sscanf("%u") also
       accepts negative input (which would wrap to a huge unsigned), so the
       leading '-' is rejected explicitly; the >1 domain check catches any
       other out-of-range parse as well. */

    if (*is_selective_str == '-')
      FATAL("Bad value of AFLGO_SELECTIVE (must be 0 or 1)");

    if (sscanf(is_selective_str, "%u", &is_selective) != 1 ||
        is_selective > 1)
      FATAL("Bad value of AFLGO_SELECTIVE (must be 0 or 1)");

  }

  char* dinst_ratio_str = getenv("AFLGO_INST_RATIO");
  unsigned int dinst_ratio = 100;

  if (dinst_ratio_str) {

    if (sscanf(dinst_ratio_str, "%u", &dinst_ratio) != 1 || !dinst_ratio ||
        dinst_ratio > 100)
      FATAL("Bad value of AFLGO_INST_RATIO (must be between 1 and 100)");

  }

  /* Instrument all the things! */

  int inst_blocks = 0;

  /* AFLGO_DEBUG=1 logging for distance mode: proves the distance file was
     consumed and shows the per-BB weights baked into the binary. Used by
     examples/directed-smoke.sh as target-directed evidence. */
  const bool dist_debug = getenv("AFLGO_DEBUG") != nullptr;
  unsigned annotated_blocks = 0;
  int min_dist = 0, max_dist = 0;

  if (is_aflgo_preprocessing) {

    /* Buffer this module's artifacts in memory and append each list once,
       under an exclusive lock, at the end of the pass (append_text_locked)
       so parallel `make -j` builds cannot interleave partial lines. */

    std::ostringstream bbnames, bbcalls, fnames, ftargets;

    /* Create the output directory (parents included, idempotent) and the
       dot-files subdirectory inside it. */
    std::string dotfiles(OutDir + "/dot-files");
    if (std::error_code EC = sys::fs::create_directories(OutDir)) {
      FATAL("Could not create directory %s: %s", OutDir.c_str(),
            EC.message().c_str());
    }
    if (std::error_code EC = sys::fs::create_directory(dotfiles)) {
      FATAL("Could not create directory %s: %s", dotfiles.c_str(),
            EC.message().c_str());
    }

    /* Emit this module's call graph; gen_distance_fast.py merges the
       per-module cg-*.dot files into callgraph.dot. */
    writeCallGraphDot(M, dotfiles);

    /* file:line identifier per basic block, for BBnames.txt and the CFG
       dot-files. Source of truth for the writer below. */
    std::map<BasicBlock *, std::string> BBNames;

    unsigned n_ftargets = 0;
    unsigned n_bb_named = 0;

    for (auto &F : M) {

      bool has_BBs = false;
      std::string funcName = F.getName().str();

      /* Black list of function names */
      if (isBlacklisted(&F)) {
        continue;
      }

      bool is_target = false;
      /* ISS-001: per-function BB sequence counter. Every BB consumes one
         index whether or not it ends up with a debug-info name, so the
         identifiers stay unique and identical between the preprocessing and
         the distance-instrumentation branch. */
      unsigned bb_idx = 0;

      for (auto &BB : F) {

        std::string bb_name("");
        std::string filename;
        unsigned line = 0;   /* ISS-030: defensive initializer */

        unsigned this_bb_idx = bb_idx++;

        for (auto &I : BB) {
          getDebugLoc(&I, filename, line);

          /* Don't worry about external libs */
          static const std::string Xlibs("/usr/");
          if (filename.empty() || line == 0 || !filename.compare(0, Xlibs.size(), Xlibs))
            continue;

          std::size_t found = filename.find_last_of("/\\");
          if (found != std::string::npos)
            filename = filename.substr(found + 1);

          if (bb_name.empty()) 
            /* ISS-001: "<file>:<line>.<idx>" - the per-function index keeps
               distinct BBs of one source line unique; the <file>:<line>
               prefix is preserved for target matching below. */
            bb_name = make_bb_name(filename, line, this_bb_idx);
          
          if (!is_target) {
            for (auto &target : targets) {
              std::size_t found = target.find_last_of("/\\");
              if (found != std::string::npos)
                target = target.substr(found + 1);

              std::size_t pos = target.find_last_of(":");
              std::string target_file = target.substr(0, pos);
              unsigned int target_line = atoi(target.substr(pos + 1).c_str());

              if (!target_file.compare(filename) && target_line == line)
                is_target = true;

            }
          }

          if (auto *c = dyn_cast<CallInst>(&I)) {

            std::size_t found = filename.find_last_of("/\\");
            if (found != std::string::npos)
              filename = filename.substr(found + 1);

            if (auto *CalledF = c->getCalledFunction()) {
              if (!isBlacklisted(CalledF))
                bbcalls << bb_name << "," << CalledF->getName().str() << "\n";
            }
          }
        }

        if (!bb_name.empty()) {

          /* Record the file:line identifier used by the distance calculator.
             setName() is kept for anything else that reads BB names, but its
             effect varies across LLVM releases, so the map is authoritative. */
          BB.setName(bb_name + ":");
          BBNames[&BB] = bb_name + ":";

          bbnames << BBNames[&BB] << "\n";
          ++n_bb_named;
          has_BBs = true;

#ifdef AFLGO_TRACING
          auto *TI = BB.getTerminator();
          IRBuilder<> Builder(TI);

          /* Version-portable tracing hooks (compile-verified on LLVM 18 and
             23). CreateGlobalStringPtr survives only through LLVM 18; under
             opaque pointers (the default on every supported major) the
             global string variable from CreateGlobalString is already a
             pointer to its first character. AFLGoI8PtrTy replaces
             Type::getInt8PtrTy, which neither target header tree declares. */
          Value *bbnameVal = Builder.CreateGlobalString(bb_name, "bb_name");
          Type *Args[] = {
              AFLGoI8PtrTy(M.getContext()) /* i8* (const char*) bb_name */
          };
          FunctionType *FTy =
              FunctionType::get(Type::getVoidTy(M.getContext()), Args, false);
          /* getOrInsertFunction(StringRef, FunctionType*) returns a
             FunctionCallee on every supported major (18 through 23). */
          FunctionCallee instrumented =
              M.getOrInsertFunction("llvm_profiling_call", FTy);
          Builder.CreateCall(instrumented, {bbnameVal});
#endif

        }
      }

      if (has_BBs) {
        /* Print CFG */
        std::string cfgFileName = dotfiles + "/cfg." + funcName + ".dot";
        std::error_code EC;
        raw_fd_ostream cfgFile(cfgFileName, EC, sys::fs::OF_None);
        if (!EC) {
          writeCfgDot(cfgFile, F, BBNames);
        }

        if (is_target) {
          ftargets << F.getName().str() << "\n";
          ++n_ftargets;
        }

        fnames << F.getName().str() << "\n";
      }
    }

    /* One locked append per list: safe under make -j. */

    append_text_locked(OutDir + "/BBnames.txt", bbnames.str());
    append_text_locked(OutDir + "/BBcalls.txt", bbcalls.str());
    append_text_locked(OutDir + "/Fnames.txt", fnames.str());
    append_text_locked(OutDir + "/Ftargets.txt", ftargets.str());

    if (n_bb_named == 0)
      WARNF("No basic-block names were generated (missing source debug info?): "
            "BBnames.txt will be empty and the distance step will have no "
            "nodes to weight; compile with -g so <file>:<line> identifiers "
            "can be resolved.");

    if (n_ftargets == 0)
      WARNF("No function matched the -targets entries: Ftargets.txt will be "
            "empty (check the '<file>:<line>' lines in %s).",
            TargetsPath.c_str());

  } else {
    /* Distance instrumentation */

    LLVMContext &C = M.getContext();
    IntegerType *Int8Ty  = IntegerType::getInt8Ty(C);
    IntegerType *Int32Ty = IntegerType::getInt32Ty(C);
    IntegerType *Int64Ty = IntegerType::getInt64Ty(C);

#ifdef __x86_64__
    IntegerType *LargestType = Int64Ty;
    ConstantInt *MapCntLoc = ConstantInt::get(LargestType, MAP_SIZE + 8);
#else
    IntegerType *LargestType = Int32Ty;
    ConstantInt *MapCntLoc = ConstantInt::get(LargestType, MAP_SIZE + 4);
#endif
    ConstantInt *MapDistLoc = ConstantInt::get(LargestType, MAP_SIZE);
    ConstantInt *One = ConstantInt::get(LargestType, 1);

    /* Get globals for the SHM region and the previous location. Note that
       __afl_prev_loc is thread-local.

       ISS-019: look up user-defined globals first. A translation unit that
       defines its own __afl_area_ptr / __afl_prev_loc must not get a second
       definition (linker: multiple definition + TLS mismatch); reuse the
       existing symbol when its shape matches what the pass needs, otherwise
       create pass-private storage under a distinct name. */

    GlobalVariable *AFLMapPtr = M.getNamedGlobal("__afl_area_ptr");

    if (!AFLMapPtr) {

      AFLMapPtr = new GlobalVariable(M, AFLGoI8PtrTy(C), false,
                                     GlobalValue::ExternalLinkage, 0, "__afl_area_ptr");

    } else if (AFLMapPtr->getValueType() != AFLGoI8PtrTy(C)) {

      WARNF("__afl_area_ptr in module '%s' is not an i8* pointer; "
            "instrumenting through a separate '__afl_area_ptr_aflgo' "
            "global instead.", M.getModuleIdentifier().c_str());

      AFLMapPtr = new GlobalVariable(M, AFLGoI8PtrTy(C), false,
                                     GlobalValue::ExternalLinkage, 0,
                                     "__afl_area_ptr_aflgo");

    }

    GlobalVariable *AFLPrevLoc = M.getNamedGlobal("__afl_prev_loc");

    if (!AFLPrevLoc) {

      AFLPrevLoc = new GlobalVariable(
          M, Int32Ty, false, GlobalValue::ExternalLinkage, 0, "__afl_prev_loc",
          0, GlobalVariable::GeneralDynamicTLSModel, 0, false);

    } else if (AFLPrevLoc->getValueType() != Int32Ty) {

      WARNF("__afl_prev_loc in module '%s' is not an i32; instrumenting "
            "through a separate '__afl_prev_loc_aflgo' global instead.",
            M.getModuleIdentifier().c_str());

      AFLPrevLoc = new GlobalVariable(
          M, Int32Ty, false, GlobalValue::ExternalLinkage, 0,
          "__afl_prev_loc_aflgo",
          0, GlobalVariable::GeneralDynamicTLSModel, 0, false);

    } else if (!AFLPrevLoc->isThreadLocal()) {

      /* Reuse the user's integer symbol but adopt the intended
         thread-local semantics for the instrumentation. */
      AFLPrevLoc->setThreadLocal(true);

    }

    for (auto &F : M) {

      int distance = -1;
      /* ISS-001: per-function BB sequence counter, mirroring the
         preprocessing branch so both modes derive identical identifiers. */
      unsigned bb_idx = 0;

      for (auto &BB : F) {

        distance = -1;
        std::string bb_name;
        unsigned this_bb_idx = bb_idx++;

        if (is_aflgo) {

          /* ISS-001: remember the identifiers of this BB's first
             debug-bearing instruction for the legacy bare-key fallback. */
          std::string bb_file;
          unsigned bb_line = 0;

          for (auto &I : BB) {
            std::string filename;
            unsigned line = 0;   /* ISS-030: defensive initializer */
            getDebugLoc(&I, filename, line);

            if (filename.empty() || line == 0)
              continue;
            std::size_t found = filename.find_last_of("/\\");
            if (found != std::string::npos)
              filename = filename.substr(found + 1);

            bb_file = filename;
            bb_line = line;
            /* ISS-001: "<file>:<line>.<idx>" per-function BB name, same
               scheme as the preprocessing branch. */
            bb_name = make_bb_name(filename, line, this_bb_idx);
            break;
          }

          if (!bb_name.empty()) {

            std::string bb_base = bb_file + ":" + std::to_string(bb_line);

            bool keyed_idx =
                find(basic_blocks.begin(), basic_blocks.end(), bb_name) !=
                basic_blocks.end();
            bool keyed_bare =
                find(basic_blocks.begin(), basic_blocks.end(), bb_base) !=
                basic_blocks.end();

            if (!keyed_idx && !keyed_bare) {

              if (is_selective)
                continue;

            } else {

              /* Find distance for BB, under whichever key form the distance
                 file uses: the indexed "<file>:<line>.<idx>" keys this pass
                 generates, or bare "<file>:<line>" keys from hand-written /
                 legacy distance files. */

              if (AFL_R(100) < dinst_ratio) {

                std::string match_key = keyed_idx ? bb_name : bb_base;
                std::map<std::string,int>::iterator it;
                for (it = bb_to_dis.begin(); it != bb_to_dis.end(); ++it)
                  if (it->first.compare(match_key) == 0)
                    distance = it->second;

              }
            }
          }
        }

        BasicBlock::iterator IP = BB.getFirstInsertionPt();
        IRBuilder<> IRB(&(*IP));

        if (AFL_R(100) >= inst_ratio) continue;

        /* Make up cur_loc */

        unsigned int cur_loc = AFL_R(MAP_SIZE);

        ConstantInt *CurLoc = ConstantInt::get(Int32Ty, cur_loc);

        /* Load prev_loc */

        LoadInst *PrevLoc = IRB.CreateLoad(Int32Ty, AFLPrevLoc);
        PrevLoc->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));
        Value *PrevLocCasted = IRB.CreateZExt(PrevLoc, IRB.getInt32Ty());

        /* Load SHM pointer */

        LoadInst *MapPtr = IRB.CreateLoad(AFLGoI8PtrTy(C), AFLMapPtr);
        MapPtr->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

        /* Typed GEP form: i8 base + index, same byte-offset semantics as the
           old single-index CreateGEP(MapPtr, idx). */

        Value *MapPtrIdx =
            IRB.CreateGEP(Int8Ty, MapPtr, {IRB.CreateXor(PrevLocCasted, CurLoc)});

        /* Update bitmap */

        LoadInst *Counter = IRB.CreateLoad(Int8Ty, MapPtrIdx);
        Counter->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));
        Value *Incr = IRB.CreateAdd(Counter, ConstantInt::get(Int8Ty, 1));
        IRB.CreateStore(Incr, MapPtrIdx)
           ->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

        /* Set prev_loc to cur_loc >> 1 */

        StoreInst *Store =
            IRB.CreateStore(ConstantInt::get(Int32Ty, cur_loc >> 1), AFLPrevLoc);
        Store->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

        if (distance >= 0) {

          ConstantInt *Distance =
              ConstantInt::get(LargestType, (unsigned) distance);

          /* Add distance to shm[MAPSIZE] */

          Value *MapDistPtr = IRB.CreateGEP(Int8Ty, MapPtr, {MapDistLoc});

          LoadInst *MapDist = IRB.CreateLoad(LargestType, MapDistPtr);
          MapDist->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

          Value *IncrDist = IRB.CreateAdd(MapDist, Distance);

          IRB.CreateStore(IncrDist,
                          IRB.CreateBitCast(MapDistPtr, AFLGoPtrTo(LargestType, C)))
              ->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

          /* Increase count at shm[MAPSIZE + (4 or 8)] */

          Value *MapCntPtr = IRB.CreateGEP(Int8Ty, MapPtr, {MapCntLoc});

          LoadInst *MapCnt = IRB.CreateLoad(LargestType, MapCntPtr);
          MapCnt->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

          Value *IncrCnt = IRB.CreateAdd(MapCnt, One);

          IRB.CreateStore(IncrCnt,
                          IRB.CreateBitCast(MapCntPtr, AFLGoPtrTo(LargestType, C)))
              ->setMetadata(M.getMDKindID("nosanitize"), MDNode::get(C, {}));

          if (dist_debug) {
            errs() << "[aflgo-pass] BB " << bb_name << " -> distance "
                   << distance << "\n";
            if (!annotated_blocks)
              min_dist = max_dist = distance;
            else {
              if (distance < min_dist) min_dist = distance;
              if (distance > max_dist) max_dist = distance;
            }
            annotated_blocks++;
          }

        }

        inst_blocks++;

      }
    }
  }

  if (is_aflgo && dist_debug) {
    errs() << "[aflgo-pass] module summary: instrumented " << inst_blocks
           << " BBs, distance-annotated " << annotated_blocks;
    if (annotated_blocks)
      errs() << " (min " << min_dist << ", max " << max_dist << ")";
    errs() << "\n";
  }

  /* Say something nice. */

  if (!is_aflgo_preprocessing && !be_quiet) {

    if (!inst_blocks) WARNF("No instrumentation targets found.");
    else OKF("Instrumented %u locations (%s mode, ratio %u%%, dist. ratio %u%%).",
             inst_blocks,
             getenv("AFL_HARDEN")
             ? "hardened"
             : ((getenv("AFL_USE_ASAN") || getenv("AFL_USE_MSAN"))
               ? "ASAN/MSAN" : "non-hardened"),
             inst_ratio, dinst_ratio);

  }

  /* The pass adds instrumentation code; force downstream passes to recompute
     their analyses. */

  return PreservedAnalyses::none();

  }

};

} // namespace

extern "C" ::llvm::PassPluginLibraryInfo LLVM_ATTRIBUTE_WEAK
llvmGetPassPluginInfo() {

  return {LLVM_PLUGIN_API_VERSION, "aflgo-pass", LLVM_VERSION_STRING,
          [](PassBuilder &PB) {

            /* Run at the start of every per-module pipeline. This covers all
               optimization levels (including -O0), replacing the old
               EP_EnabledOnOptLevel0 / EP_OptimizerLast registration. Running
               before optimization also keeps debug info close to the source,
               which helps the file:line target matching. */

            PB.registerPipelineStartEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {

                  MPM.addPass(AFLGoPass());

                });

          }};
}