#!/usr/bin/env python3
"""Seal and consume exact, run-local KOs build profiles. No external caches."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
PROFILES = {
    "normal": {},
    "ring3-probes": dict.fromkeys(("KOS_RING3_PAGING_TEST", "KOS_RING3_TSS_TEST",
                                  "KOS_RING3_SMP_TEST", "KOS_RING3_PROCESS_TEST",
                                  "KOS_RING3_KCC_TEST", "KOS_NATIVE_QUEUE_DESKTOP_TEST"), "ON"),
    "ring3-media": {"KOS_RING3_MEDIA_TEST": "ON"},
}
# The policy test also injects the original compiled ELF fixture.
FILES = {
    "mykernel.iso": ("mykernel.iso", 64 * 1024**2),
    "mykernel.bin": ("mykernel.bin", 32 * 1024**2),
    "kos-seed.img": ("images/kos-seed.img", 128 * 1024**2),
    "hello-user.elf": ("kernel/cmake/hello-user.elf", 2 * 1024**2),
}
MANIFEST = "manifest.json"
LOCAL_MANIFEST = "ci-image-manifest.json"
MAX_MANIFEST = 64 * 1024


def run(*args, **kw):
    return subprocess.run(args, check=True, **kw)


def output(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT).strip()


def identity(check_clean=True):
    head = output("git", "-C", str(ROOT), "rev-parse", "HEAD")
    hosted_id = os.environ.get("GITHUB_RUN_ID") or os.environ.get("KOS_CI_RUN_ID")
    if hosted_id or os.environ.get("GITHUB_ACTIONS") == "true":
        expected = os.environ.get("GITHUB_SHA") or os.environ.get("KOS_CI_REVISION")
        run_id = hosted_id
        attempt = os.environ.get("GITHUB_RUN_ATTEMPT") or os.environ.get("KOS_CI_ATTEMPT")
        if not (expected and run_id and attempt):
            raise ValueError("incomplete hosted image identity")
    else:
        expected = head
        run_id = os.environ.get("KOS_IMAGE_RUN_ID")
        attempt = "1"
    if not re.fullmatch(r"[0-9a-f]{40}", head) or head != expected:
        raise ValueError("checkout revision mismatch")
    if not run_id or not re.fullmatch(r"[1-9][0-9]{0,15}", run_id):
        raise ValueError("run identity required")
    if not re.fullmatch(r"[1-9][0-9]{0,6}", attempt):
        raise ValueError("invalid run attempt")
    if check_clean:
        run("git", "-C", str(ROOT), "diff", "--quiet", "HEAD", "--")
        if output("git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard"):
            raise ValueError("untracked source files in image checkout")
    return {"revision": head, "run_id": run_id, "attempt": int(attempt)}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def toolchain():
    # Fingerprint actual build tools, not only a runner label. GCC backend
    # changes must invalidate even if the driver executable is unchanged.
    names = ("gcc", "g++", "ld", "as", "cmake", "grub-mkrescue",
             "xorriso", "mformat", "mkfs.fat", "python3")
    result = {"machine": platform.machine(), "os": digest(Path("/etc/os-release"))}
    for name in names:
        found = shutil.which(name)
        if not found:
            raise ValueError("missing image tool: " + name)
        result[name] = digest(Path(found).resolve(strict=True))
    for cc, component in (("gcc", "cc1"), ("g++", "cc1plus")):
        result[component] = digest(Path(output(cc, "-print-prog-name=" + component)).resolve(strict=True))
        result[cc + "-version"] = output(cc, "-dumpfullversion")
    # GRUB modules and system headers are packaged separately from executables.
    result["packages"] = output("dpkg-query", "-W", "-f=${Package}=${Version}\\n",
                                "grub-common", "grub-pc-bin", "libc6-dev", "mtools", "dosfstools", "xorriso")
    return result


def cache_config(build, profile, consumer):
    if profile not in PROFILES:
        raise ValueError("unknown image profile")
    cache = {}
    for line in (build / "CMakeCache.txt").read_text().splitlines():
        match = re.fullmatch(r"([^#/:][^:]*):([^=]+)=(.*)", line)
        if match:
            name, kind, value = match.groups()
            cache[name] = (kind, value)
    defaults = {}
    for file in (ROOT / "CMakeLists.txt", ROOT / "kernel/cmake/CMakeLists.txt"):
        for name, value in re.findall(r'option\((KOS_[A-Z0-9_]+)\s+"[^"]*"\s+(ON|OFF)\)', file.read_text()):
            defaults[name] = value
    defaults.update(PROFILES[profile])
    actual = {k: v for k, (t, v) in cache.items() if k.startswith("KOS_") and t == "BOOL"}
    if defaults != actual:
        raise ValueError("CMake fixture options do not match selected profile")
    for key, expected in (("KOS_CPUS", "4"), ("KOS_AUDIO", "off"),
                         ("KOS_CI_PREBUILT_PROFILE", profile if consumer else "")):
        if cache.get(key, ("", None))[1] != expected:
            raise ValueError("unexpected CMake profile setting: " + key)
    # No external toolchain/sysroot is part of these hosted GCC profiles.
    for key in ("CMAKE_TOOLCHAIN_FILE", "CMAKE_SYSROOT", "CMAKE_SYSROOT_COMPILE", "CMAKE_SYSROOT_LINK",
                "CMAKE_C_COMPILER_TARGET", "CMAKE_CXX_COMPILER_TARGET",
                "CMAKE_C_COMPILER_EXTERNAL_TOOLCHAIN", "CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN"):
        if cache.get(key, ("", ""))[1]:
            raise ValueError("unapproved toolchain setting: " + key)
    # Include every compiler and linker flags cache entry and generator;
    # all non-cache flags also follow the exact revision's CMake definitions.
    settings = {k: v for k, (_, v) in cache.items()
                if re.fullmatch(r"CMAKE_(?:C|CXX|ASM|EXE_LINKER|SHARED_LINKER|MODULE_LINKER|STATIC_LINKER)_FLAGS(?:_.*)?", k)
                or k in ("CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER", "CMAKE_ASM_COMPILER",
                         "CMAKE_BUILD_TYPE", "CMAKE_GENERATOR", "CMAKE_LINKER")}
    for key, compiler in (("CMAKE_C_COMPILER", "gcc"), ("CMAKE_CXX_COMPILER", "g++"),
                          ("CMAKE_ASM_COMPILER", "gcc")):
        configured = Path(cache.get(key, ("", ""))[1]).resolve(strict=True)
        if configured != Path(shutil.which(compiler)).resolve(strict=True):
            raise ValueError("unexpected compiler for shared CI image: " + key)
    if cache.get("CMAKE_GENERATOR", ("", ""))[1] != "Unix Makefiles":
        raise ValueError("unexpected build generator")
    return {"options": actual, "flags": settings, "cpu_default": "4", "audio": "off"}


def regular(path, max_size):
    # Reject symlinks, device files, hard links and oversized inputs.
    info = path.lstat()
    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or not 0 < info.st_size <= max_size:
        raise ValueError("invalid artifact file: " + path.name)
    return info.st_size


def file_info(path, name):
    size = regular(path, FILES[name][1])
    if name == "kos-seed.img" and size != 128 * 1024**2:
        raise ValueError("unexpected FAT32 seed size")
    return {"size": size, "sha256": digest(path)}


def load_manifest(path):
    regular(path, MAX_MANIFEST)
    def unique(pairs):
        obj = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError("duplicate manifest key")
            obj[k] = v
        return obj
    return json.loads(path.read_text(), object_pairs_hook=unique)


def verify_manifest(manifest, profile, current, config, tools):
    if set(manifest) != {"schema", "profile", "identity", "config", "toolchain", "files"}:
        raise ValueError("invalid image manifest fields")
    if manifest["schema"] != 1 or manifest["profile"] != profile:
        raise ValueError("image profile mismatch")
    recorded = manifest["identity"]
    if (set(recorded) != {"revision", "run_id", "attempt"} or
        recorded["revision"] != current["revision"] or recorded["run_id"] != current["run_id"] or
        type(recorded["attempt"]) is not int or not 0 < recorded["attempt"] <= current["attempt"]):
        raise ValueError("artifact run/revision/attempt mismatch")
    if manifest["config"] != config or manifest["toolchain"] != tools:
        raise ValueError("artifact configuration or toolchain mismatch")
    if set(manifest["files"]) != set(FILES):
        raise ValueError("artifact payload mismatch")


def verify_files(manifest, directory, local=False):
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError("artifact directory must be real")
    if not local and {p.name for p in directory.iterdir()} != set(FILES) | {MANIFEST}:
        raise ValueError("unexpected artifact entries")
    for name, (relative, _) in FILES.items():
        p = directory / (relative if local else name)
        if p.parent.is_symlink() or p.parent.parent.is_symlink():
            raise ValueError("linked artifact parent")
        if local and p.stat().st_mode & 0o222:
            raise ValueError("consumer payload is not read-only: " + name)
        if file_info(p, name) != manifest["files"][name]:
            raise ValueError("artifact hash or size mismatch: " + name)


def check_image_payload(build, profile):
    # Never label a different kernel as the ISO being executed.
    with tempfile.TemporaryDirectory(prefix="kos-iso-payload-") as work:
        extracted = Path(work) / "kernel.bin"
        run("xorriso", "-osirrox", "on", "-indev", str(build / "mykernel.iso"),
            "-extract", "/boot/mykernel.bin", str(extracted),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if digest(extracted) != digest(build / "mykernel.bin"):
            raise ValueError("ISO kernel does not match verified binary")
    if profile == "normal":
        run("bash", str(ROOT / "tools/ci_normal_image_guard.sh"), str(build / "mykernel.bin"))
    elif profile == "ring3-media":
        if "kos_media_user_begin" not in output("nm", str(build / "mykernel.bin")):
            raise ValueError("media fixture missing")
    run("fsck.fat", "-n", str(build / "images/kos-seed.img"), stdout=subprocess.DEVNULL)


def configure(build, profile, consumer=False):
    if build.exists() or build.is_symlink():
        raise ValueError("the image build directory must be fresh")
    args = [f"-D{k}={v}" for k, v in PROFILES[profile].items()]
    if consumer:
        args.append(f"-DKOS_CI_PREBUILT_PROFILE={profile}")
    run("cmake", "-S", str(ROOT), "-B", str(build), "-G", "Unix Makefiles", *args)


def seal(build, bundle, profile):
    current = identity()
    config = cache_config(build, profile, False)
    check_image_payload(build, profile)
    if bundle.exists():
        raise ValueError("bundle output already exists")
    bundle.mkdir(parents=True)
    metadata = {}
    for name, (rel, _) in FILES.items():
        source = build / rel
        metadata[name] = file_info(source, name)
        shutil.copyfile(source, bundle / name)
        (bundle / name).chmod(0o444)
    manifest = {"schema": 1, "profile": profile, "identity": current,
                "config": config, "toolchain": toolchain(), "files": metadata}
    (bundle / MANIFEST).write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    (bundle / MANIFEST).chmod(0o444)
    verify_files(manifest, bundle)
    print(f"KOS_IMAGE_SEALED profile={profile} bytes={sum(x['size'] for x in metadata.values())}", flush=True)


def consume(bundle, build, profile):
    started = time.monotonic()
    current = identity()
    # Read only exact file names from the downloaded artifact.
    if bundle.is_symlink() or not bundle.is_dir():
        raise ValueError("artifact directory must be real")
    manifest = load_manifest(bundle / MANIFEST)
    # Check hashes before configuring or copying anything from the bundle.
    verify_files(manifest, bundle)
    configure(build, profile, True)
    verify_manifest(manifest, profile, current, cache_config(build, profile, True), toolchain())
    for name, (rel, _) in FILES.items():
        dst = build / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.exists() or dst.is_symlink():
            raise ValueError("consumer output already exists")
        shutil.copyfile(bundle / name, dst)
        dst.chmod(0o444)
    p = build / LOCAL_MANIFEST
    p.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    p.chmod(0o444)
    verify_files(manifest, build, True)
    print(f"KOS_IMAGE_REUSED profile={profile} bytes={sum(x['size'] for x in manifest['files'].values())} elapsed_ms={int((time.monotonic()-started)*1000)}", flush=True)


def verify_local(build, profile):
    manifest = load_manifest(build / LOCAL_MANIFEST)
    verify_manifest(manifest, profile, identity(False), cache_config(build, profile, True), toolchain())
    verify_files(manifest, build, True)


def verify_produced(bundle, build, profile):
    """Check that the original locally built input was not changed by a guest."""
    if bundle.is_symlink() or not bundle.is_dir():
        raise ValueError("artifact directory must be real")
    manifest = load_manifest(bundle / MANIFEST)
    verify_manifest(manifest, profile, identity(False), cache_config(build, profile, False), toolchain())
    verify_files(manifest, bundle)
    for name, (rel, _) in FILES.items():
        if file_info(build / rel, name) != manifest["files"][name]:
            raise ValueError("producer image changed: " + name)


def build_many(directory, bundle, profiles):
    if not profiles or len(profiles) != len(set(profiles)) or not set(profiles) <= PROFILES.keys():
        raise ValueError("invalid build profile list")
    identity()
    if directory.exists() or directory.is_symlink() or bundle.exists() or bundle.is_symlink():
        raise ValueError("producer build and artifact directories must be fresh")
    for profile in profiles:
        start = time.monotonic()
        build = directory / profile
        configure(build, profile)
        run("cmake", "--build", str(build), "--parallel", "4", "--target", "iso", "diskimg")
        seal(build, bundle / profile, profile)
        print(f"KOS_IMAGE_BUILT profile={profile} elapsed_ms={int((time.monotonic()-start)*1000)}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    a = sub.add_parser("build")
    a.add_argument("--profiles", required=True)
    a.add_argument("--build-dir", type=Path, required=True)
    a.add_argument("--bundle", type=Path, required=True)
    for name in ("seal", "consume", "verify-local", "verify-produced", "configure"):
        p = sub.add_parser(name)
        p.add_argument("--profile", choices=PROFILES, required=True)
        p.add_argument("--build-dir", type=Path, required=True)
        if name in ("seal", "consume", "verify-produced"):
            p.add_argument("--bundle", type=Path, required=True)
    a = parser.parse_args()
    if a.action == "build":
        build_many(a.build_dir, a.bundle, a.profiles.split(","))
    elif a.action == "seal":
        seal(a.build_dir, a.bundle, a.profile)
    elif a.action == "consume":
        consume(a.bundle, a.build_dir, a.profile)
    elif a.action == "verify-local":
        verify_local(a.build_dir, a.profile)
    elif a.action == "verify-produced":
        verify_produced(a.bundle, a.build_dir, a.profile)
    else:
        configure(a.build_dir, a.profile)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        print(f"CI image verification failed: {error}", file=sys.stderr)
        sys.exit(1)
