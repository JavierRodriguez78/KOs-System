#!/usr/bin/env python3
"""Run every required Ring 3 target in an isolated shard and verify receipts."""
import argparse
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import time

sys.dont_write_bytecode = True
from ci_image_bundle import PROFILES, ROOT, identity

CPUS = (1, 4)
SHARDS = ("policy", "ide", "process", "compute", "diagnostics")
# Each entry is (profile, existing CMake target, safety ceiling in minutes).
# No target or CPU can be selected by an artifact or by user input.
TARGETS = {
    "policy": (
        ("normal", "ring3-policy-test", 4),
        ("normal", "ring3-clear-test", 4),
        ("normal", "ring3-sshd-catalog-test", 4),
        ("normal", "ring3-net-test", 4),
        ("normal", "ring3-monitor-test", 3),
        ("normal", "ring3-memtest-test", 3),
        ("normal", "ring3-fputest-test", 3),
        ("normal", "ring3-smpbench-test", 3),
        ("normal", "ring3-hardware-test", 3),
        ("normal", "ring3-ping-test", 4),
        ("normal", "ring3-traceroute-test", 7),
        ("ring3-probes", "ring3-process-test", 4),
        ("ring3-probes", "native-queue-desktop-test", 4),
    ),
    "ide": (
        ("normal", "ring3-user-io-test", 6),
        ("normal", "ring3-kcc-ide-test", 4),
        ("normal", "ring3-kcc-bin-test", 7),
        ("normal", "ring3-runuser-bin-test", 8),
        ("ring3-probes", "ring3-kcc-graphics-test", 4),
    ),
    "process": (
        ("normal", "ring3-process-bin-test", 5),
        ("normal", "ring3-process-control-test", 7),
        ("normal", "ring3-sleep-yield-test", 7),
        ("normal", "ring3-pipe-bin-test", 12),
        ("normal", "ring3-mqueue-bin-test", 12),
        ("normal", "ring3-mqueue-payload-test", 12),

        ("normal", "ring3-whoami-test", 12),
        ("normal", "ring3-account-admin-test", 12),
    ),
    "compute": (
        ("normal", "ring3-cpustat-bin-test", 6),
        ("normal", "ring3-cpuload-test", 7),
        ("normal", "ring3-cpumodel-test", 4),
        ("normal", "ring3-gpu-bin-test", 5),
        ("normal", "ring3-gpu-scene-test", 4),
        ("normal", "ring3-presentation-bin-test", 10),
        ("ring3-media", "ring3-media-test", 4),
    ),
    "diagnostics": (
        ("normal", "ring3-net-diag-bin-test", 7),
        ("normal", "ring3-cpu-admin-test", 7),
        ("normal", "telemetry_tests", 4),
        ("normal", "cpu-model-file-test", 4),
    ),
}
ABI_FLAGS = dict.fromkeys(("KOS_RING3_CONTEXT_TEST", "KOS_RING3_FAULT_TEST",
                         "KOS_RING3_UACCESS_TEST", "KOS_RING3_SYSCALL_TEST",
                         "KOS_RING3_ELF_TEST"), "ON")
HOST = (
    ("g++", "c++17", "user_exec_request_test.cpp", "exec-request", ()),
    ("cc", "c11", "process_list_format_test.c", "process-list", ()),
    ("g++", "c++17", "process_control_test.cpp", "process-control", ()),
    ("g++", "c++17", "user_identity_test.cpp", "user-identity", ()),
    ("cc", "c11", "account_admin_test.c", "account-admin", ()),
    ("cc", "c11", "sleep_command_test.c", "sleep-command", ()),
    ("g++", "c++17", "e1000_stats_test.cpp", "e1000-stats", ()),
    ("g++", "c++17", "cpustat_test.cpp", "cpustat", ("-DKOS_TELEMETRY_HOST",)),
    ("cc", "c11", "sched_stats_test.c", "sched-stats", ()),
    ("g++", "c++17", "smp_placement_test.cpp", "smp-placement", ()),
    ("cc", "c11", "cpuload_command_test.c", "cpuload", ()),
)
UNITS = (
    "ci_metrics_test.py", "ci_install_qemu_deps_test.sh", "ci_dependency_cache_test.py",
    "ci_evidence_test.py", "ci_ccache_test.py", "ci_image_bundle_test.py",
    "ci_ring3_shards_test.py", "ci_selection_test.py", "ci_nightly_test.py", "ci_rollout_report_test.py",
    "arch_matrix_test.py",
)
MAX_RECEIPT = 32 * 1024


def targets(cpus, shard):
    if cpus not in CPUS or shard not in SHARDS:
        raise ValueError("unknown Ring 3 shard")
    result = list(TARGETS[shard])
    if shard == "policy" and cpus == 1:
        result.append(("abi", "ring3-syscall-test", 4))
    if shard == "diagnostics" and cpus == 1:
        result.append(("normal", "ring3-hda-audio-quick-test", 6))
    if shard == "diagnostics" and cpus == 4:
        result.extend((("normal", "context-menu-test", 4),
                       ("normal", "ring3-hardware-diagnostics-test", 14)))
    return result


def required(cpus, shard, reuse):
    """Receipt order: CI units, host tests, build/import, targets and postchecks."""
    plan = []
    if shard == "diagnostics":
        if cpus == 1:
            plan += ["unit:" + s for s in UNITS]
            # Pure host binaries do not consume guest vCPU configuration.
            plan += ["host:" + h[3] for h in HOST]
    profiles = []
    for profile, target, _ in targets(cpus, shard):
        if profile not in profiles:
            plan += ["prepare:" + profile]
            profiles.append(profile)
        plan += [profile + ":" + target]
    plan += ["guard:normal"] if "normal" in profiles else []
    if reuse:
        plan += ["verify:" + p for p in profiles if p in PROFILES]
    return plan


def labels():
    return {t for c in CPUS for s in SHARDS for _, t, _ in targets(c, s)} | {
        "ring3-shard", "ring3-receipts", "ring3-unit-tests",
        *("ring3-host-" + h[3] for h in HOST),
        *("ring3-unit-" + s.removesuffix(".py").removesuffix(".sh") for s in UNITS),
    }


def phase(kind, label, minutes, command, env=None):
    subprocess.run([sys.executable, "-B", "tools/ci_phase.py", kind, label, "--limit",
                    str(minutes) + "m", "--", *map(str, command)],
                   check=True, cwd=ROOT, env=env)


def guard_command(kernel):
    return ["bash", "tools/ci_normal_image_guard.sh", str(kernel)]


def run_shard(cpus, shard, root, images, receipt, reuse, execute=phase, get_identity=identity):
    plan = required(cpus, shard, reuse)
    ident = get_identity()
    if root.exists() or receipt.exists() or receipt.is_symlink():
        raise ValueError("shard workspace and receipt must be fresh")
    root.mkdir(parents=True)
    env = dict(os.environ, KOS_QEMU_CPUS=str(cpus), PYTHONDONTWRITEBYTECODE="1")
    # Do not let flags leak into normal profile or across individual probes.
    env.pop("KOS_REQUIRE_SMP_PROBES", None)
    env.pop("KOS_REQUIRE_ABI_PROBES", None)
    completed = []
    started = time.monotonic_ns()

    def step(name, kind, label, minutes, command, overrides=None):
        execute(kind, label, minutes, command, dict(env, **(overrides or {})))
        completed.append(name)

    if shard == "diagnostics":
        if cpus == 1:
            for script in UNITS:
                command = ["bash" if script.endswith(".sh") else sys.executable]
                if script.endswith(".py"):
                    command.append("-B")
                command.append("tools/tests/" + script)
                step("unit:" + script, "test",
                     "ring3-unit-" + script.removesuffix(".py").removesuffix(".sh"),
                     2, command)
            for cc, std, source, name, extra in HOST:
                executable = root / ("host-" + name)
                execute("build", "ring3-host-" + name, 1,
                        [sys.executable, "-B", "tools/ci_compile.py", cc, "-std=" + std,
                         "-Wall", "-Wextra", "-Werror", *extra, "-I", "kernel/include",
                         "tools/tests/" + source, "-o", str(executable)], env)
                step("host:" + name, "test", "ring3-host-" + name, 1, [str(executable)])

    profiles = []
    for profile, target, limit in targets(cpus, shard):
        build = root / profile
        if profile not in profiles:
            if reuse and profile in PROFILES:
                step("prepare:" + profile, "configure",
                     {"normal": "image-normal-import", "ring3-probes": "image-probes-import",
                      "ring3-media": "image-media-import"}[profile], 2,
                     [sys.executable, "-B", "tools/ci_image_bundle.py", "consume",
                      "--profile", profile, "--bundle", str(images / profile),
                      "--build-dir", str(build)])
            else:
                flags = ABI_FLAGS if profile == "abi" else PROFILES[profile]
                execute("configure", "cmake", 2,
                        ["cmake", "-S", ".", "-B", str(build),
                         *("-D" + k + "=" + v for k, v in flags.items())], env)
                step("prepare:" + profile, "build",
                     {"normal": "ring3-normal", "abi": "ring3-abi",
                      "ring3-probes": "ring3-probes", "ring3-media": "ring3-media"}[profile], 4,
                     ["cmake", "--build", str(build), "--parallel", "4", "--target", "iso", "diskimg"])
            profiles.append(profile)
        overrides = {}
        if target == "ring3-process-test":
            overrides["KOS_REQUIRE_SMP_PROBES"] = "1"
        if target == "ring3-syscall-test":
            overrides["KOS_REQUIRE_ABI_PROBES"] = "1"
        step(profile + ":" + target, "build_test", target, limit,
             ["cmake", "--build", str(build), "--parallel", "4", "--target", target], overrides)
    if "normal" in profiles:
        step("guard:normal", "test", "host-test", 1,
             guard_command(root / "normal" / "mykernel.bin"))
    if reuse:
        for profile in profiles:
            if profile in PROFILES:
                step("verify:" + profile, "evidence", "image-postcheck", 1,
                     [sys.executable, "-B", "tools/ci_image_bundle.py", "verify-local",
                      "--profile", profile, "--build-dir", str(root / profile)])
    if completed != plan:
        raise ValueError("incomplete shard plan")
    elapsed = (time.monotonic_ns() - started) // 1_000_000
    result = {"schema": 1, **ident, "cpus": cpus, "shard": shard, "reuse": reuse,
              "result": "pass", "steps": completed, "elapsed_ms": elapsed}
    receipt.parent.mkdir(parents=True, exist_ok=True)
    # Exclusive create; only emitted after every command, guard and postcheck.
    with receipt.open("x") as stream:
        json.dump(result, stream, sort_keys=True)
    print(f"KOS_RING3_SHARD cpus={cpus} shard={shard} elapsed_ms={elapsed} steps={len(completed)}")


def reject_duplicates(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate receipt key")
        result[key] = value
    return result


def verify_receipts(directory, cpus, reuse, ident, combined=False):
    if cpus not in CPUS or directory.is_symlink() or not directory.is_dir():
        raise ValueError("invalid receipt directory")
    expected = {f"kos-ring3-result-{cpus}-{s}" for s in SHARDS}
    allowed = ({f"kos-ring3-result-{c}-{s}" for c in CPUS for s in SHARDS}
               if combined else expected)
    if {p.name for p in directory.iterdir()} != allowed:
        raise ValueError("missing or unexpected shard receipts")
    rows = []
    fields = {"schema", "revision", "run_id", "attempt", "cpus", "shard", "reuse",
              "result", "steps", "elapsed_ms"}
    for shard in SHARDS:
        folder = directory / f"kos-ring3-result-{cpus}-{shard}"
        if folder.is_symlink() or not folder.is_dir() or {p.name for p in folder.iterdir()} != {"receipt.json"}:
            raise ValueError("invalid receipt folder " + shard)
        path = folder / "receipt.json"
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_size > MAX_RECEIPT:
            raise ValueError("invalid receipt file " + shard)
        data = json.loads(path.read_text(), object_pairs_hook=reject_duplicates)
        if not isinstance(data, dict) or set(data) != fields:
            raise ValueError("invalid receipt schema " + shard)
        if (type(data["schema"]) is not int or data["schema"] != 1 or
                data["revision"] != ident["revision"] or data["run_id"] != ident["run_id"] or
                type(data["attempt"]) is not int or not 1 <= data["attempt"] <= ident["attempt"] or
                type(data["cpus"]) is not int or data["cpus"] != cpus or data["shard"] != shard or
                data["reuse"] is not reuse or data["result"] != "pass" or
                data["steps"] != required(cpus, shard, reuse) or
                type(data["elapsed_ms"]) is not int or not 0 <= data["elapsed_ms"] <= 3_600_000):
            raise ValueError("invalid or incomplete shard evidence " + shard)
        rows.append((shard, len(data["steps"]), data["elapsed_ms"], data["attempt"]))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    run = sub.add_parser("run")
    run.add_argument("--cpus", type=int, choices=CPUS, required=True)
    run.add_argument("--shard", choices=SHARDS, required=True)
    run.add_argument("--workspace", type=Path, required=True)
    run.add_argument("--images", type=Path, required=True)
    run.add_argument("--receipt", type=Path, required=True)
    check = sub.add_parser("verify")
    check.add_argument("--cpus", type=int, choices=CPUS, required=True)
    check.add_argument("--directory", type=Path, required=True)
    both = sub.add_parser("verify-all")
    both.add_argument("--directory", type=Path, required=True)
    args = parser.parse_args()
    reuse = os.environ.get("KOS_CI_REUSE_IMAGES", "1") != "0"
    try:
        if args.action == "run":
            run_shard(args.cpus, args.shard, args.workspace, args.images, args.receipt, reuse)
        else:
            combined = args.action == "verify-all"
            ident = identity()
            for cpus in CPUS if combined else (args.cpus,):
                rows = verify_receipts(args.directory, cpus, reuse, ident, combined=combined)
                label = "Ring 3 isolation" if combined else "Ring 3 shard receipts"
                print(f"**{label} ({cpus} vCPU): PASS — {len(rows)}/{len(SHARDS)} required shards**")
                if not combined:
                    print("Single CPU evidence only; CI coverage requires verify-all.")
                print("| Shard | Completed steps | Test/build minutes* | Attempt |")
                print("|---|---:|---:|---:|")
                for shard, count, elapsed, attempt in rows:
                    print(f"| {shard} | {count} | {elapsed/60000:.2f} | {attempt} |")
                print(f"Longest shard payload: {max(r[2] for r in rows)/60000:.2f} min; "
                      f"total shard payload: {sum(r[2] for r in rows)/60000:.2f} min.")
                print("* Excludes runner queue/setup/dependencies/transfer; actual runner times in ci_metrics.py.")
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"Ring 3 shard failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
