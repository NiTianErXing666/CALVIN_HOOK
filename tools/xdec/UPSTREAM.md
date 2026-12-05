# Vendored xdec

- Upstream: https://github.com/zhuzhu-Top/xdec
- Commit:  855dfeeccd018a3c6b8ed727216d4c6ac44fd016
- Vendored: 2026-12-05, source tree only (no `.git`, no `build/`).
- Excluded: `samples/sgmain` (81 MB) and `samples/nsign` (1.9 MB), large real-world
  binaries used by upstream's sample harness. `samples/rqt` is kept because the
  devirtualization docs reference it.

Local change (in `patches/0001-observe-engine.patch`): `xdec observe` accepts
`--engine <tracedb-dir>`, so trace-guided lifting resolves indirect dispatchers
before dumping IL. Applied in `src/tools/cli/cmd_pipeline.cpp`.

## Build

```bash
bash build.sh          # writes build/bin/{xdec, xdec.cpython-*.so}
```

Requires CMake >= 3.22, Ninja, a C++20 compiler and pybind11
(`pip install pybind11`; the script finds its CMake dir automatically).

## Re-vendor / update

```bash
git clone https://github.com/zhuzhu-Top/xdec.git /tmp/xdec
git -C /tmp/xdec checkout <new-commit>
rsync -a --exclude=.git --exclude=build \
      --exclude='samples/sgmain' --exclude='samples/nsign' \
      /tmp/xdec/ tools/xdec/
git -C /tmp/xdec apply --check tools/xdec/patches/0001-observe-engine.patch  # or rebase it
```
