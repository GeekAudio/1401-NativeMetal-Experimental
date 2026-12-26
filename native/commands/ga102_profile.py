import argparse
import json
import os
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Optional

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from native.commands.stage_artifact import (
    ArtifactError, Binding, StageArtifact, attachment_digest, load_stage_artifact,
    require, sha256, stage_directory,
)


@dataclass(frozen=True)
class ReviewedStage:
    meta: str
    backend: str
    assembly: str
    code: str
    nir: str
    header: str
    resources: tuple


REVIEWED = {
    "compute": ReviewedStage(
        "3d19d196f1a77f1bc3918f99fb29603a7af8cb42d0a83b136aafd8ea4f74b539",
        "09af1aa3f317fb31117bd7db5509acece336c8df8a7948444bdf003a68448d81",
        "08ab0d3c422b9267b595c95dd932a0e8ee0ddbc539b2a15e789c7502d2a115ca",
        "d0a8ce348f7bef4ae487e9a592a6d01b22d3f4a7d8ed1ef3aac21a000540efd0",
        "c48c57282813de59d0494b6f42cfbc511a8e4d597bd9fcba1fd5a22134f835ec",
        "", ("x", "y")),
    "vertex": ReviewedStage(
        "2a855dcad665baa47e120b8a1389ab62324eec92fa361e6902407304469dad08",
        "285138e95530577996d109cc21f6fb8d255d15bed039ab9739f270646cbd9b52",
        "42cdfb8d671961d100c4674a95c5952015702a363e977bd67a4ec59df2a25133",
        "03d0398c9d859ed2cc2efd1306757069fb2d4b62b4dce19b77cf2cf5687b3ea8",
        "9c103f3ebb524583d3bcedd4fc1cd390d0b113e76facaac163ccd5e2815ab11e",
        "dbe25c12da3873fd642da4cc9174e7776bf6f39ff84f1c8b8bb9c9b840710cd0", ("vertices",)),
    "fragment": ReviewedStage(
        "b8cea3ecaad61ea34dff5c2e9a9c34532f4193a2ef3aff0b1d25af196e312900",
        "c7e65a4a9200715219a71b58f8f3c69ff725003413334656549e81dbdea5d7c9",
        "73cbadc3d227cfe7d411858f75df5084056a3d68d66e9a5c49edaac891458e8b",
        "5d395e244468e2925811075751f57d5c1279da46440d4493b6e9532f59aad2c5",
        "a5af3ea6c644443b4b1e746fd917b2f36e06ed24d9714a72317f31086e04a89f",
        "15d8f4b33a2a67524f016b092b9e77b03b803d3bb3ebf7f30aa30c659c72b773", ("y",)),
}


@dataclass(frozen=True)
class Interpolation:
    input: str
    mode: str
    location: str


@dataclass(frozen=True)
class GA102StageLayout:
    stage: str
    compute_class: int
    eng3d_class: int
    registers: int
    barriers: int
    shared_bytes: int
    slm_bytes: int
    crs_bytes: int
    max_warps_per_sm: int
    threads_per_group: tuple
    code_alignment: int
    code_offset: int
    code_bytes: int
    entry_offset_in_code: int
    header_offset: int
    header_bytes: int
    image_bytes: int
    qmd_bytes: int
    qmd_alignment: int
    cbuf: int
    cbuf_min_bytes: int
    bindings: tuple
    builtins: tuple
    outputs: tuple
    interpolation: tuple
    origin_upper_left: Optional[bool]

    @property
    def upload_ready(self):
        return False


def reviewed_stage(stage):
    require(isinstance(stage, str) and stage in REVIEWED, "unreviewed GA102 stage")
    return REVIEWED[stage]


def validate_ga102_profile(artifact):
    require(isinstance(artifact, StageArtifact), "expected an offline StageArtifact")
    sample = reviewed_stage(artifact.stage)
    require(type(artifact.meta_bytes) is bytes and sha256(artifact.meta_bytes) == sample.meta,
            "unreviewed stage metadata, IO, layout or compiler options")
    for name, data, expected in (("code", artifact.code, sample.code),
                                 ("NIR", artifact.nir, sample.nir),
                                 ("SPH", artifact.header, sample.header)):
        require(type(data) is bytes and (sha256(data) if data else "") == expected,
                "unreviewed " + name + " bytes")
    meta = artifact.meta
    info = meta["nak_info"]
    io = meta["io"]
    bindings = tuple(Binding(i, resource, "global64", 1, 8 * i, 8)
                     for i, resource in enumerate(sample.resources))
    actual = artifact.bindings
    require(type(actual) is tuple and all(type(b) is Binding for b in actual),
            "invalid normalized bindings")
    require(json.dumps([asdict(b) for b in actual]) == json.dumps([asdict(b) for b in bindings]),
            "normalized bindings disagree with reviewed slots")
    require(meta["code_bytes"] == len(artifact.code) == 16 * info["num_instrs"],
            "instruction range mismatch")
    require(len(artifact.header) == meta["header_bytes"] == 4 * info.get("header_dwords", 0),
            "SPH range mismatch")
    code_offset = info.get("upload_code_offset", 0)
    header_offset = info.get("upload_header_offset", 0)
    require(code_offset == header_offset + len(artifact.header)
            and code_offset % meta["code_alignment"] == 0, "invalid SPH and code placement")
    return GA102StageLayout(
        stage=artifact.stage, compute_class=info["compute_class"], eng3d_class=info["eng3d_class"],
        registers=meta["registers"], barriers=meta["barriers"], shared_bytes=meta["shared_bytes"],
        slm_bytes=info["slm_size"], crs_bytes=info["crs_size"], max_warps_per_sm=info["max_warps_per_sm"],
        threads_per_group=tuple(info.get("local_size", ())), code_alignment=meta["code_alignment"],
        code_offset=code_offset, code_bytes=len(artifact.code), entry_offset_in_code=meta["entry_offset"],
        header_offset=header_offset, header_bytes=len(artifact.header), image_bytes=code_offset + len(artifact.code),
        qmd_bytes=info.get("qmd_bytes", 0), qmd_alignment=info.get("qmd_alignment", 0), cbuf=1,
        cbuf_min_bytes=max(b.offset_bytes + b.width_bytes for b in bindings), bindings=bindings,
        builtins=tuple(io["builtins"]), outputs=tuple(io["outputs"]),
        interpolation=tuple(Interpolation(**row) for row in io["interpolation"]),
        origin_upper_left=io.get("origin_upper_left"),
    )


def verify_evidence(root, subdirectory, files, has_header):
    try:
        with stage_directory(root, subdirectory) as fd:
            require(("header.bin" in os.listdir(fd)) == has_header, "unexpected SPH presence")
            for name, expected in files.items():
                require(attachment_digest(fd, name) == expected, "unreviewed " + name)
    except OSError as error:
        raise ArtifactError(str(error)) from error


def check_bootstrap(root, stage):
    sample = reviewed_stage(stage)
    files = {"backend.json": sample.backend, "code.bin": sample.code,
             "nir.txt": sample.nir, "nak.asm": sample.assembly}
    if sample.header:
        files["header.bin"] = sample.header
    verify_evidence(root, "bootstrap-" + stage, files, bool(sample.header))
    return {"stage": stage, "status": "bootstrap-bytes-verified", "sha256": files, "upload_ready": False}


def load_ga102_profile(root, stage):
    artifact = load_stage_artifact(root, stage)
    layout = validate_ga102_profile(artifact)
    sample = reviewed_stage(stage)
    meta = artifact.meta
    files = {
        "backend.json": sample.backend, "nak.asm": sample.assembly,
        "options.json": meta["options_sha256"], "source-inputs.txt": meta["patchset_sha256"],
        "backend-build.json": "5d4c2bbfb1f0d9680fd4bdabff1681fbe6f2a877f7511f92a20a8ff2c10482d8",
    }
    verify_evidence(root, stage, files, bool(sample.header))
    return layout


def main():
    parser = argparse.ArgumentParser(description="Verify an exact r13 GA102 offline fixture profile")
    parser.add_argument("root")
    parser.add_argument("stage")
    parser.add_argument("--bootstrap", action="store_true", help="check raw bootstrap files in a batch")
    args = parser.parse_args()
    try:
        if args.bootstrap:
            result = check_bootstrap(args.root, args.stage)
        else:
            layout = load_ga102_profile(args.root, args.stage)
            result = {"status": "offline-layout-verified", "upload_ready": layout.upload_ready,
                      "layout": asdict(layout), "meta_sha256": reviewed_stage(layout.stage).meta}
    except ArtifactError as error:
        print(f"rejected: {error}", file=sys.stderr)
        return 1
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
