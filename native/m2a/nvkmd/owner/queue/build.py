import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys


HERE = Path(__file__).resolve().parent
CTX = "src/nouveau/vulkan/nvkmd/nvrm/nvkmd_nvrm_ctx.c"
CTX_SHA256 = "30bdfa968add942ca56f1461730088c8e7e3263acd9dc9d7cd625c1e0f536304"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def generate(mesa, out):
    source = mesa / CTX
    if digest(source) != CTX_SHA256:
        raise ValueError("different M1 NVRM context source")
    lines = source.read_text().splitlines(keepends=True)

    def part(first, last):
        return "".join(lines[first - 1:last])

    def replace(text, old, new):
        if text.count(old) != 1:
            raise ValueError(f"unexpected occurrence: {old}")
        return text.replace(old, new)

    def write(name, value):
        with (out / name).open("x") as file:
            file.write(part(1, 4))
            file.write(value)

    entry = part(670, 683)
    entry = replace(entry, "struct nvkmd_nvrm_exec_ctx", "struct nm3q_queue")
    entry = replace(entry, "struct nvkmd_ctx_exec", "struct nm3q_segment")
    entry = replace(entry, "ctx->gpFifo->map", "ctx->fifo->cpu")
    write("m1_packets.inc", entry + part(694, 696) + "    const int tail = 2;\n" +
          part(707, 725) + part(727, 745))

    params = part(792, 800)
    params = replace(params, "nvkmd_nvrm_mem(ctx->notifier)->hMemoryPhys", "q->notifier->phys")
    params = replace(params, "ctx->notifier->size_B", "q->notifier->span")
    params += part(841, 841) + part(844, 845)
    params = params.replace("pdev->hVaSpace", "profile->hVaSpace")
    write("m1_resources.inc", params)

    chan = part(874, 884)
    for old, new in [
        ("ctx->hCtxDma", "q->object[DMA]"),
        ("ctx->gpFifo->va->addr", "q->fifo->va"),
        ("(ctx->hCtxShare || ctx->ceOnly) ? DRF_DEF(OS04, _FLAGS, _PRIVILEGED_CHANNEL, _TRUE) : 0",
         "DRF_DEF(OS04, _FLAGS, _PRIVILEGED_CHANNEL, _TRUE)"),
        ("ctx->hCtxShare ? 0 : pdev->hVaSpace", "0"),
        ("ctx->hCtxShare", "q->object[SHARE]"),
        ("nvkmd_nvrm_mem(ctx->userD)->hMemoryPhys", "q->userd->phys"),
    ]:
        chan = replace(chan, old, new)
    write("m1_channel.inc", chan + part(900, 900) + part(907, 907) + part(910, 912))

    children = part(937, 938) + part(958, 961)
    fields = re.findall(r"nvRmApiAlloc\(&rm, ctx->hChannel, &ctx->subchannels\.(\w+),\s*"
                        r"pdev->base.dev_info\.(\w+),\s*(NULL|ctx->ceOnly && ceByChip \? &ceAsync : NULL)\)",
                        children)
    selected = {
        ("hCopy", "cls_copy"): ("COPY", "profile->copy_class"),
        ("hEng2d", "cls_eng2d"): ("TWOD", "FERMI_TWOD_A"),
        ("hEng3d", "cls_eng3d"): ("THREED", "AMPERE_B"),
        ("hM2mf", "cls_m2mf"): ("M2MF", "KEPLER_INLINE_TO_MEMORY_B"),
        ("hCompute", "cls_compute"): ("COMPUTE", "profile->compute_class"),
    }
    if [(handle, cls) for handle, cls, _ in fields] != list(selected):
        raise ValueError("M1 GR children changed")
    calls = [f"open_object(q, {slot}, channel, {cls}, NULL)" for slot, cls in selected.values()]
    write("m1_children.inc", "    return " + " &&\n           ".join(calls) + ";\n")

    tail = part(1153, 1161)
    for old, new in [
        ("ctx->sem->va->addr", "ctx->sem->va"),
        ("nvrm_ctx_emits_completion_event(ctx)", "false"),
        ("struct nvkmd_ctx_exec", "struct nm3q_segment"),
        ("ctx->cmdBuf->va->addr", "ctx->tail->va"),
        ("ctx->cmdBuf->map", "ctx->tail->cpu"),
        ("   write_gp_fifo_entry(ctx, &seg);",
         "   if (seg.size_B != 22 * sizeof(uint32_t)) return false;\n"
         "   write_gp_fifo_entry(ctx, &seg);\n"
         "   if (!entry_matches(ctx, before, app) || !entry_matches(ctx, before + 1, &seg) ||\n"
         "       ctx->gpPut != before + 2 || !before_put(ctx, before)) return false;\n"
         "   __atomic_thread_fence(__ATOMIC_SEQ_CST);"),
    ]:
        tail = replace(tail, old, new)
    tail += "   p->put_touched = true;\n   p->put_after = ctx->gpPut;\n" \
            "   p->slots = ctx->gpPut - before;\n" + part(1163, 1163)
    tail += "   p->readback = read_put(ctx);\n" \
            "   if (p->readback != ctx->gpPut || !healthy(ctx)) return false;\n"
    tail += part(1170, 1171).replace("pdev->usermodeMap.address", "ctx->profile->usermode")
    tail = replace(tail, "submitTokenNotifier->info32", "ctx->token")
    write("m1_publish.inc", tail)


def main():
    if len(sys.argv) != 3:
        raise ValueError("usage: build.py PRIVATE_OUTPUT_DIRECTORY M1_SOURCE_ROOT")
    out, m1 = (Path(a).resolve(strict=True) for a in sys.argv[1:])
    if not out.is_dir() or any(out.iterdir()):
        raise ValueError("queue output must be an empty directory")
    mesa = m1 / "deps/mesa"
    ogkm = m1 / "deps/ogkm"
    generate(mesa, out)
    flags = ["-arch", "x86_64", "-mmacosx-version-min=15.0", "-std=gnu11", "-O2", "-DNDEBUG",
             "-DNVTYPES_USE_STDINT=1", "-DHAVE_FUNC_ATTRIBUTE_UNUSED=1",
             "-fno-modules", "-fvisibility=hidden", "-Wall", "-Wextra",
             "-Werror", "-I", out, "-isystem", ogkm / "src/common/sdk/nvidia/inc",
             "-isystem", ogkm / "src/nvidia/arch/nvalloc/common/inc",
             "-isystem", ogkm / "src/nvidia/arch/nvalloc/unix/include",
             "-isystem", mesa / "build/src/nouveau/headers", "-isystem", mesa / "src/nouveau/headers",
             "-isystem", mesa / "src/nouveau/headers/nvidia/classes", "-isystem", mesa / "src",
             "-isystem", mesa / "include", "-isystem", mesa / "build/src", "-isystem", mesa / "build/include"]
    args = list(map(str, ["/usr/bin/clang", *flags, "-MD", "-MF", out / "queue.d",
                          "-c", HERE / "queue.c", "-o", out / "queue.o"]))
    (out / "build-command.txt").write_text(shlex.join(args) + "\n")
    env = dict(PATH="/usr/bin:/bin", LC_ALL="C", TMPDIR=str(out))
    subprocess.run(args, env=env, check=True)
    dep = (out / "queue.d").read_text().replace("\\\n", " ").split(": ", 1)[1]
    sources = {Path(value).resolve() for value in shlex.split(dep)}
    sources.update([mesa / CTX, Path(__file__).resolve()])
    (out / "inputs.json").write_text(json.dumps({str(path): digest(path) for path in sorted(sources)},
                                              indent=2) + "\n")


if __name__ == "__main__":
    os.umask(0o077)
    main()
