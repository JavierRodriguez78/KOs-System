#!/usr/bin/env python3
"""Offline cache policy regression: real .deb metadata, fake pinned network."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import ci_dependency_cache as apt
import ci_pinned_downloads as pinned


class AptCacheTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.archives = self.root / "archives"
        self.archives.mkdir()
        pkg = self.root / "pkg" / "DEBIAN"
        pkg.mkdir(parents=True)
        (pkg / "control").write_text("Package: kos-cache-test\nVersion: 1.0\nArchitecture: all\nMaintainer: Test <test@example.invalid>\nDescription: inert cache fixture\n")
        self.deb = self.archives / "kos-cache-test_1.0_all.deb"
        subprocess.run(["dpkg-deb", "--build", "--root-owner-group", str(pkg.parent), str(self.deb)],
                       check=True, stdout=subprocess.DEVNULL)
        self.source = self.root / "ubuntu.sources"
        self.source.write_text("test-only fixture; never used by APT")
        self.ctx = apt.identity("base", self.source, {"ImageOS": "ubuntu24", "ImageVersion": "1"})
        self.cache = self.root / "cache"

    def test_cold_and_warm(self):
        self.assertFalse(apt.materialize(self.cache, self.root / "cold", self.ctx))
        apt.seal(self.archives, self.cache, self.ctx)
        self.assertTrue(apt.materialize(self.cache, self.root / "warm", self.ctx))
        self.assertEqual((self.root / "warm" / self.deb.name).read_bytes(), self.deb.read_bytes())

    def test_identity_changes(self):
        apt.seal(self.archives, self.cache, self.ctx)
        self.assertFalse(apt.materialize(self.cache, self.root / "tls", apt.identity("tls", self.source)))
        changed = apt.identity("base", self.source, {"ImageOS": "ubuntu24", "ImageVersion": "2"})
        self.assertNotEqual(apt.key(changed), apt.key(self.ctx))
        self.assertFalse(apt.materialize(self.cache, self.root / "image", changed))
        self.source.write_text("different signed repository fixture")
        changed = apt.identity("base", self.source, {"ImageOS": "ubuntu24", "ImageVersion": "1"})
        self.assertFalse(apt.materialize(self.cache, self.root / "source", changed))
        changed = dict(self.ctx, architecture="arm64")
        self.assertFalse(apt.materialize(self.cache, self.root / "arch", changed))
        changed = dict(self.ctx, scripts={"ci_install_qemu_deps.sh": "new"})
        self.assertFalse(apt.materialize(self.cache, self.root / "script", changed))

    def test_corruption_and_manifest(self):
        apt.seal(self.archives, self.cache, self.ctx)
        with (self.cache / self.deb.name).open("ab") as f:
            f.write(b"corruption")
        self.assertFalse(apt.materialize(self.cache, self.root / "corrupt", self.ctx))
        self.assertEqual(list((self.root / "corrupt").iterdir()), [])
        manifest = self.cache / apt.MANIFEST
        data = json.loads(manifest.read_text())
        data["archives"][0]["filename"] = "../outside.deb"
        manifest.write_text(json.dumps(data))
        self.assertFalse(apt.materialize(self.cache, self.root / "traversal", self.ctx))

    def test_reject_extra_symlink_and_invalid_manifest(self):
        apt.seal(self.archives, self.cache, self.ctx)
        (self.cache / "unrelated.txt").write_text("not a package")
        self.assertFalse(apt.materialize(self.cache, self.root / "extra", self.ctx))
        (self.cache / "unrelated.txt").unlink()
        (self.cache / self.deb.name).unlink()
        (self.cache / self.deb.name).symlink_to(self.deb)
        self.assertFalse(apt.materialize(self.cache, self.root / "symlink", self.ctx))
        self.assertTrue(self.deb.is_file())
        (self.cache / self.deb.name).unlink()
        (self.cache / apt.MANIFEST).write_text("not json")
        self.assertFalse(apt.materialize(self.cache, self.root / "invalid", self.ctx))

    def test_signed_index_requires_hash_size_and_filename(self):
        r = apt.record(self.deb)
        text = f"Package: {r['package']}\nVersion: {r['version']}\nArchitecture: {r['architecture']}\nFilename: pool/main/a/test.deb\nSize: {r['size']}\nSHA256: {r['sha256']}\n"
        signed = apt.parse_index(text)
        self.assertEqual(len(signed), 1)
        self.assertEqual(apt.parse_index(text.replace("Filename: ", "Installed-Size: ")), set())
        self.assertEqual(apt.parse_index(text.replace("SHA256: ", "MD5sum: ")), set())
        # Manifest integrity alone is not sufficient. A locally forged
        # manifest cannot make a SHA that is absent from signed indexes valid.
        with patch("ci_dependency_cache.signed_records", return_value=signed):
            self.assertTrue(apt.authenticate(self.archives, self.source, True))
            with self.deb.open("ab") as f:
                f.write(b"forged payload")
            self.assertFalse(apt.authenticate(self.archives, self.source, True))
            self.assertFalse(self.deb.exists())

    def test_missing_signed_metadata_clean_fallback(self):
        with patch("ci_dependency_cache.signed_records", return_value=set()):
            self.assertTrue(apt.authenticate(self.archives, self.source))
            self.assertFalse(self.deb.exists())


class PinnedTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.cache = self.root / "cache"
        self.out = self.root / "out"
        self.payload = {"mbedtls": b"verified archive", "mozilla-ca": b"verified CA"}
        self.inputs = {name: (name + ".fixture", "https://example.invalid/" + name,
                              hashlib.sha256(data).hexdigest(), 100)
                       for name, data in self.payload.items()}

    def download(self, name, url, target, limit):
        target.write_bytes(self.payload[name])

    def test_cold_warm_and_corrupt(self):
        with patch("ci_pinned_downloads.download", side_effect=self.download) as network:
            pinned.fetch(self.cache, self.out, self.inputs)
            self.assertEqual(network.call_count, 2)
            pinned.fetch(self.cache, self.out, self.inputs)
            self.assertEqual(network.call_count, 2)
            (self.cache / "mozilla-ca.fixture").write_bytes(b"bad")
            pinned.fetch(self.cache, self.out, self.inputs)
            self.assertEqual(network.call_count, 3)
        self.assertEqual((self.out / "mozilla-ca.fixture").read_bytes(), self.payload["mozilla-ca"])

    def test_wrong_hash_never_delivered(self):
        with patch("ci_pinned_downloads.download", side_effect=lambda *args: args[2].write_bytes(b"bad")):
            with self.assertRaises(ValueError):
                pinned.fetch(self.cache, self.out, self.inputs)
        self.assertEqual(list(self.out.iterdir()), [])
        self.assertFalse(self.cache.exists())

    def test_symlink_never_followed_and_extra_not_saved(self):
        self.cache.mkdir()
        outside = self.root / "outside"
        outside.write_bytes(self.payload["mbedtls"])
        (self.cache / "mbedtls.fixture").symlink_to(outside)
        (self.cache / "extra").write_bytes(b"not an approved input")
        with patch("ci_pinned_downloads.download", side_effect=self.download) as network:
            pinned.fetch(self.cache, self.out, self.inputs)
            self.assertEqual(network.call_count, 2)
        self.assertEqual(outside.read_bytes(), self.payload["mbedtls"])
        self.assertEqual(sorted(p.name for p in self.cache.iterdir()), ["mbedtls.fixture", "mozilla-ca.fixture"])

    def test_key_changes_with_pin(self):
        new = dict(self.inputs, mbedtls=("x", "https://example.invalid", "0" * 64, 100))
        self.assertNotEqual(pinned.key(self.inputs), pinned.key(new))


class WorkflowPolicyTests(unittest.TestCase):
    def test_matrix_preparation_and_gate(self):
        workflows = TOOLS.parent / ".github" / "workflows"
        for name, gates in (("net-integration", 1), ("ring3", 1), ("portcheck", 2)):
            text = (workflows / (name + ".yml")).read_text()
            self.assertEqual(text.count("uses: ./.github/workflows/ci-prepare-deps.yml"), 1)
            if name == "ring3":
                self.assertIn("prepare-images:\n    needs: prepare-dependencies", text)
                self.assertIn("shards:\n    needs: [selection, prepare-dependencies, prepare-images]", text)
                self.assertIn("dependency_artifact: kos-apt-base", text)
                producer = (workflows / "ci-build-images.yml").read_text()
                self.assertIn("uses: ./.github/actions/qemu-deps", producer)
                self.assertIn("artifact: ${{ inputs.dependency_artifact }}", producer)
            else:
                self.assertEqual(text.count("needs: prepare-dependencies"), gates)
            gate = ("if: needs.prepare-dependencies.result != 'success'" if name == "ring3"
                    else "if: inputs.shared_dependencies != true && needs.prepare-dependencies.result != 'success'")
            self.assertEqual(text.count(gate), gates)
            self.assertEqual(sum(line.strip() == "artifact: kos-apt-base"
                                 for line in text.splitlines()), gates)
        for name in ("web-http", "web-renderer", "web-tls"):
            self.assertNotIn("uses: ./.github/workflows/ci-prepare-deps.yml",
                             (workflows / (name + ".yml")).read_text())

    def test_trusted_writes_and_complete_trigger_coverage(self):
        root = TOOLS.parent / ".github"
        for name in ("portcheck", "web-http", "web-renderer", "web-tls"):
            text = (root / "workflows" / (name + ".yml")).read_text()
            trigger = text.split("on:\n", 1)[1].split("permissions:", 1)[0]
            self.assertIn("workflow_call:", trigger)
            self.assertNotIn("paths:", trigger)
            self.assertIn(f"uses: ./.github/workflows/{name}.yml",
                          (root / "workflows/ring3.yml").read_text())
            self.assertNotIn("pull_request_target:", text)
        for path in (root / "actions/qemu-deps/action.yml", root / "workflows/web-tls.yml"):
            text = path.read_text()
            for chunk in text.split("uses: actions/cache/save@v4")[:-1]:
                guard = chunk.rsplit("- if:", 1)[-1]
                self.assertIn("github.ref == 'refs/heads/main'", guard)
                self.assertIn("github.event_name != 'pull_request'", guard)


if __name__ == "__main__":
    unittest.main()
