#!/bin/sh
set -eu
umask 077
export PATH=/usr/bin:/bin
unset CDPATH

die() {
    echo "$*" >&2
    exit 1
}

[ "$#" -eq 2 ] || die "usage: build.sh ABSOLUTE_EMPTY_OUTPUT_DIRECTORY ABSOLUTE_M1_ROOT"
for directory do
    case "$directory" in /*) ;; *) die "expected an absolute directory: $directory" ;; esac
    [ -d "$directory" ] || die "missing directory: $directory"
done
out=$(cd -P "$1" && pwd -P)
m1=$(cd -P "$2" && pwd -P)
here=$(cd -P "$(dirname "$0")" && pwd -P)
inc="$m1/deps/ogkm/src/common/sdk/nvidia/inc"
[ -d "$inc" ] || die "missing M1 OGKM SDK include directory"
case "$out/" in "$m1/"*) die "M1 root is read-only" ;; esac
cd "$out"
check_empty() {
    for item in ./* ./.[!.]* ./..?*; do
        [ "$item" = "$1" ] && continue
        [ ! -e "$item" ] && [ ! -L "$item" ] || die "output directory must be empty"
    done
}
check_empty ""
/bin/mkdir .image-build
trap '/bin/rmdir .image-build' EXIT
check_empty ./.image-build

clean() {
    /usr/bin/env -i PATH="$PATH" LC_ALL=C HOME="$out" TMPDIR="$out" "$@"
}

cc=$(clean /usr/bin/xcrun --no-cache --sdk macosx --find clang)
sdk=$(clean /usr/bin/xcrun --no-cache --sdk macosx --show-sdk-path)
set -- "$cc" -arch x86_64 -mmacosx-version-min=15.0 -isysroot "$sdk" -std=c11 \
    -O2 -fno-modules -fvisibility=hidden -Wall -Wextra -Werror \
    -I "$inc" -MD -MT image.o -MF image.d -c "$here/image.c" -o image.partial.o
clean "$@"
clean /usr/bin/python3 -I -B - "$here" "$inc" "$sdk" "$@" <<'PY'
import hashlib
import json
from pathlib import Path
import shlex
import sys

here, inc, sdk, *argv = sys.argv[1:]
out = Path.cwd()
depfile = (out / "image.d").read_text().replace("\\\n", " ")
target, deps = depfile.split(":", 1)
if target != "image.o":
    raise ValueError("unexpected dependency target")
inputs = {Path(path.replace("$$", "$")).resolve(strict=True) for path in shlex.split(deps)}
inputs.update((Path(here) / "build.sh", Path(argv[0]).resolve(strict=True), Path(sdk) / "SDKSettings.json"))
ogkm_inputs = []
with (out / "inputs.sha256").open("x") as record:
    for path in sorted(inputs):
        checksum = hashlib.sha256()
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                checksum.update(block)
        print(f"{checksum.hexdigest()}  {path}", file=record)
        if Path(inc) in path.parents:
            ogkm_inputs.append(f"{checksum.hexdigest()}  {path.relative_to(inc)}\n")
manifest = "".join(ogkm_inputs)
if hashlib.sha256(manifest.encode()).hexdigest() != "343e7eae3aefcbef35f2665d1f5f227954b29c67f9cd6d3f2a42918ec7ac6851":
    raise ValueError("unexpected M1 OGKM header dependencies")
(out / "ogkm-inputs.sha256").write_text(manifest)
with (out / "command.json").open("x") as record:
    json.dump(dict(cwd=str(out), argv=argv, rename=["image.partial.o", "image.o"],
                   env=dict(PATH="/usr/bin:/bin", LC_ALL="C", HOME=str(out), TMPDIR=str(out))),
              record, indent=2)
    record.write("\n")
PY
/bin/mv image.partial.o image.o
