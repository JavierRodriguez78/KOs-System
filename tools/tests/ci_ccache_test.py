#!/usr/bin/env python3
"""Exercise actual ccache where available, and policy/fallback on every host."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ci_ccache
import ci_compile

CCACHE = shutil.which("ccache")


class PolicyTest(unittest.TestCase):
    def test_split_preserves_sources_and_flags(self):
        pattern = ["-std=c11", "-I", "inc", "-fsanitize=address,undefined",
                   "-no-pie", "a.c", "b.c", "-lm", "-o", "test"]
        sources, flags, output = ci_compile.split_plan(pattern)
        self.assertEqual([pattern[i] for i in sources], ["a.c", "b.c"])
        self.assertEqual(flags, pattern[:5])
        self.assertEqual(pattern[output], "test")

    def test_unknown_commands_not_rewritten(self):
        for flag in ("-flto", "-r", "-fsyntax-only", "-x", "@response", "-save-temps"):
            self.assertIsNone(ci_compile.split_plan([flag, "a.c", "-o", "out"]))

    def test_disable_original_driver(self):
        with patch.dict(os.environ, {"KOS_CI_CCACHE": "0"}), patch("subprocess.run") as run:
            ci_compile.host_compile("gcc", "-O2", "hello.c", "-o", "hello")
            run.assert_called_once_with(["gcc", "-O2", "hello.c", "-o", "hello"], check=True)

    def test_cache_rejects_symlink_and_hardlink(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            cache = root / "cache"
            cache.mkdir()
            self.assertTrue(ci_ccache.safe_cache(cache))
            outside = root / "outside"
            outside.write_text("untrusted")
            link = cache / "link"
            link.symlink_to(outside)
            self.assertFalse(ci_ccache.safe_cache(cache))
            link.unlink()
            os.link(outside, link)
            self.assertFalse(ci_ccache.safe_cache(cache))

    def test_workflow_policy(self):
        root = ci_ccache.ROOT
        save = (root / ".github/actions/compile-cache-finish/action.yml").read_text()
        self.assertIn("github.event_name == 'push'", save)
        self.assertIn("github.ref == 'refs/heads/main'", save)
        for name in ("ring3", "net-integration", "portcheck", "web-http", "web-tls", "web-renderer"):
            text = (root / ".github/workflows" / (name + ".yml")).read_text()
            self.assertIn("contents: read", text)
            self.assertNotIn("pull_request_target", text)
            self.assertIn("uses: ./.github/actions/compile-cache", text)


@unittest.skipUnless(CCACHE, "ccache not installed; clean-build policy tested")
class RealCacheTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="kos-ccache-test-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        env = {k: v for k, v in os.environ.items() if not k.startswith("CCACHE_")}
        env.pop("GITHUB_ENV", None)
        with patch.dict(os.environ, env, clear=True):
            ci_ccache.setup(self.root, True)
        config = self.root / "kos-ccache.conf"
        self.assertTrue(config.is_file())
        self.env = {**env, "CCACHE_DIR": str(self.root / "kos-ccache"),
                    "CCACHE_CONFIGPATH": str(config), "KOS_CCACHE_EXECUTABLE": CCACHE,
                    "KOS_CI_CCACHE": "1"}
        self.header = self.root / "value.h"
        self.source = self.root / "a.c"
        self.header.write_text("#define VALUE 5\n")
        self.source.write_text('#include "value.h"\n#ifdef KOS_RING3_MEDIA_TEST\nint value(void){return VALUE+1;}\n#else\nint value(void){return VALUE;}\n#endif\n')
        for p in (self.header, self.source):
            os.utime(p, (1000000000, 1000000000))

    def stats(self):
        s = subprocess.check_output([CCACHE, "--print-stats"], text=True, env=self.env)
        return {k: int(v) for k, v in (line.split("\t") for line in s.splitlines())}

    def compile(self, *flags, compiler="gcc", namespace=None):
        obj = self.root / "a.o"
        env = dict(self.env)
        if namespace:
            env["CCACHE_NAMESPACE"] = namespace
        subprocess.run([CCACHE, compiler, "-O2", *flags, "-c", self.source, "-o", obj],
                       check=True, env=env)
        return obj.read_bytes()

    def hits(self):
        s = self.stats()
        return s["direct_cache_hit"] + s["preprocessed_cache_hit"]

    def test_cold_warm_header_flags_namespace(self):
        cold = self.compile()
        self.assertEqual(self.stats()["cache_miss"], 1)
        self.assertEqual(cold, self.compile())
        self.assertEqual(self.hits(), 1)
        self.header.write_text("#define VALUE 8\n")
        os.utime(self.header, (1000000001, 1000000001))
        changed = self.compile()
        self.assertNotEqual(cold, changed)
        self.assertEqual(self.stats()["cache_miss"], 2)
        guest = self.compile("-m32", "-ffreestanding")
        self.assertEqual(guest[:5], b"\x7fELF\x01")
        self.assertEqual(changed[:5], b"\x7fELF\x02")
        self.assertEqual(self.stats()["cache_miss"], 3)
        self.compile("-m32", "-ffreestanding", "-DKOS_RING3_MEDIA_TEST")
        self.assertEqual(self.stats()["cache_miss"], 4)
        self.compile(namespace="kos-probe")
        self.assertEqual(self.stats()["cache_miss"], 5)

    def test_compiler_content_invalidation(self):
        wrapper = self.root / "gcc"
        wrapper.write_text("#!/bin/sh\nexec /usr/bin/gcc \"$@\"\n")
        wrapper.chmod(0o755)
        self.compile(compiler=str(wrapper))
        self.compile(compiler=str(wrapper))
        self.assertEqual(self.hits(), 1)
        wrapper.write_text("#!/bin/sh\n# version 2\nexec /usr/bin/gcc \"$@\"\n")
        self.compile(compiler=str(wrapper))
        self.assertEqual(self.stats()["cache_miss"], 2)

    def test_corrupt_result_rebuilt(self):
        cold = self.compile()
        cache = self.root / "kos-ccache"
        results = [p for p in cache.rglob("*") if p.is_file() and p.name.endswith("R")]
        self.assertEqual(len(results), 1)
        results[0].write_bytes(b"deliberately damaged cache result")
        self.assertEqual(cold, self.compile())
        self.assertEqual(self.hits(), 0)
        self.assertGreaterEqual(self.stats()["cache_miss"], 2)

    def test_key_profile_and_runner_identity(self):
        first = ci_ccache.identity("normal")
        self.assertNotEqual(first, ci_ccache.identity("probe"))
        with patch.dict(os.environ, {"ImageVersion": "different-runner-image"}):
            self.assertNotEqual(first, ci_ccache.identity("normal"))
        with self.assertRaises(ValueError):
            ci_ccache.identity("../outside")

    def test_host_compile_and_real_link(self):
        main = self.root / "main.c"
        main.write_text("int value(void); int main(void){return value()!=5;}\n")
        os.utime(main, (1000000000, 1000000000))
        out = self.root / "host-test"
        with patch.dict(os.environ, self.env, clear=True):
            for _ in range(2):
                ci_compile.host_compile("gcc", "-O2", self.source, main, "-o", out)
                subprocess.run([out], check=True)
        self.assertEqual(self.stats()["cache_miss"], 2)
        self.assertEqual(self.hits(), 2)


if __name__ == "__main__":
    unittest.main()
