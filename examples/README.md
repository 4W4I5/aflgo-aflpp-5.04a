# Examples

openssl-CVE-2014-0160.sh is a worked reference: directed AFLGo fuzzing of the
Heartbleed bug in OpenSSL 1.0.1f. It shows the pipeline shape to copy for your
own target:

1. Shallow clone of the release tag.
2. Two-pass instrumented build (AFLGO wrapper, ASan + LTO).
3. Target snap: nearest instrumented node at or before the vulnerable line.
4. Distance stage (parallel workers, quiet output).
5. Multi-record harness driven straight from fuzz input bytes.
6. N parallel fuzz instances; default rule nproc-4, each with its own out dir
   and log.

Run it with:  AFLGO=/path/to/aflgo bash ./openssl-CVE-2014-0160.sh

Knobs (environment variables):
  AFLGO_FUZZ_JOBS  parallel fuzz instances, default nproc-4 with a min of 1
  AFLGO_DIST_JOBS  distance-stage workers, default nproc

To fuzz your own target, copy the script and change four things: the clone URL
and tag, the target file and line detection, the harness source, and the seed
corpus. Build prerequisites for the vendored AFL++ backend and the distance
tools are described in the repo docs.
