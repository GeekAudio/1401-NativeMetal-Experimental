# Offline reproduction · 离线复现

只做源码检查、计算编译和静态链接。请使用独立可丢弃目录，不要部署、签名、加载或运行链接产物。下列命令不需要打开 GPU。始终从干净的 Git 克隆运行。公开版删除了机器绑定、实际收据及启动器，因此链接产物与原实验的哈希不同。

## 1. Source and expected outputs

From the repository root with Python 3.9 or newer, check the source manifest, both integer seeds, both triangles and all four 8×8 RGBA patterns. This step is platform independent.

```sh
python3 -B tests/native-metal-v1/fixture.py
```

On x86_64 macOS with Xcode, Metal tools 32023.883 and macOS SDK 26.5, the following also compiles the three Metal sources, checks the linked metallib and extracts its three AIR entries. It writes only ignored fixture outputs. A toolchain mismatch fails closed. Historical standalone AIR hashes are metadata only. Those temporary objects can contain source paths, so the portable check uses linked entries.

```sh
python3 -B tests/native-metal-v1/fixture.py --metal
```

## 2. External inputs

Keep these inputs in fresh directories outside this checkout. Do not point build recipes at an installed driver.

- [GeekAudio r13](https://github.com/GeekAudio/nvidia-macos-driver/tree/28037681da3f59ad98d42c9d94cee1f295d70c6c), tag `v3.4.1-geekaudio.13-stable`. Use [build/build_nvk.sh](https://github.com/GeekAudio/nvidia-macos-driver/blob/28037681da3f59ad98d42c9d94cee1f295d70c6c/build/build_nvk.sh) and its listed host tool requirements. That script replaces its own output subtrees. Supply a new output directory on every invocation.
- [Mesa](https://gitlab.freedesktop.org/mesa/mesa) at `fec8830e9c94b1d67f3d8469467d5529fb2978cd` and [NVIDIA OGKM 610.57.04](https://github.com/NVIDIA/open-gpu-kernel-modules/tree/610.57.04). Use the r13 `3.1` patch series without extra patches. Compare the resulting `source-inputs.txt` to [the ordered manifest](sources/mesa-inputs.txt). The Mesa build needs a matching LLVM / SPIRV translator for host build tools. The experimental AIR compiler itself constructs NIR directly.
- For the decoder, follow r13 `build/build_air_dis.sh` and `build/build_air_runtime.sh` with LLVM 21.1.8 sources, the corresponding cmake and third-party trees, CMake, Ninja and zstd. Keep `nvmtl-air-dis` next to its own `air-runtime/`. The decoder is a host tool. No driver or kext installation is involved.

## 3. M1 — offline compiler

Use an assertion-enabled copy of the patched Mesa build. The release recipe sets `-Db_ndebug=true`. In a disposable copy of the recipe use `-Db_ndebug=false` for the target Mesa setup and build the libraries listed in [build_backend.py](native/air/build_backend.py) before packaging. Do not reuse this tree for step 4. Set `AIR_ROOT` to that output directory, with `mesa/build/`, `ogkm/` and `source-inputs.txt` immediately below it. Set `AIR_DECODER` to the absolute path of the standalone decoder. Use a clean checkout because the handoff records the Git revision.

```sh
set -eu
umask 077
BATCH=$(mktemp -d)
cmp sources/mesa-inputs.txt "$AIR_ROOT/source-inputs.txt"
python3 -B native/air/build_backend.py --mesa-build "$AIR_ROOT/mesa/build" \
  --inputs "$AIR_ROOT/source-inputs.txt" --source native/air/backend.c \
  --output "$BATCH/bin/native-air-backend"
for stage in compute vertex fragment; do
  python3 -B tests/native-air/compile_fixture.py --stage "$stage" \
    --backend "$BATCH/bin/native-air-backend" --decoder "$AIR_DECODER" \
    --source-inputs "$AIR_ROOT/source-inputs.txt" --output "$BATCH/handoff"
done
shasum -a 256 "$BATCH/handoff/compute/code.bin"
```

The fixed `c_main` result is 240 bytes with SHA-256 `d0a8ce348f7bef4ae487e9a592a6d01b22d3f4a7d8ed1ef3aac21a000540efd0`. See [compiler details](native/air/README.md). The two graphics programs have offline evidence only.

The files in `reference/m1/` are excerpts for reviewing the historical bridge, separate from the build. They show upload identity and the guarded readback checks. They depend on internal NVK definitions, generated `sealed.inc` and `gold.h` and the original capture hook. This export deliberately excludes the machine-bound launcher, captured GPU data and private runtime patching. It cannot reproduce a physical run.

## 4. M2a — compile and inspect, never load

Set `WORK` to a separate directory with the r13 release build under `$WORK/deps/`. The builder expects `deps/mesa/build/src/nouveau/compiler/libnak_rs.a`, generated Mesa headers and `deps/ogkm/`. Use the original release compiler and Rust standard library. The Darwin loader audit deliberately rejects a different Rust archive member or call layout.

```sh
set -eu
umask 077
OUT=$(mktemp -d)
cmp sources/mesa-inputs.txt "$WORK/deps/source-inputs.txt"
python3 -I -B tests/native-m2a/nvkmd/build.py "$WORK" "$OUT/linked"
```

The script runs compiler and static inspection tools. It checks private symbols, the embedded disabled policy, libraries, and Rust Darwin version queries. It never opens the output bundle. The profile is generated with `submit=false` and an invalid reference receipt. Both the owner and transport require the closed policy and a nonzero matching endpoint. No device ID from the original boot is carried over. See the [source map](tests/native-m2a/nvkmd/owner/README.md).

## Provenance

This is a curated single-root export. Local source identifiers are provenance labels, not public Git refs. Integration snapshot `44c3d1eb06619bd74b709325f64fa6fc88d3b15b` includes the offline compiler and 0x0301 managed link. The separate bridge excerpts came from `7de07ed5d507895cbdfd17d749b7033d972e3be4`. The public fixture entry, source pins, generated profile and device rejection are adapted for offline use. No subsequent offscreen implementation, machine logs or local Git history are part of this export. For independent verification, run `shasum -a 256 -c SHA256SUMS` at the root before building.
