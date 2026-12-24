#!/usr/bin/env python3
"""Positive and negative controls for exact same-run image consumption."""
import copy
import os
import subprocess
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ci_image_bundle as images
from ring3_runuser_test import trace_after_command


class ImageBundleTests(unittest.TestCase):
    def setUp(self):
        private = tempfile.TemporaryDirectory()
        self.addCleanup(private.cleanup)
        self.root = Path(private.name)
        self.identity = {"revision": "a" * 40, "run_id": "12345", "attempt": 2}
        self.config = {"options": {"KOS_INPUT_DEBUG": "OFF"}, "flags": {"CMAKE_C_FLAGS": ""}}
        self.tools = {"gcc": "hash1", "os": "hash2"}
        self.files = {name: {"size": 1, "sha256": "b" * 64} for name in images.FILES}

    def manifest(self, profile):
        return {"schema": 1, "profile": profile, "identity": dict(self.identity),
                "config": copy.deepcopy(self.config), "toolchain": dict(self.tools),
                "files": copy.deepcopy(self.files)}

    def validate(self, manifest, profile="normal"):
        images.verify_manifest(manifest, profile, self.identity, self.config, self.tools)

    def test_all_profiles_accept_exact_manifest(self):
        for profile in images.PROFILES:
            self.validate(self.manifest(profile), profile)

    def test_each_profile_rejects_other_profile(self):
        for one in images.PROFILES:
            for other in images.PROFILES:
                if one != other:
                    with self.assertRaises(ValueError):
                        self.validate(self.manifest(other), one)

    def test_revision_and_run_rejected(self):
        for key, bad in (("revision", "c" * 40), ("run_id", "12344"), ("attempt", 3), ("attempt", 0)):
            m = self.manifest("normal")
            m["identity"][key] = bad
            with self.assertRaises(ValueError):
                self.validate(m)

    def test_successful_earlier_attempt_same_run(self):
        m = self.manifest("normal")
        m["identity"]["attempt"] = 1
        self.validate(m)

    def test_config_and_toolchain_mismatch(self):
        for profile in images.PROFILES:
            for section, key, value in (("config", "flags", {"CMAKE_C_FLAGS": "-m64"}),
                                        ("toolchain", "gcc", "other")):
                m = self.manifest(profile)
                m[section][key] = value
                with self.assertRaises(ValueError):
                    self.validate(m, profile)

    def test_missing_extra_and_duplicate_metadata(self):
        m = self.manifest("normal")
        m["files"].pop("hello-user.elf")
        with self.assertRaises(ValueError):
            self.validate(m)
        m = self.manifest("normal")
        m["files"]["../../outside"] = {}
        with self.assertRaises(ValueError):
            self.validate(m)
        p = self.root / "manifest.json"
        p.write_text('{"schema":1,"schema":2}')
        with self.assertRaises(ValueError):
            images.load_manifest(p)

    def prepare_payload(self):
        p = self.root / "artifact"
        p.mkdir()
        for name in images.FILES:
            f = p / name
            f.write_bytes(b"fixture")
            if name == "kos-seed.img":
                with f.open("r+b") as seed:
                    seed.truncate(128 * 1024**2)
        (p / images.MANIFEST).write_text("{}")
        return p, {"files": {name: images.file_info(p / name, name) for name in images.FILES}}

    def test_actual_payload_hash_and_disk_size(self):
        p, m = self.prepare_payload()
        images.verify_files(m, p)
        (p/"mykernel.iso").write_bytes(b"corrupt")
        with self.assertRaises(ValueError):
            images.verify_files(m,p)
        (p/"mykernel.iso").write_bytes(b"fixture")
        (p/"kos-seed.img").write_bytes(b"small")
        with self.assertRaises(ValueError):
            images.verify_files(m,p)

    def test_link_and_unexpected_file_rejected(self):
        p, m = self.prepare_payload()
        (p / "unexpected").write_text("extra")
        with self.assertRaises(ValueError):
            images.verify_files(m,p)
        (p / "unexpected").unlink()
        f = p / "hello-user.elf"
        f.unlink()
        f.symlink_to(p / "mykernel.bin")
        with self.assertRaises(ValueError):
            images.verify_files(m,p)
        f.unlink()
        os.link(p / "mykernel.bin", f)
        with self.assertRaises(ValueError):
            images.verify_files(m,p)

    def test_consumer_paths_and_readonly_copy(self):
        p,m = self.prepare_payload()
        dst = self.root / "consumer"
        dst.mkdir()
        for name, (rel, _) in images.FILES.items():
            f = dst / rel
            f.parent.mkdir(parents=True, exist_ok=True)
            import shutil
            shutil.copyfile(p/name, f)
            f.chmod(0o444)
        images.verify_files(m,dst,True)
        seed = dst / images.FILES["kos-seed.img"][0]
        self.assertNotEqual(seed.stat().st_ino,(p/"kos-seed.img").stat().st_ino)
        self.assertEqual(seed.stat().st_mode & 0o222, 0)
        # A guest receives its own writable copy, not a hardlink.
        guest = self.root / "guest.img"
        shutil.copyfile(seed,guest)
        with guest.open("r+b") as f: f.write(b"changed")
        images.verify_files(m,dst,True)
        images.verify_files(m,p)

    def test_workflow_no_cross_run_download_or_privileged_use(self):
        root=images.ROOT / ".github/workflows"
        producer=(root/"ci-build-images.yml").read_text()
        consumer=(root/"ring3.yml").read_text()
        self.assertIn("contents: read",producer)
        self.assertIn("needs: [selection, prepare-dependencies, prepare-images]",consumer)
        self.assertIn("name: kos-ring3-images",consumer)
        self.assertNotIn("run-id:",consumer)
        self.assertNotIn("github-token:",consumer)
        self.assertNotIn("pull_request_target",producer+consumer)
        self.assertIn("KOS_CI_REUSE_IMAGES",consumer)

    def test_workflow_uses_one_default_for_producer_and_download(self):
        consumer = (images.ROOT / ".github/workflows/ring3.yml").read_text()
        default = "(vars.KOS_CI_REUSE_IMAGES || '1') != '0'"
        self.assertIn("KOS_CI_REUSE_IMAGES: ${{ vars.KOS_CI_REUSE_IMAGES || '1' }}", consumer)
        self.assertIn("    if: " + default + "\n    uses: ./.github/workflows/ci-build-images.yml", consumer)
        for step in ("Start image download measurement",
                     "Download image profiles from this workflow run",
                     "Record image download cost"):
            self.assertIn("      - name: " + step + "\n        if: " + default, consumer)
        self.assertNotIn("vars.KOS_CI_REUSE_IMAGES != '0'", consumer)
        # The shard runner owns the imports/postchecks; receipt tests exercise
        # their actual plans in both reuse modes.
        self.assertIn("tools/ci_ring3_shards.py run", consumer)
        self.assertIn('reuse = os.environ.get("KOS_CI_REUSE_IMAGES", "1") != "0"',
                      (images.ROOT / "tools/ci_ring3_shards.py").read_text())

    def test_workflow_guard_checks_actual_producer_result(self):
        # Exercise the actual unconditional shell guard, not a separate implementation.
        consumer = (images.ROOT / ".github/workflows/ring3.yml").read_text()
        block = consumer.split("      - name: Require prepared image profiles\n", 1)[1]
        block = block.split("\n      - name:", 1)[0]
        self.assertNotIn("        if:", block)
        self.assertIn("KOS_PREPARE_IMAGES_RESULT: ${{ needs.prepare-images.result }}", block)
        guard = block.split("        run: |\n", 1)[1]
        guard = "\n".join(line[10:] for line in guard.splitlines())
        for enabled, result, expected in (
                ("1", "success", 0), ("1", "skipped", 1),
                ("1", "failure", 1), ("1", "cancelled", 1),
                ("1", "", 1), ("0", "skipped", 0),
                ("0", "success", 1), ("0", "failure", 1)):
            with self.subTest(enabled=enabled, result=result):
                r = subprocess.run(["bash", "-ec", guard], capture_output=True,
                                   env=dict(os.environ, KOS_CI_REUSE_IMAGES=enabled,
                                            KOS_PREPARE_IMAGES_RESULT=result))
                self.assertEqual(r.returncode, expected, r.stdout + r.stderr)

    def test_profile_flags_are_exact(self):
        import re
        import shutil
        defaults = {}
        for file in (images.ROOT/"CMakeLists.txt", images.ROOT/"kernel/cmake/CMakeLists.txt"):
            defaults.update(re.findall(r'option\((KOS_[A-Z0-9_]+)\s+"[^"]*"\s+(ON|OFF)\)',file.read_text()))
        build = self.root / "build"
        build.mkdir()
        cache = build / "CMakeCache.txt"
        extra = ["KOS_CPUS:STRING=4","KOS_AUDIO:STRING=off",
                 "CMAKE_GENERATOR:INTERNAL=Unix Makefiles",
                 f"CMAKE_C_COMPILER:FILEPATH={shutil.which('gcc')}",
                 f"CMAKE_CXX_COMPILER:FILEPATH={shutil.which('g++')}",
                 f"CMAKE_ASM_COMPILER:FILEPATH={shutil.which('gcc')}"]
        for profile in images.PROFILES:
            flags = {**defaults, **images.PROFILES[profile]}
            lines = [*extra, f"KOS_CI_PREBUILT_PROFILE:STRING={profile}",
                     *(f"{k}:BOOL={v}" for k,v in flags.items())]
            cache.write_text("\n".join(lines)+"\n")
            self.assertEqual(images.cache_config(build,profile,True)["options"],flags)
            bad = [line.replace("KOS_INPUT_DEBUG:BOOL=OFF","KOS_INPUT_DEBUG:BOOL=ON") for line in lines]
            cache.write_text("\n".join(bad)+"\n")
            with self.assertRaises(ValueError):
                images.cache_config(build,profile,True)

    def test_hosted_identity_requires_attempt(self):
        with patch("ci_image_bundle.output", return_value="a"*40), \
             patch.dict(os.environ, {"GITHUB_SHA":"a"*40,"GITHUB_RUN_ID":"12","GITHUB_ACTIONS":"true"},clear=True):
            with self.assertRaises(ValueError):
                images.identity(False)

    def test_identity_fail_closed_on_wrong_checkout(self):
        with patch("ci_image_bundle.output", return_value="a"*40), \
             patch.dict(os.environ, {"GITHUB_SHA":"b"*40,"GITHUB_RUN_ID":"12","GITHUB_RUN_ATTEMPT":"1"}):
            with self.assertRaises(ValueError):
                images.identity(False)


class TracerouteSynchronizationTests(unittest.TestCase):
    def test_stale_short_trace_and_mistyped_long_command_rejected(self):
        old = ("root@kos:/# traceroute -m 1 192.0.2.10\n"
               "traceroute (Ring 3) to 192.0.2.10\n1  * (timeout)\n"
               "traceroute: destination not reached\nroot@kos:/#")
        self.assertTrue(trace_after_command(old,"traceroute -m 1 192.0.2.10","* (timeout)",True))
        self.assertFalse(trace_after_command(old,"traceroute -m 30 192.0.2.10","traceroute (Ring 3)"))
        bad = old + " raceroute -m 30 192.0.2.10\nraceroute: command not found\nroot@kos:/#"
        self.assertFalse(trace_after_command(bad,"traceroute -m 30 192.0.2.10","traceroute (Ring 3)"))

    def test_stop_requires_fresh_output_and_returned_prompt(self):
        cmd = "traceroute -m 30 192.0.2.10"
        active = "root@kos:/# " + cmd + "\ntraceroute (Ring 3) to 192.0.2.10\n"
        self.assertTrue(trace_after_command(active,cmd,"traceroute (Ring 3)"))
        stopped = active + "traceroute: stopped\n"
        self.assertFalse(trace_after_command(stopped,cmd,"traceroute: stopped",True))
        self.assertTrue(trace_after_command(stopped+"root@kos:/#",cmd,"traceroute: stopped",True))


if __name__ == "__main__":
    unittest.main()
