#!/usr/bin/env python3
"""Key and configure a job-local, bounded ccache; restored config is never read."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import stat
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
KEY_FILES = (
    "CMakeLists.txt", "CMakePresets.json", "kernel/cmake/CMakeLists.txt", "tools/ci_compile.py",
    "tools/ci_ccache.py", "tools/ci_ccache_env.sh", "tools/ci_install_qemu_deps.sh",
    "tools/ci_image_bundle.py", "tools/ci_ring3_shards.py", ".github/workflows/ci-build-images.yml",
    "tools/net_integration_matrix.sh", "tools/browser_runtime_test.py", "tools/vfat_read_test.sh",
    "tools/web_http_build.py", "tools/web_tls_build.py", "tools/web_tls_host_test.py",
    ".github/actions/compile-cache/action.yml",
    ".github/actions/compile-cache-finish/action.yml",
    *(".github/workflows/" + n + ".yml" for n in
      ("net-integration", "portcheck", "ring3", "web-http", "web-tls", "web-renderer")),
)


def command(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT).strip()


def identity(profile):
    if not re.fullmatch(r"[a-z0-9-]{1,60}", profile):
        raise ValueError("invalid cache profile")
    digest = hashlib.sha256()
    def add(value):
        digest.update(str(value).encode() + b"\0")
    add(profile)
    add(platform.machine())
    add(os.environ.get("RUNNER_OS", "local"))
    add(os.environ.get("ImageOS", "local"))
    add(os.environ.get("ImageVersion", "local"))
    add(Path("/etc/os-release").read_text())
    for name in ("ccache", "gcc", "g++", "as", "ld"):
        p = Path(shutil.which(name)).resolve(strict=True)
        add(name)
        with p.open("rb") as f:
            digest.update(hashlib.file_digest(f, "sha256").digest())
        add(command(str(p), "--version"))
    for compiler, component in (("gcc", "cc1"), ("g++", "cc1plus")):
        p = Path(command(compiler, "-print-prog-name=" + component)).resolve(strict=True)
        with p.open("rb") as f:
            digest.update(hashlib.file_digest(f, "sha256").digest())
        add(command(compiler, "-dumpmachine"))
    for name in KEY_FILES:
        add(name)
        digest.update((ROOT / name).read_bytes())
    # ccache itself fingerprints each translation unit, flags and headers.
    return digest.hexdigest()


def safe_cache(path):
    if not path.exists() and not path.is_symlink():
        return True
    if path.is_symlink() or not path.is_dir():
        return False
    total = 0
    for root, dirs, files in os.walk(path, followlinks=False):
        for name in dirs + files:
            entry = Path(root) / name
            info = entry.lstat()
            if stat.S_ISDIR(info.st_mode):
                continue
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                return False
            total += info.st_size
            if total > 160 * 1024**2:
                return False
    return True


def setup(temp, enabled):
    cache = temp / "kos-ccache"
    config = temp / "kos-ccache.conf"
    settings = temp / "kos-ccache.env"
    env = {"KOS_CI_CCACHE": "0"}
    exe = shutil.which("ccache") if enabled else None
    if exe:
        if not safe_cache(cache):
            # Leave suspicious contents quarantined in runner.temp; never read them.
            cache.rename(temp / ("kos-ccache-rejected-" + str(time.time_ns())))
            print("KOS_CCACHE_RESTORE rejected")
        cache.mkdir(exist_ok=True)
        config.write_text("max_size = 96M\ncompiler_check = content\n"
                          "hard_link = false\nfile_clone = false\nsloppiness =\nremote_storage =\n")
        env = {
            "KOS_CI_CCACHE": "1", "KOS_CCACHE_EXECUTABLE": exe,
            "CCACHE_DIR": str(cache), "CCACHE_CONFIGPATH": str(config),
            "CMAKE_C_COMPILER_LAUNCHER": exe, "CMAKE_CXX_COMPILER_LAUNCHER": exe,
        }
        try:
            subprocess.run([exe, "--zero-stats"], check=True, env={**os.environ, **env})
        except (OSError, subprocess.CalledProcessError):
            print("::warning::ccache unavailable; using uncached build")
            env = {"KOS_CI_CCACHE": "0"}
    values = {**{k: "" for k in ("KOS_CCACHE_EXECUTABLE", "CCACHE_DIR", "CCACHE_CONFIGPATH",
                                "CMAKE_C_COMPILER_LAUNCHER", "CMAKE_CXX_COMPILER_LAUNCHER")}, **env}
    settings.write_text("".join(f"export {k}={shlex.quote(v)}\n" for k, v in values.items()))
    if os.environ.get("GITHUB_ENV"):
        with open(os.environ["GITHUB_ENV"], "a") as out:
            out.write("".join(f"{k}={v}\n" for k, v in values.items()))
    print("KOS_CCACHE_ENABLED " + env["KOS_CI_CCACHE"])


def report():
    if os.environ.get("KOS_CI_CCACHE") != "1" or not os.environ.get("KOS_CCACHE_EXECUTABLE"):
        print("KOS_CCACHE_STATS disabled")
        return
    exe = os.environ["KOS_CCACHE_EXECUTABLE"]
    stats = command(exe, "--print-stats")
    values = dict(line.split("\t", 1) for line in stats.splitlines() if "\t" in line)
    wanted = ("direct_cache_hit", "preprocessed_cache_hit", "cache_miss", "cache_size_kibibyte",
              "files_in_cache", "local_storage_hit", "local_storage_miss")
    line = "KOS_CCACHE_STATS " + " ".join(f"{k}={values[k]}" for k in wanted)
    print(line)
    print(command(exe, "--show-stats"))
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as out:
            out.write("\n### Compiler cache\n\n`" + line + "`\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="action", required=True)
    key = sub.add_parser("key")
    key.add_argument("profile")
    conf = sub.add_parser("setup")
    conf.add_argument("temp", type=Path)
    conf.add_argument("--disabled", action="store_true")
    sub.add_parser("report")
    a = p.parse_args()
    if a.action == "key":
        print(identity(a.profile))
    elif a.action == "setup":
        setup(a.temp, not a.disabled)
    else:
        report()
