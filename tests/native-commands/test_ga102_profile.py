import copy
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from native.commands.ga102_profile import check_bootstrap, load_ga102_profile, validate_ga102_profile
from native.commands.stage_artifact import ArtifactError, StageArtifact, load_stage_artifact


class ProfileRefusalTests(unittest.TestCase):
    def test_refuses_non_stage_input(self):
        with self.assertRaises(ArtifactError):
            validate_ga102_profile({})

    def test_refuses_unreviewed_metadata(self):
        candidate = StageArtifact("compute", b"", b"", b"", b'{"use":"placeholder"}', ())
        with self.assertRaisesRegex(ArtifactError, "unreviewed stage metadata"):
            validate_ga102_profile(candidate)

    def test_refuses_unreviewed_bootstrap_stage(self):
        for stage in ("", "mesh", "../compute"):
            with self.subTest(stage=stage), self.assertRaises(ArtifactError):
                check_bootstrap(".", stage)


@unittest.skipUnless(os.environ.get("GA102_PROFILE_HANDOFF"), "supply the reviewed 02 stage directories")
class ReviewedProfileTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.handoff = Path(os.environ["GA102_PROFILE_HANDOFF"]).resolve()

    def test_exact_formal_stages_and_regions(self):
        stages = [
            ("compute", [("x", 0), ("y", 8)], 16, 0, 240),
            ("vertex", [("vertices", 0)], 8, 128, 224),
            ("fragment", [("y", 0)], 8, 128, 416),
        ]
        for stage, slots, cbuf_bytes, header_bytes, code_bytes in stages:
            with self.subTest(stage=stage):
                a = load_stage_artifact(self.handoff, stage)
                layout = load_ga102_profile(self.handoff, stage)
                self.assertEqual(layout, validate_ga102_profile(a))
                self.assertEqual((layout.compute_class, layout.eng3d_class), (0xc7c0, 0xc797))
                self.assertEqual(layout.cbuf, 1)
                self.assertEqual(layout.cbuf_min_bytes, cbuf_bytes)
                self.assertEqual([(b.resource, b.offset_bytes) for b in layout.bindings], slots)
                self.assertEqual((layout.entry_offset_in_code, layout.header_offset), (0, 0))
                self.assertEqual((layout.code_offset, layout.header_bytes), (header_bytes, header_bytes))
                self.assertEqual(layout.code_bytes, code_bytes)
                self.assertEqual(layout.code_alignment, 128)
                self.assertEqual(layout.builtins, tuple(a.meta["io"]["builtins"]))
                self.assertEqual(layout.outputs, tuple(a.meta["io"]["outputs"]))
                if stage == "fragment":
                    self.assertTrue(layout.origin_upper_left)
                    self.assertEqual([(i.input, i.mode, i.location) for i in layout.interpolation],
                                     [("position", "no_perspective", "center")])
                else:
                    self.assertIsNone(layout.origin_upper_left)
                    self.assertEqual(layout.interpolation, ())
                self.assertEqual(layout.image_bytes, code_bytes + header_bytes)
                self.assertEqual(layout.registers, 24)
                self.assertEqual(layout.max_warps_per_sm, 48)
                self.assertEqual((layout.barriers, layout.shared_bytes, layout.slm_bytes, layout.crs_bytes),
                                 (0, 0, 0, 0))
                self.assertEqual(layout.threads_per_group, (32, 1, 1) if stage == "compute" else ())
                self.assertEqual((layout.qmd_bytes, layout.qmd_alignment),
                                 (256, 256) if stage == "compute" else (0, 0))
                self.assertFalse(layout.upload_ready)
                self.assertFalse(a.upload_ready)

    def test_metadata_mutations_require_new_review(self):
        for stage in ("compute", "vertex", "fragment"):
            a = load_stage_artifact(self.handoff, stage)
            original = a.meta
            mutations = [
                (("nak_info", "layout"), "future-layout"),
                (("nak_info", "compute_class"), 0xc6c0),
                (("io", "builtins"), []), (("io", "outputs"), []),
                (("bindings", 0, "cbuf"), 0), (("bindings", 0, "offset_bytes"), 8),
                (("bindings", 0, "offset_bytes"), False),
                (("registers",), 25), (("code_alignment",), 1), (("entry_offset",), 16),
                (("compiler_commit",), "a" * 40), (("options_sha256",), "b" * 64),
            ]
            if stage == "compute":
                mutations.extend([(("nak_info", "qmd_bytes"), 128), (("nak_info", "local_size"), [1, 1, 1])])
            else:
                mutations.extend([(("nak_info", "header_dwords"), 31), (("nak_info", "upload_code_offset"), 0)])
            if stage == "fragment":
                mutations.extend([(("io", "origin_upper_left"), False),
                                  (("io", "interpolation", 0, "mode"), "smooth")])
            for path, value in mutations:
                with self.subTest(stage=stage, field=path):
                    meta = copy.deepcopy(original)
                    parent = meta
                    for key in path[:-1]:
                        parent = parent[key]
                    parent[path[-1]] = value
                    raw = (json.dumps(meta, indent=2, sort_keys=True) + "\n").encode()
                    with self.assertRaises(ArtifactError):
                        validate_ga102_profile(replace(a, meta_bytes=raw))

    def test_rechecks_actual_bytes_and_bindings_in_memory(self):
        a = load_stage_artifact(self.handoff, "vertex")
        for name in ("code", "nir", "header"):
            data = getattr(a, name)
            with self.subTest(name=name), self.assertRaises(ArtifactError):
                validate_ga102_profile(replace(a, **{name: bytes([data[0] ^ 1]) + data[1:]}))
        for field, value in (("index", False), ("resource", "y"), ("width_bytes", 4)):
            with self.subTest(field=field), self.assertRaises(ArtifactError):
                validate_ga102_profile(replace(a, bindings=(replace(a.bindings[0], **{field: value}),)))

    def test_substituted_sidecar_rejected_even_if_manifest_is_updated(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as scratch:
            root = Path(scratch)
            directory = root / "compute"
            shutil.copytree(self.handoff / "compute", directory)
            path = directory / "options.json"
            path.write_bytes(path.read_bytes() + b"\n")
            record = hashlib.sha256(path.read_bytes()).hexdigest() + "  options.json"
            manifest = directory / "SHA256SUMS"
            lines = [record if line.endswith("  options.json") else line
                     for line in manifest.read_text().splitlines()]
            manifest.write_text("\n".join(lines) + "\n")
            self.assertFalse(load_stage_artifact(root, "compute").upload_ready)
            with self.assertRaisesRegex(ArtifactError, "options.json"):
                load_ga102_profile(root, "compute")

    def test_formal_cli(self):
        for stage in ("compute", "vertex", "fragment"):
            args = [sys.executable, "-B", str(ROOT / "native/commands/ga102_profile.py"),
                    str(self.handoff), stage]
            result = subprocess.run(args, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(result.stdout)
            self.assertEqual(report["status"], "offline-layout-verified")
            self.assertEqual(report["layout"]["stage"], stage)
            self.assertFalse(report["upload_ready"])


@unittest.skipUnless(os.environ.get("GA102_BOOTSTRAP_BATCH"), "supply the original 02 bootstrap batch")
class BootstrapProfileTests(unittest.TestCase):
    def test_bootstrap_evidence_has_separate_identity(self):
        batch = Path(os.environ["GA102_BOOTSTRAP_BATCH"]).resolve()
        for stage in ("compute", "vertex", "fragment"):
            report = check_bootstrap(batch, stage)
            self.assertEqual(report["status"], "bootstrap-bytes-verified")
            self.assertEqual("header.bin" in report["sha256"], stage != "compute")
            self.assertFalse(report["upload_ready"])
            with self.assertRaises(ArtifactError):
                load_ga102_profile(batch, stage)


if __name__ == "__main__":
    unittest.main()
