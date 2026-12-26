import argparse
import hashlib
import json
import math
import os
import re
import stat
import sys
from contextlib import ExitStack, contextmanager
from dataclasses import asdict, dataclass
from pathlib import Path


CONTRACT = "1401.native.v1"
FIXTURE = Path(__file__).resolve().parents[2] / "tests/native-metal-v1/fixture/fixture.json"
FIXTURE_SHA256 = "5b4b668a29eaa3dbc2bb77dab57ea163135ca27c0bc49aba7ec809d933b045ca"
STAGES = ("compute", "vertex", "fragment")
UINT64_MAX = (1 << 64) - 1
UINT32_MAX = (1 << 32) - 1
MAX_RETAINED_BYTES = 128 * 1024 * 1024
REQUIRED_FILES = {"meta.json", "nir.txt", "code.bin"}
REQUIRED_KEYS = set("""
    contract fixture_sha256 stage entrypoint air_sha256 backend gpu sm compiler_commit
    mesa_commit patchset_sha256 options_sha256 nir_sha256 nir_validated code_sha256
    code_bytes code_alignment entry_offset header_sha256 header_bytes registers barriers
    shared_bytes local_bytes scratch_bytes threads_per_group io nak_info buffers bindings
    relocations
""".split())
BINDING_KEYS = {"index", "resource", "kind", "cbuf", "offset_bytes", "width_bytes"}


class ArtifactError(ValueError):
    pass


@dataclass(frozen=True)
class Binding:
    index: int
    resource: str
    kind: str
    cbuf: int
    offset_bytes: int
    width_bytes: int


@dataclass(frozen=True)
class StageArtifact:
    stage: str
    code: bytes
    nir: bytes
    header: bytes
    meta_bytes: bytes
    bindings: tuple

    @property
    def meta(self):
        return decode_json(self.meta_bytes)

    @property
    def upload_ready(self):
        return False


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def require(condition, message):
    if not condition:
        raise ArtifactError(message)


def json_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate JSON key: " + key)
        result[key] = value
    return result


def finite_number(value):
    number = float(value)
    require(math.isfinite(number), "non-finite JSON number")
    return number


def decode_json(data):
    return json.loads(data.decode("utf-8"), object_pairs_hook=json_object,
                      parse_float=finite_number, parse_constant=finite_number)


def uint(value, field):
    require(type(value) is int and 0 <= value <= UINT64_MAX,
            field + " must be an unsigned 64-bit integer")
    return value


def hex_field(meta, field, length):
    value = meta[field]
    require(isinstance(value, str) and len(value) == length and
            re.fullmatch("[0-9a-f]+", value), "invalid " + field)


@contextmanager
def stage_directory(root, stage):
    path = Path(os.path.abspath(root))
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    with ExitStack() as stack:
        fd = os.open(path.anchor, flags)
        stack.callback(os.close, fd)
        for name in (*path.parts[1:], stage):
            fd = os.open(name, flags, dir_fd=fd)
            stack.callback(os.close, fd)
        yield fd


@contextmanager
def member_stream(directory, name):
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open(name, flags, dir_fd=directory), "rb") as stream:
        info = os.fstat(stream.fileno())
        require(stat.S_ISREG(info.st_mode), "not a regular artifact file: " + name)
        yield stream, info.st_size


def read_member(directory, name, budget):
    with member_stream(directory, name) as (stream, size):
        require(size <= budget, "retained stage data exceeds offline inspection budget")
        data = stream.read(size + 1)
        require(len(data) == size, "artifact changed during read: " + name)
        return data


def attachment_digest(directory, name):
    with member_stream(directory, name) as (stream, remaining):
        checksum = hashlib.sha256()
        while remaining:
            block = stream.read(min(remaining, 1024 * 1024))
            require(block, "attachment shortened during read: " + name)
            checksum.update(block)
            remaining -= len(block)
        require(not stream.read(1), "attachment grew during read: " + name)
        return checksum.hexdigest()


def stage_files(directory, oracle_names):
    manifest = read_member(directory, "SHA256SUMS", MAX_RETAINED_BYTES)
    records = {}
    for line in manifest.decode("utf-8").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64}) [ *](.+)", line)
        require(match is not None, "invalid SHA256SUMS record or filename")
        digest, name = match.groups()
        require(name.isprintable() and name not in (".", "..") and "/" not in name and "\\" not in name,
                "SHA256SUMS member must be a plain filename")
        require(name not in oracle_names, "fixture oracle cannot be a stage member")
        require(name not in records, "duplicate SHA256SUMS member: " + name)
        records[name] = digest
    require(REQUIRED_FILES <= records.keys(), "missing required SHA256SUMS members")
    require("SHA256SUMS" not in records, "self-referential SHA256SUMS")
    retained_names = REQUIRED_FILES | {"header.bin"}
    require(records.keys() - retained_names, "missing compiler evidence attachment")
    require(set(os.listdir(directory)) == set(records) | {"SHA256SUMS"},
            "stage contents disagree with SHA256SUMS")
    verified = {}
    remaining = MAX_RETAINED_BYTES - len(manifest)
    for name, digest in records.items():
        if name in retained_names:
            data = read_member(directory, name, remaining)
            actual_digest = sha256(data)
            remaining -= len(data)
            verified[name] = data
        else:
            actual_digest = attachment_digest(directory, name)
        require(actual_digest == digest, "SHA256SUMS mismatch for " + name)
    return verified


def validate_bindings(rows, buffers):
    require(type(rows) is list and len(rows) == len(buffers), "wrong binding count")
    resources = {row["index"]: row["resource"] for row in buffers}
    bindings = {}
    for row in rows:
        require(type(row) is dict and row.keys() == BINDING_KEYS, "invalid binding fields")
        index = uint(row["index"], "binding index")
        require(index in resources and row["resource"] == resources[index], "undefined binding")
        require(index not in bindings, "duplicate binding index")
        require(row["kind"] == "global64", "unsupported binding kind")
        width = uint(row["width_bytes"], "binding width")
        require(width == 8, "global64 binding width must be 8")
        offset = uint(row["offset_bytes"], "binding offset")
        require(offset <= UINT64_MAX - width, "binding interval overflow")
        cbuf = uint(row["cbuf"], "binding cbuf")
        require(cbuf <= UINT32_MAX, "binding cbuf exceeds 32 bits")
        for other in bindings.values():
            if (cbuf == other.cbuf and offset < other.offset_bytes + other.width_bytes
                    and other.offset_bytes < offset + width):
                raise ArtifactError("overlapping binding slots")
        bindings[index] = Binding(**row)
    return tuple(bindings[index] for index in sorted(bindings))


def validate_stage(stage, files, fixture):
    spec = next(row for row in fixture["stages"] if row["stage"] == stage)
    meta = decode_json(files["meta.json"])
    require(type(meta) is dict, "meta.json must be an object")
    missing = REQUIRED_KEYS.difference(meta)
    require(not missing, "missing metadata: " + ", ".join(sorted(missing)))
    expected = {"contract": CONTRACT, "fixture_sha256": FIXTURE_SHA256, "stage": stage,
                "entrypoint": spec["entrypoint"], "air_sha256": fixture["sha256"][spec["air"]],
                "backend": "air-nir-nak", "gpu": "GA102", "sm": 86, "nir_validated": True,
                "buffers": spec["buffers"], "threads_per_group": spec.get("threads_per_group"),
                "relocations": []}
    for key, value in expected.items():
        require(json.dumps(meta[key], sort_keys=True) == json.dumps(value, sort_keys=True),
                "wrong " + key)
    for key in ("compiler_commit", "mesa_commit"):
        hex_field(meta, key, 40)
    for key in ("patchset_sha256", "options_sha256", "nir_sha256", "code_sha256"):
        hex_field(meta, key, 64)
    for key in ("registers", "barriers", "shared_bytes", "local_bytes", "scratch_bytes",
                "code_bytes", "code_alignment", "entry_offset", "header_bytes"):
        uint(meta[key], key)
    alignment = meta["code_alignment"]
    require(alignment > 0 and alignment & (alignment - 1) == 0,
            "code_alignment must be a positive power of two")
    code = files["code.bin"]
    require(meta["code_bytes"] == len(code) and meta["entry_offset"] < len(code),
            "code length or entry offset out of bounds")
    require(meta["code_sha256"] == sha256(code), "code_sha256 mismatch")
    nir = files["nir.txt"]
    require(nir.decode("utf-8").strip() and meta["nir_sha256"] == sha256(nir),
            "empty NIR or nir_sha256 mismatch")
    header = files.get("header.bin", b"")
    require(meta["header_bytes"] == len(header), "header length mismatch")
    require(meta["header_sha256"] == (sha256(header) if header else None),
            "header_sha256 mismatch")
    require(isinstance(meta["io"], (dict, list)) and meta["io"], "missing io details")
    require(isinstance(meta["nak_info"], dict) and meta["nak_info"], "missing nak_info fields")
    bindings = validate_bindings(meta["bindings"], spec["buffers"])
    return StageArtifact(stage, code, nir, header, files["meta.json"], bindings)


def load_stage_artifact(artifact_root, stage):
    require(stage in STAGES, "unknown shader stage")
    try:
        fixture_bytes = FIXTURE.read_bytes()
        require(sha256(fixture_bytes) == FIXTURE_SHA256, "untrusted fixture manifest")
        fixture = decode_json(fixture_bytes)
        oracle_names = {case[key] for case in fixture["cases"]
                        for key in ("expected_buffer", "expected_texture")}
        with stage_directory(artifact_root, stage) as directory:
            files = stage_files(directory, oracle_names)
        return validate_stage(stage, files, fixture)
    except ArtifactError:
        raise
    except (OSError, ValueError, RecursionError, OverflowError) as error:
        raise ArtifactError(str(error)) from error


def main():
    parser = argparse.ArgumentParser(description="Inspect a 1401.native.v1 stage offline")
    parser.add_argument("artifact_root")
    parser.add_argument("stage")
    args = parser.parse_args()
    try:
        artifact = load_stage_artifact(args.artifact_root, args.stage)
    except ArtifactError as error:
        print(f"rejected: {error}", file=sys.stderr)
        return 1
    result = {"stage": artifact.stage, "meta_sha256": sha256(artifact.meta_bytes),
              "code_sha256": sha256(artifact.code),
              "code_bytes": len(artifact.code), "nir_sha256": sha256(artifact.nir),
              "header_bytes": len(artifact.header),
              "header_sha256": sha256(artifact.header) if artifact.header else None,
              "bindings": [asdict(binding) for binding in artifact.bindings],
              "status": "offline-structure-verified", "upload_ready": artifact.upload_ready,
              "layout_status": "unconfirmed"}
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
