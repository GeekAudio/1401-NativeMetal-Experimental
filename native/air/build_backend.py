#!/usr/bin/env python3

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

MESA = "fec8830e9c94b1d67f3d8469467d5529fb2978cd"
PATCHSET = "131292b9e1768857ed3ed2cd94f14175e1d422521effc8d9601883cf1f5a5d8b"
ARCHIVES = (
    "src/nouveau/compiler/libnak.a", "src/nouveau/compiler/libnak_rs.a",
    "src/compiler/rust/libcompiler_bindings.a", "src/compiler/rust/libcompiler_c_helpers.a",
    "src/nouveau/headers/libnvidia_headers_c.a", "src/compiler/nir/libnir.a",
    "src/compiler/libcompiler.a", "src/util/libmesa_util.a",
    "src/util/libmesa_util_clflush.a", "src/util/libmesa_util_clflushopt.a",
    "src/util/libmesa_util_simd.a", "src/util/blake3/libblake3.a",
    "src/c11/impl/libmesa_util_c11.a",
)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compile_flags(build, unit="nak_nir.c"):
    commands = json.loads((build / "compile_commands.json").read_text())
    command = next(entry for entry in commands if entry["file"].endswith("/" + unit))
    args = shlex.split(command["command"])
    if any(arg.startswith("-DNDEBUG") for arg in args):
        raise ValueError("r13 NIR validation requires an assertion-enabled build")
    return args[:args.index("-MD")]


def build_backend(build, inputs, source, output):
    if (inputs.parent != build.parent.parent or digest(inputs) != PATCHSET
            or inputs.read_text().splitlines()[0] != MESA):
        raise ValueError("unexpected r13 release source-inputs.txt")
    source_hash = digest(source)
    output.parent.mkdir(parents=True, exist_ok=True)
    logpath = output.parent / "backend-build.log"
    receipt = output.parent / "backend-build.json"
    if any(path.exists() for path in (output, logpath, receipt)):
        raise ValueError("use a fresh output directory")
    environment = dict(os.environ, TMPDIR=str(output.parent), PYTHONDONTWRITEBYTECODE="1",
                       CLANG_MODULE_CACHE_PATH=str(output.parent / "clang-cache"))
    environment.pop("NIR_DEBUG", None)
    environment.pop("NAK_DEBUG", None)

    with logpath.open("x") as log:
        def run(args, check=True):
            args = [str(arg) for arg in args]
            print(shlex.join(args), file=log, flush=True)
            proc = subprocess.run(args, cwd=build, env=environment, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT)
            log.write(proc.stdout.decode(errors="replace"))
            log.flush()
            if check:
                proc.check_returncode()
            return proc

        flags = compile_flags(build)
        archives = [build / name for name in ARCHIVES]
        archive_hashes = {name: digest(path) for name, path in zip(ARCHIVES, archives)}
        layout = Path(__file__).with_name("build_backend_layout.c").resolve()
        layout_object = output.parent / "nak-constant-layout.o"
        run([*compile_flags(build, "nvk_shader.c"), "-c", layout, "-o", layout_object])

        def link_binary(src, exe):
            obj = exe.with_suffix(".o")
            run([*flags, "-c", src, "-o", obj])
            run(["clang++", "-arch", "x86_64", "-mmacosx-version-min=15.0", obj, layout_object, *archives,
                 "-Wl,-dead_strip", "-Wl,-dead_strip_dylibs", "-Xlinker", "-map", "-Xlinker",
                 exe.with_suffix(".map"), "-lz", "-lcompression", "-framework", "CoreFoundation",
                 "-o", exe])

        probe_source = Path(__file__).with_name("build_backend_validator.c").resolve()
        probe = output.parent / "validator-check"
        link_binary(probe_source, probe)
        run([probe])
        invalid = run([probe, "invalid-subgroup"], check=False)
        if invalid.returncode != 73 or b"NIR validation failed invalid-subgroup" not in invalid.stdout:
            raise ValueError("the live validator did not reject the invalid subgroup size")

        link_binary(source, output)
        symbols = run(["nm", "-U", output]).stdout.decode().splitlines()
        names = {row.split()[-1] for row in symbols if row.split()}
        if not {"_nir_validate_shader", "_nak_compile_shader"} <= names:
            raise ValueError("backend missing NIR validator or NAK compiler")
        linked = "\n".join(run(["otool", "-L", output]).stdout.decode().splitlines()[1:])
        if any(x in linked.lower() for x in ("vulkan", "spirv", "nvmtl_translate")):
            raise ValueError("compatibility dependency present")
        if any(n.startswith(("_spirv_to_nir", "_vkQueueSubmit", "_vkCreateInstance", "_nvmtl_translate"))
               for n in names):
            raise ValueError("compatibility entry in backend image")
        version = run([flags[0], "--version"]).stdout.decode().splitlines()[0]

    if digest(source) != source_hash:
        raise ValueError("backend source changed during the build")
    record = dict(mesa_commit=MESA, patchset_sha256=PATCHSET, backend_sha256=digest(output),
                  backend_source_sha256=source_hash, assertions=True,
                  validator="positive and invalid-subgroup controls", validator_sha256=digest(probe),
                  validator_source_sha256=digest(probe_source), validator_negative_status=invalid.returncode,
                  layout_source_sha256=digest(layout), layout_object_sha256=digest(layout_object),
                  compiler=version, archive_sha256=archive_hashes, link_map_sha256=digest(output.with_suffix(".map")),
                  compile_commands_sha256=digest(build / "compile_commands.json"),
                  build_log_sha256=digest(logpath))
    receipt.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    print(receipt)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Link the native backend against assertion-enabled r13 Mesa")
    for name in ("mesa-build", "inputs", "source", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    a = parser.parse_args()
    try:
        build_backend(a.mesa_build.resolve(), a.inputs.resolve(), a.source.resolve(), a.output.resolve())
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
