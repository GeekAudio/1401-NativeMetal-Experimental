import argparse
import json
from pathlib import Path
import subprocess
import tempfile


def invoke(executable, path, case, text, success, shape=(32, 1, 1)):
    folder = path / case
    folder.mkdir()
    ir = folder / "program.ir"
    ir.write_text(text)
    extra = [] if shape is None else ["--local-size", *map(str, shape)]
    result = subprocess.run([executable, ir, folder, *extra], capture_output=True)
    (folder / "compile.log").write_bytes(result.stdout + result.stderr)
    if (result.returncode == 0) != success:
        raise RuntimeError(f"{case} exited {result.returncode}: {result.stderr!r}")
    if success:
        return (folder / "code.bin").read_bytes(), json.loads((folder / "backend.json").read_text())
    if (folder / "backend.json").exists() or (folder / "code.bin").exists():
        raise RuntimeError(f"{case} left a compiled artifact")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("backend", type=Path)
    parser.add_argument("scratch", type=Path)
    args = parser.parse_args()
    path = Path(tempfile.mkdtemp(prefix="test-air-backend-", dir=args.scratch))
    exe = args.backend.resolve()
    valid = "stage compute\nbuffer 1 0\ngrid_x 2\nzext 3 2\ngep 4 1 3 4\nimm32 5 37\nstore 4 5 4\nend\n"
    first, info = invoke(exe, path, "valid", valid, True)
    second, _ = invoke(exe, path, "different-value", valid.replace("imm32 5 37", "imm32 5 38"), True)
    third, moved = invoke(exe, path, "different-binding", valid.replace("buffer 1 0", "buffer 1 6"), True)
    if not first or first == second or first == third:
        raise RuntimeError("changing a stored constant or bound resource did not change the binary")
    if info["nak_info"]["local_size"] != [32, 1, 1] or info["nir_validated"] is not True:
        raise RuntimeError("invalid compute metadata")
    if moved["bindings"] != [dict(index=6, kind="global64", cbuf=1, offset_bytes=48, width_bytes=8)]:
        raise RuntimeError("lowering and binding metadata disagree")
    other_code, other_info = invoke(exe, path, "different-group", valid, True, (16, 2, 1))
    if first == other_code or other_info["nak_info"]["local_size"] != [16, 2, 1]:
        raise RuntimeError("threadgroup dimensions did not reach NAK")
    cases = {
        "missing-value": valid.replace("store 4 5 4", "store 4 8 4"),
        "scalar-as-pointer": valid.replace("store 4 5 4", "store 5 5 4"),
        "invalid-alignment": valid.replace("store 4 5 4", "store 4 5 3"),
        "stage-mismatch": valid.replace("stage compute", "stage vertex"),
        "post-end": valid + "imm32 6 1\n",
    }
    for case, ir in cases.items():
        invoke(exe, path, case, ir, False)
    for case, shape in (("missing-group", None), ("excess-threads", (16, 16, 16)),
                        ("zero-group", (0, 1, 1)), ("excess-z", (1, 1, 65))):
        invoke(exe, path, case, valid, False, shape)
    print(f"{path}: four positive and {len(cases)+4} negative backend cases passed")


if __name__ == "__main__":
    main()
