import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys

os.umask(0o077)
if len(sys.argv) != 3 or not all(Path(value).is_absolute() for value in sys.argv[1:]):
    sys.exit("usage: build.sh ABSOLUTE_EMPTY_OUT ABSOLUTE_M1_ROOT")

out, m1 = (Path(value).resolve(strict=True) for value in sys.argv[1:])
if not out.is_dir() or any(out.iterdir()):
    sys.exit("output must be an existing empty directory")
review = Path(__file__).resolve().parent
root = review.parents[3]
owner = root / "native/m2a/nvkmd/owner"
mesa = m1 / "deps/mesa"
ogkm = m1 / "deps/ogkm"
gen = out / "include"
gen.mkdir()
commands = (out / "commands.log").open("x")
env = dict(PATH="/usr/bin:/bin:/usr/sbin:/sbin", LC_ALL="C", HOME=str(out),
           TMPDIR=str(out), ZERO_AR_DATE="1", CLANG_MODULE_CACHE_PATH=str(out / "modules"))
deps = {}

def run(*args):
    cmd = list(map(str, args))
    print("+", shlex.join(cmd), file=commands, flush=True)
    result = subprocess.run(cmd, cwd=out, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, check=False)
    print(result.stdout, file=commands, flush=True)
    if result.returncode:
        sys.exit(result.stdout[-4000:] or f"{cmd[0]} returned {result.returncode}")
    return result.stdout.strip()

def pin(path, expected=None):
    p = Path(path).resolve(strict=True)
    digest = hashlib.sha256(p.read_bytes()).hexdigest()
    if expected and digest != expected:
        sys.exit(f"input hash mismatch: {p}")
    if deps.setdefault(str(p), digest) != digest:
        sys.exit(f"input changed during build: {p}")

for p in (review / "build.py", review / "build.sh", review / "M1.sha256",
          owner / "resources/prepare.py", owner / "queue/build.py", Path(sys.executable)):
    pin(p)
for line in (review / "M1.sha256").read_text().splitlines():
    digest, path = line.split(None, 1)
    if path.startswith(("deps/mesa/src/", "deps/ogkm/")) or path == "deps/mesa/VERSION":
        pin(m1 / path, digest)

tools = {name: Path(run("/usr/bin/xcrun", "--find", name)) for name in ("clang", "ld", "nm", "lipo")}
sdk = Path(run("/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"))
sdk_version = run("/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-version")
run("/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-build-version")
run(tools["clang"], "--version")
for p in tools.values():
    pin(p)

includes = [ogkm / "src/common/sdk/nvidia/inc", ogkm / "src/nvidia/arch/nvalloc/common/inc",
            ogkm / "src/nvidia/arch/nvalloc/unix/include", ogkm / "src/nvidia/inc/kernel",
            mesa / "src/nouveau/vulkan/nvkmd/nvrm"]
flags = ["-arch", "x86_64", "-mmacosx-version-min=15.0", "-isysroot", sdk, "-std=gnu11",
         "-O2", "-fvisibility=hidden", "-fno-lto", "-fno-modules", "-Werror",
         "-ffile-prefix-map=" + str(out) + "=/private-build", "-I", gen]
for include in includes:
    flags.extend(("-isystem", include))
run(sys.executable, "-I", "-B", owner / "resources/prepare.py", m1, gen)
objects = []
for f in ("transport/transport.c", "resources/resources.c", "owner.c"):
    obj = out / (Path(f).stem + ".part.o")
    dep = obj.with_suffix(".d")
    run(tools["clang"], *flags, "-MD", "-MF", dep, "-MT", "owner_part", "-c", owner / f, "-o", obj)
    for p in shlex.split(dep.read_text().replace("\\\n", " ").split(":", 1)[1]):
        pin(out / p)
    objects.append(obj)
queue_dir = out / "queue"
queue_dir.mkdir()
run(sys.executable, "-I", "-B", owner / "queue/build.py", queue_dir, m1)
objects.append(queue_dir / "queue.o")
for path, expected in json.loads((queue_dir / "inputs.json").read_text()).items():
    pin(path, expected)

partial = out / "linked.partial"
run(tools["ld"], "-r", "-arch", "x86_64", "-keep_private_externs", "-syslibroot", sdk,
    "-platform_version", "macos", "15.0", sdk_version, "-o", partial, *objects)
if run(tools["lipo"], "-archs", partial) != "x86_64":
    sys.exit("unexpected owner architecture")
imports = run(tools["nm"], "-uj", partial).splitlines()
exports = set(run(tools["nm"], "-gjU", partial).splitlines())
required = {"_nm3_open", "_nm3_exec_sync", "_nm3_freeze_and_close"}
if not required <= exports:
    sys.exit("missing owner entry")
for name in imports:
    if name == "_nm3_policy":
        continue
    if re.search(r"^_(?:nm3|nm2a|vk|nvk|dlopen|dlsym|nvRmApi|nm_rm_|ga102_|nak_|SPIRV)", name, re.I):
        sys.exit("unexpected unresolved provider or API: " + name)
(out / "imports.txt").write_text("\n".join(imports) + "\n")
(out / "dependencies.json").write_text(json.dumps(deps, indent=2, sort_keys=True) + "\n")
partial.rename(out / "owner.o")
print("Compiled owner.o for x86_64. Static inspection only.")
