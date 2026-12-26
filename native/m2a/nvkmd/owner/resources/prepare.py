import argparse
import hashlib
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("m1", type=Path)
    parser.add_argument("include", type=Path)
    args = parser.parse_args()
    vk = args.m1 / "deps/mesa/src/nouveau/vulkan"
    source = vk / "nvkmd/nvrm"
    hashes = {
        "pdev": "89810d0c6040ee8c73ed381ac9c22b5488b3849414f7c8a2f452143495811d45",
        "dev": "1dbf40ace1429d49e53ce9fe3156097caa256de0e4435a7f495acc66ab095db2",
        "mem": "97b1224c45375a687da15921ce8ecc90c7ec8f83f1f3f0b77808db2fc11d5b0f",
        "va": "3c698053bf979a8f72c102a10e5a181d9b618ff8e39e8f182baa718785404cc9",
    }
    lines = {}
    for key, digest in hashes.items():
        path = source / f"nvkmd_nvrm_{key}.c"
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"source mismatch: {path}")
        lines[key] = data.decode("utf-8").splitlines(keepends=True)

    def chunk(key, first, last):
        return "".join(lines[key][first - 1:last])

    def emit(name, *pieces):
        dest = args.include / f"nm3r_{name}.inc"
        with dest.open("x", encoding="utf-8") as stream:
            stream.write(chunk("mem", 1, 4))
            stream.writelines(pieces)

    definitions = (vk / "nvk_private.h").read_bytes()
    if hashlib.sha256(definitions).hexdigest() != "7f8b8e475a4070645d8dcf1893523771effbda25f101978399453907629493d0":
        raise ValueError("NVK sparse VA limit changed")
    limit = definitions.decode("utf-8").splitlines(keepends=True)[33]
    emit("chip", limit, chunk("pdev", 117, 130))
    emit("objects", chunk("pdev", 567, 568))
    emit("sm", chunk("pdev", 597, 604))
    emit("bars", chunk("pdev", 624, 630))
    emit("range", chunk("pdev", 718, 722))
    emit("limits", chunk("dev", 32, 33).replace("dev->base.va_", "dev->va_"))
    emit("phys", chunk("mem", 234, 248), chunk("mem", 254, 257),
         chunk("mem", 292, 292), chunk("mem", 294, 295), chunk("mem", 303, 303))
    emit("virt", chunk("va", 142, 151))
    emit("dma", chunk("va", 377, 383).replace("mem->isSystemMem", "isSystemMem"))


if __name__ == "__main__":
    main()
