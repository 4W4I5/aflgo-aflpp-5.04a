# Mirror plan -- Windows-side mirrors of this repository

Working plan referenced by `KNOWN-ISSUES.md` entry #6 (mirror clone quirk):
how to mirror/clone this repository between a Windows host and WSL without
tripping over UNC-path or line-ending quirks.

## Remote URL forms

- Prefer the modern UNC form from Windows git:
  `//wsl.localhost/Ubuntu-24.04/home/architect/aflgo`. The older
  `\\wsl$\...` path form can fail with "repository does not exist"
  depending on the git version.
- Inside WSL, use the plain POSIX path (`/home/architect/aflgo`) or a local
  clone; UNC handling only matters to Windows-side git.

## safe.directory

For UNC repos, git's `safe.directory` matching needs the `/.git` suffix in
addition to the plain path:

```bash
git config --global --add safe.directory "//wsl.localhost/Ubuntu-24.04/home/architect/aflgo"
git config --global --add safe.directory "//wsl.localhost/Ubuntu-24.04/home/architect/aflgo/.git"
```

## Line endings

`.gitattributes` pins LF for sources and markdown (`*.md text eol=lf`), so a
Windows-side checkout with `core.autocrlf=true` still yields LF working-tree
files that WSL bash can execute. After changing the attribute set,
renormalize once:

```bash
git add --renormalize '*.md'   # plus any other touched trees
```

## WSL interop notes for mirrored builds

- Prefer Linux ninja over a Windows ninja picked up from `/mnt/c/...`
  (CRLF shebangs break it; see `KNOWN-ISSUES.md` #16b).
- Run build/test commands through `wsl -e bash -lc '...'`; non-interactive
  shells must not rely on password prompts (`build.sh` probes sudo and
  degrades gracefully when none is usable).
