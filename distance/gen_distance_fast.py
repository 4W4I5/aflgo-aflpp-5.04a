#!/usr/bin/env python3
"""
Compute call-graph and basic-block distances for AFLGo, similarly to
gen_distance_orig.sh, but without the legacy 'opt -dot-callgraph' step:

  * The instrumentation pass (aflgo-pass.so) writes, per translation unit:
      dot-files/cfg.<func>.dot   control-flow graphs
      dot-files/cg-<mod>.dot     call graphs (direct calls)
      BBnames.txt / BBcalls.txt / Fnames.txt / Ftargets.txt
  * This script merges the per-module call graphs into callgraph.dot and
    runs distance.bin (or distance.py with -p) over it and every CFG.

Usage:
  gen_distance_fast.py <temporary-directory> [-p]

<temporary-directory> is the -outdir used by the preprocessing build; it
must already contain dot-files/, BBnames.txt, BBcalls.txt, Fnames.txt,
Ftargets.txt and BBtargets.txt. The old <binaries-directory> and
<fuzzer-name> arguments are gone: call graphs now come from the pass,
not from LTO bitcode.
"""
import argparse
import multiprocessing as mp
import sys
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

STEP = 0
STATE_FN = "state-fast"
DOT_DIR_NAME = "dot-files"
CALLGRAPH_NAME = "callgraph.dot"
PROJ_ROOT = Path(__file__).resolve().parent.parent
DIST_BIN = PROJ_ROOT / "distance/distance_calculator/distance.bin"
DIST_PY = PROJ_ROOT / "distance/distance_calculator/distance.py"


def next_step(args):
    global STEP
    STEP += 1
    fn = args.temporary_directory / STATE_FN
    with fn.open("w") as f:
        print(STEP, file=f)


def get_resume(args):
    fn = args.temporary_directory / STATE_FN
    r = 0
    try:
        txt = fn.read_text()
    except FileNotFoundError:
        pass
    else:
        try:
            r = int(txt)
        except ValueError:
            # ISS-018: a corrupt state file must not crash the resume path
            # with a raw traceback; warn and restart from step 0.
            print(f"[!] WARNING: {fn} does not contain an integer step "
                  f"({txt.strip()!r}); restarting from step 0",
                  file=sys.stderr)
    return r


def abort(args):
    print(f"Failed in step {STEP}", file=sys.stderr)
    log_p = args.temporary_directory / f"step{STEP}.log"
    print(f"Check {log_p} for more information", file=sys.stderr)
    sys.exit(1)


def merge_callgraph_files(dots, outfilepath):
    """Union of the name-based cg-*.dot files written by the pass.

    All input files share one format: 'digraph "Call graph"' with quoted
    node names ('"foo" [label="{foo}", ...];') and edges ('"a" -> "b";').
    A textual union keeps this step dependency-free (no networkx/pydot)."""
    nodes, edges = set(), set()

    for dot in dots:
        for line in dot.read_text().splitlines():
            s = line.strip()
            # ISS-031: attribute-style lines (e.g. the graph-level
            # label="Call graph") are not node/edge records; skip them so
            # they do not land in the nodes bucket.
            if (not s or s.startswith("digraph") or s in ("{", "}")
                    or s.startswith("label=")):
                continue
            (edges if "->" in s else nodes).add(s)

    with outfilepath.open("w") as f:
        # The graph-level label attribute is how distance.bin detects a call
        # graph (it maps that attribute to boost's graph_name property).
        f.write('digraph "Call graph"\n{\n')
        f.write('label="Call graph"\n')
        for n in sorted(nodes):
            f.write("  " + n + "\n")
        for e in sorted(edges):
            f.write("  " + e + "\n")
        f.write("}\n")


def construct_callgraph(args):
    print(f"({STEP}) Constructing merged call graph..")
    dot_files = args.temporary_directory / DOT_DIR_NAME
    callgraph_out = dot_files / CALLGRAPH_NAME

    cg_dots = sorted(dot_files.glob("cg-*.dot"))

    if not cg_dots:
        print(f"No call-graph files (cg-*.dot) found in {dot_files}. Did the "
              "preprocessing build run with -targets=... -outdir=... and a "
              "recent aflgo-pass.so?", file=sys.stderr)
        abort(args)

    merge_callgraph_files(cg_dots, callgraph_out)
    print(f"({STEP}) Merged {len(cg_dots)} call graph file(s) into "
          f"{CALLGRAPH_NAME}.")
    next_step(args)


def exec_distance_prog(dot, targets, out, names, cg_distance=None,
                       cg_callsites=None, py_version=False):
    """
    Args:
        dot: Path to dot-file representing the graph.
        targets: Path to file specifying Target nodes.
        out: Path to output file containing distance for each node.
        names: Path to file containing name for each node.
        cg_distance: Path to file containing call-graph distance.
        cg_callsites: Path to file containing mapping between basic blocks and
            called functions.
        py_version: If true, the python version is used.
    """
    prog = DIST_BIN if not py_version else DIST_PY
    cmd = [prog,
           "-d", dot,
           "-t", targets,
           "-o", out,
           "-n", names]
    if cg_distance is not None and cg_callsites is not None:
        cmd.extend(["-c", cg_distance,
                    "-s", cg_callsites])
    pipe = subprocess.PIPE
    r = subprocess.run(cmd, stdout=pipe, stderr=pipe, check=True)
    return r


def merge_distance_files(cfg_cg_path, output):
    with output.open("w") as f:
        for dist in cfg_cg_path.glob("*.distances.txt"):
            with dist.open("r") as df:
                f.write(df.read())


def calculating_distances(args):
    dot_files = args.temporary_directory / DOT_DIR_NAME
    bbcalls = args.temporary_directory / "BBcalls.txt"
    bbnames = args.temporary_directory / "BBnames.txt"
    fnames = args.temporary_directory / "Fnames.txt"
    bbtargets = args.temporary_directory / "BBtargets.txt"
    ftargets = args.temporary_directory / "Ftargets.txt"
    callgraph = dot_files / CALLGRAPH_NAME
    callgraph_distance = args.temporary_directory / "callgraph.distance.txt"

    if STEP == 1:
        print(f"({STEP}) Computing distance for callgraph")
        log_p = args.temporary_directory / f"step{STEP}.log"
        try:
            r = exec_distance_prog(
                    callgraph,
                    ftargets,
                    callgraph_distance,
                    fnames,
                    py_version=args.python_only)
        except subprocess.CalledProcessError as err:
            with log_p.open("w") as f:
                f.write(err.stderr.decode())
            abort(args)
        if not callgraph_distance.exists() or callgraph_distance.stat().st_size == 0:
            print(f"[!] WARNING: distance.bin produced no usable call-graph "
                  f"distances (output empty or missing); see {log_p}",
                  file=sys.stderr)
            with log_p.open("w") as f:
                f.write(r.stdout.decode())
                f.write(r.stderr.decode())
            abort(args)
        next_step(args)

    with callgraph.open("r") as f:
        callgraph_dot = f.read()

    # Helper
    def calculate_cfg_distance_from_file(cfg: Path):
        if cfg.stat().st_size == 0: return
        # ISS-004: strip the known "cfg." prefix and ".dot" suffix instead of
        # split('.')[-2], which truncated dotted function names (e.g.
        # cfg.alpha.beta.dot -> "alpha.beta", not just "beta").
        base = cfg.name
        if base.startswith("cfg."):
            base = base[len("cfg."):]
        if base.endswith(".dot"):
            base = base[:-len(".dot")]
        name = base or cfg.stem
        if name not in callgraph_dot:
            # ISS-004: a CFG whose function is absent from the merged call
            # graph used to be dropped silently; say so.
            print(f"[!] WARNING: CFG '{cfg.name}': function '{name}' not "
                  f"found in the merged call graph; skipping its distance "
                  f"computation", file=sys.stderr)
            return
        outname = name + ".distances.txt"
        outpath = cfg.parent / outname
        exec_distance_prog(
                cfg,
                bbtargets,
                outpath,
                bbnames,
                callgraph_distance,
                bbcalls,
                py_version=args.python_only)
    print(f"({STEP}) Computing distance for control-flow graphs (this might "
          "take a while)")
    with ThreadPoolExecutor(max_workers=mp.cpu_count()) as executor:
        results = executor.map(calculate_cfg_distance_from_file,
                               dot_files.glob("cfg.*.dot"))

    try:
        for r in results: pass  # forward Exceptions
    except subprocess.CalledProcessError as err:
        log_p = args.temporary_directory / f"step{STEP}.log"
        with log_p.open("w") as f:
            f.write(err.stderr.decode())
        abort(args)

    print(f"({STEP}) Done computing distance for CFG")
    dist_cfg = args.temporary_directory / "distance.cfg.txt"
    merge_distance_files(dot_files, dist_cfg)

    # KNOWN-ISSUES #18: an empty result must not pass silently with RC=0.
    if not dist_cfg.exists() or dist_cfg.stat().st_size == 0:
        print("[!] WARNING: the distance step produced zero usable entries "
              "(distance.cfg.txt is empty). Check that BBtargets.txt / "
              "BBnames.txt list valid <file>:<line> names and that "
              "dot-files/ contains cfg.*.dot graphs.", file=sys.stderr)
        sys.exit(1)

    n_dist_files = len(list(dot_files.glob("*.distances.txt")))
    n_entries = sum(1 for ln in dist_cfg.open() if ln.strip())
    print(f"[+] distance summary: {n_entries} entry(ies) in "
          f"distance.cfg.txt, merged from {n_dist_files} CFG distance file(s)")
    next_step(args)


def done(args):
    fn = args.temporary_directory / STATE_FN
    fn.unlink()
    tmp = args.temporary_directory.resolve()
    print(f"""
----------[DONE]----------

Now, you may wish to compile your sources with
CC=\"{PROJ_ROOT}/instrument/aflgo-clang\"
CXX=\"{PROJ_ROOT}/instrument/aflgo-clang++\"
CFLAGS=\"$CFLAGS -distance={tmp}/distance.cfg.txt\"
CXXFLAGS=\"$CXXFLAGS -distance={tmp}/distance.cfg.txt\"

--------------------------
""")


# -- Argparse --
def is_path_to_dir(path):
    """Returns Path object when path is an existing directory"""
    p = Path(path)
    if not p.exists():
        raise argparse.ArgumentTypeError("path doesn't exist")
    if not p.is_dir():
        raise argparse.ArgumentTypeError("not a directory")
    return p
# ----


def main():
    global STEP
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("temporary_directory", metavar="temporary-directory",
                        type=is_path_to_dir,
                        help="Directory with the dot files and target lists "
                             "written by the preprocessing build (the "
                             "-outdir of aflgo-clang).")
    parser.add_argument("-p", "--python-only",
                        action="store_true",
                        default=False,
                        help="Use distance.py instead of distance.bin "
                             "(needs networkx + pydot).")
    args = parser.parse_args()

    # Additional sanity checks
    dot_files = args.temporary_directory / DOT_DIR_NAME
    if not dot_files.is_dir():
        parser.error(f"No {DOT_DIR_NAME}/ directory in "
                     f"{args.temporary_directory}. Run the preprocessing "
                     "build first.")

    for required in ("BBnames.txt", "Fnames.txt", "Ftargets.txt",
                     "BBtargets.txt", "BBcalls.txt"):
        if not (args.temporary_directory / required).exists():
            print(f"[!] Missing {required} in {args.temporary_directory}",
                  file=sys.stderr)

    calc = DIST_PY if args.python_only else DIST_BIN
    if not calc.exists():
        parser.error(
            f"Distance calculator not found: {calc}. "
            + ("Build it with 'cmake . && cmake --build .' in "
               "distance/distance_calculator (needs Boost)."
               if not args.python_only else
               "Install networkx and pydot, or build distance.bin instead."))
    print(f"[*] Distance calculator: {calc}")

    STEP = get_resume(args)
    if not STEP:
        construct_callgraph(args)
    calculating_distances(args)
    done(args)


if __name__ == '__main__':
    main()