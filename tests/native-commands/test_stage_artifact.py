import copy
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from native.commands.stage_artifact import ArtifactError, FIXTURE, FIXTURE_SHA256, load_stage_artifact


def digest(data):
    return hashlib.sha256(data).hexdigest()


def seal(directory):
    names = sorted(p for p in directory.iterdir() if p.name != "SHA256SUMS")
    lines = [f"{digest(path.read_bytes())}  {path.name}\n" for path in names]
    (directory / "SHA256SUMS").write_text("".join(lines))


class StageArtifactTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR"))
        self.addCleanup(self.tmp.cleanup)
        self.workspace = Path(self.tmp.name)
        self.root = self.workspace / "artifacts"
        self.root.mkdir()
        self.fixture = json.loads(FIXTURE.read_bytes())

    def stage(self, stage="compute"):
        spec = next(row for row in self.fixture["stages"] if row["stage"] == stage)
        directory = self.root / stage
        directory.mkdir()
        code = bytes(range(64))
        nir = b"synthetic NIR for offline parser tests\n"
        header = b"example separate header" if stage != "compute" else b""
        for name, data in (("code.bin", code), ("nir.txt", nir), ("compiler.log", b"test only\n")):
            (directory / name).write_bytes(data)
        if header:
            (directory / "header.bin").write_bytes(header)
        meta = {
            "contract": self.fixture["contract"], "fixture_sha256": FIXTURE_SHA256,
            "stage": stage, "entrypoint": spec["entrypoint"],
            "air_sha256": self.fixture["sha256"][spec["air"]], "backend": "air-nir-nak",
            "gpu": "GA102", "sm": 86, "compiler_commit": "a" * 40, "mesa_commit": "b" * 40,
            "patchset_sha256": "c" * 64, "options_sha256": "d" * 64,
            "nir_sha256": digest(nir), "nir_validated": True, "code_sha256": digest(code),
            "code_bytes": len(code), "code_alignment": 128, "entry_offset": 0,
            "header_bytes": len(header), "header_sha256": digest(header) if header else None,
            "registers": 8, "barriers": 0, "shared_bytes": 0, "local_bytes": 0, "scratch_bytes": 0,
            "threads_per_group": spec.get("threads_per_group"),
            "io": {"synthetic": stage}, "nak_info": {"unconfirmed_test_layout": 1},
            "buffers": spec["buffers"], "bindings": [
                {"index": b["index"], "resource": b["resource"], "kind": "global64",
                 "cbuf": 3, "offset_bytes": 32 + 8 * b["index"], "width_bytes": 8}
                for b in reversed(spec["buffers"])
            ], "relocations": []
        }
        self.publish(directory, meta)
        return directory, meta

    def publish(self, directory, meta):
        (directory / "meta.json").write_text(json.dumps(meta))
        seal(directory)

    def reject(self, stage="compute"):
        with self.assertRaises(ArtifactError):
            load_stage_artifact(self.root, stage)

    def test_all_stages_return_checked_bytes_and_named_slots(self):
        for stage in ("compute", "vertex", "fragment"):
            with self.subTest(stage=stage):
                directory, meta = self.stage(stage)
                artifact = load_stage_artifact(self.root, stage)
                self.assertEqual(artifact.code, (directory / "code.bin").read_bytes())
                self.assertEqual(artifact.nir, (directory / "nir.txt").read_bytes())
                self.assertEqual(artifact.header, b"" if stage == "compute" else b"example separate header")
                self.assertEqual(artifact.meta, meta)
                artifact.meta["bindings"].clear()
                self.assertEqual(artifact.meta, meta)
                for binding, expected in zip(artifact.bindings, sorted(meta["bindings"], key=lambda b: b["index"])):
                    self.assertEqual(vars(binding), expected)
                self.assertFalse(artifact.upload_ready)
                (directory / "code.bin").write_bytes(b"changed after validation")
                self.assertEqual(digest(artifact.code), meta["code_sha256"])

    def test_stage_resources_and_input_identities(self):
        directory, original = self.stage()
        changes = {
            "contract": "1401.native.v99", "fixture_sha256": "0" * 64, "stage": "fragment",
            "entrypoint": "v_main", "air_sha256": self.fixture["sha256"]["compute.air"],
            "backend": "spirv", "gpu": "GA104", "sm": 86.0, "nir_validated": 1,
            "compiler_commit": "xyz", "mesa_commit": "A" * 40, "patchset_sha256": "E" * 64,
            "options_sha256": None, "threads_per_group": [32, True, 1],
            "buffers": [], "relocations": [{"offset": 0}], "io": {}, "nak_info": None
        }
        for key, value in changes.items():
            with self.subTest(key=key):
                self.publish(directory, dict(original, **{key: value}))
                self.reject()
        for key in original:
            with self.subTest(missing=key):
                self.publish(directory, {k: v for k, v in original.items() if k != key})
                self.reject()

    def test_unsigned_fields_and_file_bounds(self):
        directory, original = self.stage()
        for key in ("code_bytes", "header_bytes", "code_alignment", "entry_offset", "registers",
                    "barriers", "shared_bytes", "local_bytes", "scratch_bytes"):
            for invalid in (True, -1, 1 << 64, 1.0):
                with self.subTest(key=key, invalid=invalid):
                    self.publish(directory, dict(original, **{key: invalid}))
                    self.reject()
        for key, value in (("entry_offset", 64), ("code_bytes", 63), ("code_alignment", 3),
                           ("code_alignment", 0), ("header_bytes", 1), ("header_sha256", digest(b""))):
            with self.subTest(key=key, value=value):
                self.publish(directory, dict(original, **{key: value}))
                self.reject()

    def test_buffers_use_exact_fixture_types(self):
        directory, original = self.stage()
        for key, value in (("index", True), ("offset_bytes", 256.0), ("element_alignment", -4),
                           ("length_bytes", 1 << 64), ("resource", "x"), ("access", "read")):
            with self.subTest(key=key):
                meta = copy.deepcopy(original)
                meta["buffers"][1][key] = value
                self.publish(directory, meta)
                self.reject()

    def test_binding_width_type_and_interval(self):
        directory, original = self.stage()
        for key in ("index", "offset_bytes", "cbuf", "width_bytes"):
            for invalid in (True, -1, 1 << 64, 1.0):
                with self.subTest(key=key, invalid=invalid):
                    meta = copy.deepcopy(original)
                    meta["bindings"][0][key] = invalid
                    self.publish(directory, meta)
                    self.reject()
        for key, value in (("index", 22), ("resource", "vertices"), ("width_bytes", 4),
                           ("kind", "descriptor"), ("cbuf", 1 << 32), ("offset_bytes", (1 << 64) - 7),
                           ("offset_bytes", 32), ("offset_bytes", 36), ("unrecognized", 0)):
            with self.subTest(key=key, value=value):
                meta = copy.deepcopy(original)
                meta["bindings"][0][key] = value
                self.publish(directory, meta)
                self.reject()
        first = original["bindings"][0]
        for rows in ([], [first, first], [first, {}]):
            self.publish(directory, dict(original, bindings=rows))
            self.reject()
        meta = copy.deepcopy(original)
        meta["bindings"][0].update(cbuf=1, offset_bytes=32)
        self.publish(directory, meta)
        self.assertEqual(load_stage_artifact(self.root, "compute").bindings[1].cbuf, 1)

    def test_digest_mismatch_even_with_resealed_manifest(self):
        directory, original = self.stage("vertex")
        for field in ("code_sha256", "nir_sha256", "header_sha256"):
            with self.subTest(field=field):
                self.publish(directory, dict(original, **{field: "0" * 64}))
                self.reject("vertex")
        self.publish(directory, original)
        for name in ("code.bin", "meta.json", "header.bin", "compiler.log", "nir.txt"):
            with self.subTest(name=name):
                path = directory / name
                old = path.read_bytes()
                path.write_bytes(old + b"!")
                self.reject("vertex")
                path.write_bytes(old)

    def test_required_files_and_seal(self):
        directory, _ = self.stage()
        for name in ("SHA256SUMS", "meta.json", "compiler.log", "code.bin", "nir.txt"):
            with self.subTest(name=name):
                path = directory / name
                original = path.read_bytes()
                path.unlink()
                if name != "SHA256SUMS":
                    seal(directory)
                self.reject()
                path.write_bytes(original)
                seal(directory)
        (directory / "unlisted").touch()
        self.reject()

    def test_manifest_names_and_directory_traversal(self):
        directory, _ = self.stage()
        manifest = directory / "SHA256SUMS"
        original = manifest.read_text()
        for name in ("../../elsewhere", "/file", "./code.bin", "a/b", "a\\b", "00000000.y",
                     "SHA256SUMS", "code.bin"):
            with self.subTest(name=name):
                manifest.write_text(original + f"{'0' * 64}  {name}\n")
                self.reject()
        manifest.write_text(original)
        for stage in ("..", "../compute", str(directory), "VERTEX"):
            self.reject(stage)
        self.assertEqual(load_stage_artifact(self.root / ".." / "artifacts", "compute").stage,
                         "compute")
        unexpected = directory / "00000000.y"
        unexpected.write_bytes(b"unexpected attachment")
        seal(directory)
        self.reject()

    def test_opaque_evidence_and_caller_selected_relative_root(self):
        directory, _ = self.stage()
        (directory / "compiler.log").rename(directory / "raw output with no extension")
        sidecar = directory / "unspecified.data"
        sidecar.write_bytes(bytes(range(256)))
        seal(directory)
        caller = self.workspace / "caller"
        caller.mkdir()
        cli = [sys.executable, "-B", str(ROOT / "native/commands/stage_artifact.py"),
               "../artifacts", "compute"]
        result = subprocess.run(cli, cwd=caller, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(json.loads(result.stdout)["upload_ready"])
        sidecar.write_bytes(b"altered opaque evidence")
        self.reject()

    def test_symlinked_members_directories_and_special_files(self):
        directory, _ = self.stage()
        for name in ("code.bin", "meta.json", "compiler.log", "SHA256SUMS"):
            with self.subTest(name=name):
                member = directory / name
                destination = self.workspace / name
                member.rename(destination)
                member.symlink_to(destination)
                self.reject()
                member.unlink()
                destination.rename(member)
        member = directory / "code.bin"
        original = member.read_bytes()
        member.unlink()
        os.mkfifo(member)
        self.reject()
        member.unlink()
        member.write_bytes(original)
        moved = self.root / "moved"
        directory.rename(moved)
        directory.symlink_to(moved, target_is_directory=True)
        self.reject()
        directory.unlink()
        moved.rename(directory)
        link = self.workspace / "link"
        link.symlink_to(self.root, target_is_directory=True)
        with self.assertRaises(ArtifactError):
            load_stage_artifact(link, "compute")
        parent_link = self.workspace / "parent-link"
        parent_link.symlink_to(self.workspace, target_is_directory=True)
        with self.assertRaises(ArtifactError):
            load_stage_artifact(parent_link / "artifacts", "compute")

    def test_strict_json_and_text(self):
        directory, original = self.stage()
        for data in (b'{"contract":1,"contract":2}', b'{"x":NaN}', b'{"x":1e9999}', b'\xff'):
            (directory / "meta.json").write_bytes(data)
            seal(directory)
            self.reject()
        for data in (b" \n", b"\xff"):
            (directory / "nir.txt").write_bytes(data)
            self.publish(directory, dict(original, nir_sha256=digest(data)))
            self.reject()

    def test_cli_success_is_offline_only_and_failure_has_no_payload(self):
        directory, _ = self.stage()
        cli = [sys.executable, "-B", str(ROOT / "native/commands/stage_artifact.py"),
               str(self.root), "compute"]
        result = subprocess.run(cli, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["status"], "offline-structure-verified")
        self.assertFalse(report["upload_ready"])
        self.assertEqual(report["layout_status"], "unconfirmed")
        self.assertEqual([binding["resource"] for binding in report["bindings"]], ["x", "y"])
        (directory / "code.bin").write_bytes(b"altered")
        result = subprocess.run(cli, capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertFalse(result.stdout)
        self.assertIn("mismatch", result.stderr)


if __name__ == "__main__":
    unittest.main()
