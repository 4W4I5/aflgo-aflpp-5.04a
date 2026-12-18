#!/bin/bash
# Convenience wrapper so `bash directed-smoke.sh` also works from the repo
# root. The real script lives in examples/ (the canonical path referenced by
# the Readme and build.sh); this forwards to it with the same arguments.
exec "$(cd "$(dirname "$0")" && pwd)/examples/directed-smoke.sh" "$@"
