"""Choose and verify the accelerator without falling back or starting a guest."""
import errno
import json
import os
import subprocess
import sys


def selected():
    value = os.environ.get("KOS_QEMU_ACCEL", "tcg")
    if value not in ("tcg", "kvm"):
        raise ValueError("KOS_QEMU_ACCEL must be tcg or kvm")
    return value


def preflight(mode):
    if mode == "kvm":
        try:
            fd = os.open("/dev/kvm", os.O_RDWR | os.O_CLOEXEC)
        except OSError as err:
            if err.errno in (errno.ENOENT, errno.EACCES, errno.EPERM, errno.ENODEV):
                print(f"KVM NOT RUN: /dev/kvm: {err.strerror}. No guest was started.", file=sys.stderr)
                return 77
            raise
        os.close(fd)

    requests = "".join(json.dumps({"execute": command, "id": command}) + "\n"
                       for command in ("qmp_capabilities", "query-kvm", "quit"))
    proc = subprocess.run(
        ["qemu-system-i386", "-accel", mode, "-machine", "pc", "-S", "-nodefaults",
         "-display", "none", "-serial", "none", "-monitor", "none", "-nic", "none",
         "-qmp", "stdio"], input=requests, text=True, capture_output=True, timeout=10,
    )
    if proc.returncode:
        print(f"QEMU {mode.upper()} preflight failed before guest execution: "
              f"{proc.stderr.strip() or proc.returncode}", file=sys.stderr)
        return 1
    try:
        replies = [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]
    except json.JSONDecodeError:
        print(f"QMP returned malformed data; {mode.upper()} was not verified", file=sys.stderr)
        return 1
    if not all(isinstance(reply, dict) for reply in replies):
        print(f"QMP returned an invalid object; {mode.upper()} was not verified", file=sys.stderr)
        return 1
    result = next((r.get("return") for r in replies if r.get("id") == "query-kvm"), None)
    if not isinstance(result, dict) or result.get("enabled") is not (mode == "kvm"):
        print(f"QMP did not confirm the requested accelerator: {mode}", file=sys.stderr)
        return 1
    print(f"QEMU accelerator verified: {mode.upper()} (no guest boot, no fallback)", flush=True)
    return 0


if __name__ == "__main__":
    try:
        if sys.argv[1:] != ["--preflight"]:
            raise ValueError("usage: qemu_accel.py --preflight (KOS_QEMU_ACCEL=tcg|kvm)")
        raise SystemExit(preflight(selected()))
    except (ValueError, OSError, subprocess.TimeoutExpired) as err:
        print(f"QEMU accelerator preflight failed: {err}", file=sys.stderr)
        raise SystemExit(2)
