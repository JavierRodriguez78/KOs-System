#!/usr/bin/env python3
"""Fail-closed #438 inventory and actual seed/embedded-image comparison."""
import argparse
import contextlib
import io
import shutil
import tempfile
import hashlib
from pathlib import Path
import re
import struct
import subprocess
import sys

sys.dont_write_bytecode = True
from system_bin import load_manifest

ROOT = Path(__file__).resolve().parents[1]
# Immutable baseline from 67fc264 (also usable on a shallow CI checkout).
ORIGINAL = frozenset("""
adduser browser cls cpuadapt cpuload cpumodel cpuquota cpustat cursor dir
gfxclear gfxinfo gfxinit gpucompute gpuinfo gpuscene gputri hdainfo hdatone
help kcc-user kcursers_demo kcurses kcurses_demo kill logo logo32 logout mkmq
mkpipe mousedbg mousespace mqrecv mqsend mqueues neofetch netstats passwd pipes
portcheck ps resume rmmq rmpipe run-kcc-user runuser rxsnap sleep sshd su suspend
threads traceroute whoami yield
""".split())
LEGACY = frozenset("""
hello echo ls mkdir memtest pwd cd free lshw clear init cat top ping mac
reboot date shutdown mv tree process_monitor_app hardware_info_app lscpu ifconfig
ss smpbench rm kcc ide gfxtest gfxdemo cube3d audiodemo playwav fputest playogg player
""".split())
RETIRED = frozenset(("hello", "clear", "ls"))
SHELL_ALIASES = {"cls": "clear", "neofetch": "hello"}
EXCLUDED = frozenset(("sshd",))
# Focused functional suites complement the host and help checks.
GROUPS = {
    "ring3-account-admin-test": "adduser passwd su logout",
    "ring3-browser-offline-test": "browser",
    "ring3-clear-test": "cls",
    "ring3-cpu-admin-test": "cpuadapt cpuquota",
    "ring3-cpuload-test": "cpuload",
    "ring3-cpumodel-test": "cpumodel",
    "ring3-cpustat-bin-test": "cpustat",
    "ring3-presentation-bin-test": "cursor gfxclear gfxinfo gfxinit logo logo32 mousedbg mousespace",
    "ring3-user-io-test": "dir",
    "ring3-gpu-bin-test": "gpucompute gpuinfo gputri",
    "ring3-gpu-scene-test": "gpuscene",
    "ring3-hardware-diagnostics-test": "hdainfo hdatone",
    "ring3-help-test": "help neofetch",
    "ring3-kcc-bin-test": "kcc-user",
    "ring3-kcurses-top-test": "kcursers_demo kcurses kcurses_demo",
    "ring3-process-control-test": "kill resume suspend",
    "ring3-mqueue-bin-test": "mkmq mqueues rmmq",
    "ring3-mqueue-payload-test": "mqrecv mqsend",
    "ring3-pipe-bin-test": "mkpipe pipes rmpipe",
    "ring3-net-diag-bin-test": "netstats rxsnap",
    "portcheck-test": "portcheck",
    "ring3-process-bin-test": "ps threads",
    "ring3-runuser-bin-test": "run-kcc-user runuser",
    "ring3-sleep-yield-test": "sleep yield",
    "ring3-sshd-catalog-test": "sshd",
    "ring3-traceroute-test": "traceroute",
    "ring3-whoami-test": "whoami",
}
TESTS = {name: target for target, names in GROUPS.items() for name in names.split()}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def source(relative):
    return (ROOT / relative).read_text(encoding="utf-8")


def block(text, start):
    return text.split(start, 1)[1].split("};", 1)[0]


def inventory():
    manifest = load_manifest()
    aliases = {alias: row.name for row in manifest.values()
               for alias in (row.alias, row.alias2) if alias}
    route_pairs = re.findall(r'^KOS_HELP_ENTRY\("([^"]+)".*, ([A-Z_]+)\)$',
                             source("kernel/user/help_catalog.inc"), re.M)
    routes = dict(route_pairs)
    require(len(routes) == len(route_pairs), "duplicate help name")
    cmake = source("kernel/cmake/CMakeLists.txt")
    apps = re.search(r"set\(KOS_APPS\s+(.*?)\)", cmake, re.S).group(1).split()
    api = source("kernel/src/lib/sysapi.cpp")
    registry = source("kernel/src/console/registry.cpp")
    bundled = set(re.findall(r'"([a-z0-9_-]+)"', block(api, "kBundledApplets[] = {")))
    media = set(re.findall(r'\{"([\w.-]+)", kos_\w+_user_begin',
                           block(api, "kBundledMediaApps[] = {")))
    shell_aliases = {alias: name for name, alias in
                     re.findall(r'\{"([^"]+)", "([^"]+)"\}',
                                block(source("kernel/include/lib/system_bin.hpp"), "ShellAliases[] = {"))}
    names = set(manifest) | set(aliases)
    refs = dict((image, (begin, end)) for image, begin, end in re.findall(
        r"case bin::Image::(\w+):[^:]*?reference\s*=\s*(\w+);\s*end\s*=\s*(\w+);",
        api, re.S))
    require(len(ORIGINAL) == 55 and len(LEGACY) == 37 and not ORIGINAL & LEGACY, "baseline changed")
    require(set(TESTS) == ORIGINAL and sum(len(s.split()) for s in GROUPS.values()) == 55,
            "missing or duplicated focused coverage")
    for target in GROUPS:
        require(f"add_custom_target({target}" in cmake, "missing functional target: " + target)
    require(set(routes) == (ORIGINAL | LEGACY | {"ipinfo", "logs", "webserver", "./archivo.uelf"}) - {"init"},
            "help baseline mismatch; explicitly review new or removed commands")
    require(set(apps) == LEGACY - RETIRED and len(apps) == len(set(apps)), "legacy seed inventory changed")
    require(len({name[:8].casefold() for name in apps}) == len(apps), "8.3 legacy collision")
    require(shell_aliases == SHELL_ALIASES, "shell alias registry mismatch")
    require(names.isdisjoint(bundled | media | set(shell_aliases)), "protected name shadows another dispatcher")
    registered = set(re.findall(r'Register\(\(const int8_t\*\)"([\w.-]+)"', registry))
    require(names & registered <= {"rxsnap"}, "unexpected protected name in builtin registry")
    require({"clear", "hello"} <= registered, "shell alias target not registered")
    require(names == (ORIGINAL - set(SHELL_ALIASES) - EXCLUDED) | {"ls", "ipinfo", "logs", "webserver"},
            "migration inventory incomplete")
    require(set(refs) >= {entry.image for entry in manifest.values()}, "missing immutable image reference")
    require(set(aliases) == {"dir", "kcurses_demo", "kcursers_demo"}, "unexpected installed aliases")
    require("if(KOS_NORMAL_PORTCHECK AND NOT KOS_SPECIAL_PROFILE)" in cmake and
            'option(KOS_NORMAL_PORTCHECK "Package bounded LAN diagnostics in normal images" ON)' in cmake,
            "default normal portcheck profile changed")
    for name, route in routes.items():
        if route == "AUTO":
            require(name in names | bundled | media, "help unresolved: " + name)
    require(routes["sshd"] == "STUB" and routes["kcc"] == "LEGACY", "exception changed")
    return manifest, aliases, routes, apps, refs, bundled | media


def expected_help(graphical=False, disabled=False, root=True):
    manifest, aliases, routes, _, _, embedded = inventory()
    states = {}
    for name, route in routes.items():
        canonical = aliases.get(name, name)
        if canonical in manifest:
            entry = manifest[canonical]
            if disabled and entry.enabled == "PortcheckEnabled":
                state = "Deshabilitado en esta imagen"
            elif graphical and entry.capability == "SessionControl":
                state = "Solo otra consola"
            elif not root and entry.capability in ("RootTcpDiagnostic", "LogRead"):
                state = "Requiere root"
            else:
                state = "Alias /bin (Ring 3)" if name in aliases else "Instalado /bin (Ring 3)"
        elif name in SHELL_ALIASES:
            state = "Alias interno de consola"
        elif route in ("SHELL_BOTH", "ROOT_SHELL", "SHELL_TEXT", "SHELL_GUI"):
            state = ("Solo otra consola" if (graphical and route == "SHELL_TEXT") or
                     (not graphical and route == "SHELL_GUI") else
                     "Requiere root" if not root and route == "ROOT_SHELL" else "Interno de consola")
        elif route == "STUB":
            state = "No implementado (aviso)"
        elif route == "PRIVATE":
            state = "Compilar programa propio"
        elif route == "LEGACY":
            state = "Bloqueado en protegido"
        elif route == "EMBEDDED" or name in embedded:
            state = "Integrado Ring 3"
        else:
            raise ValueError("unclassified help route: " + name)
        states[name] = state
    return states


def elf_header(data):
    require(len(data) >= 52 and data[:7] == b"\x7fELF\x01\x01\x01", "not ELF32 little-endian")
    fields = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    require(fields[1:4] == (2, 3, 1), "not ELF32/i386 ET_EXEC")
    return fields


def embedded_image(kernel, symbols, begin, end):
    start, stop = symbols[begin], symbols[end]
    require(52 <= stop - start <= 2 * 1024**2, "invalid embedded image size: " + begin)
    fields = elf_header(kernel)
    phoff, entsize, count = fields[5], fields[9], fields[10]
    require(entsize == 32 and 0 < count <= 128 and phoff + entsize * count <= len(kernel),
            "invalid kernel program table")
    matches = []
    for i in range(count):
        kind, offset, vaddr, _, filesz, _, _, _ = struct.unpack_from("<8I", kernel, phoff + i*entsize)
        if kind == 1 and vaddr <= start < stop <= vaddr + filesz:
            lo, hi = offset + start - vaddr, offset + stop - vaddr
            require(hi <= len(kernel), "embedded image outside kernel")
            matches.append(kernel[lo:hi])
    require(len(matches) == 1, "embedded image not uniquely file-backed: " + begin)
    return matches[0]


def check_seed(kernel_path, seed, disabled=False):
    manifest, _, _, apps, refs, _ = inventory()
    kernel_path, seed = Path(kernel_path), Path(seed)
    require(kernel_path.is_file() and kernel_path.stat().st_size <= 32*1024**2, "kernel size")
    require(seed.is_file() and seed.stat().st_size == 128*1024**2, "seed size")
    kernel = kernel_path.read_bytes()
    elf_header(kernel)
    symbols = {}
    for line in subprocess.check_output(["nm", "-P", str(kernel_path)], text=True).splitlines():
        pieces = line.split()
        if len(pieces) >= 3 and re.fullmatch(r"[a-fA-F0-9]+", pieces[2]):
            symbols[pieces[0]] = int(pieces[2], 16)
    expected = {name[:8] + ".elf" for name in apps}
    enabled = {name: row for name, row in manifest.items()
               if not (disabled and row.enabled == "PortcheckEnabled")}
    expected |= {row.path.rsplit("/", 1)[1] for row in enabled.values()}
    listing = subprocess.check_output(["mdir", "-b", "-i", str(seed), "::/bin"], text=True).splitlines()
    actual = [line.removeprefix("::/bin/").casefold() for line in listing]
    require(len(actual) == len(set(actual)) and set(actual) == expected,
            f"unexpected /bin entries: missing={sorted(expected-set(actual))}, extra={sorted(set(actual)-expected)}")
    for name, row in sorted(enabled.items()):
        image = subprocess.check_output(["mtype", "-i", str(seed), "::" + row.path])
        elf_header(image)
        trusted = embedded_image(kernel, symbols, *refs[row.image])
        require(image == trusted, "seed differs from immutable kernel image: " + row.path)
        print(f"BIN {name}: ELF32/i386 verified SHA256={hashlib.sha256(image).hexdigest()}")
    for name in sorted(set(manifest) - set(enabled)):
        begin, end = refs[manifest[name].image]
        require(begin not in symbols and end not in symbols, "disabled image still embedded: " + name)
        print(f"BIN {name}: disabled (not packaged)")
    for name in sorted(apps):
        leaf = name[:8] + ".elf"
        elf_header(subprocess.check_output(["mtype", "-i", str(seed), "::/bin/" + leaf]))
        print(f"LEGACY {name}: {leaf}, no protected execution by legacy path")
    print(f"BIN AUDIT PASS: {len(enabled)} verified images, {len(apps)} legacy files, 55 baseline names")


def negative_probes(kernel_path, seed):
    """Only alter a disposable copy. Require the precise failure reason."""
    def rejected(scratch, reason):
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                check_seed(kernel_path, scratch)
        except ValueError as err:
            require(reason in str(err), "wrong audit refusal: " + str(err))
        else:
            raise ValueError("altered seed unexpectedly passed: " + reason)

    with tempfile.TemporaryDirectory(prefix="kos-bin-audit-negative-") as raw:
        directory = Path(raw)
        scratch = directory / "scratch.img"
        shutil.copyfile(seed, scratch)
        original = directory / "ls.uelf"
        foreign = directory / "yield.uelf"
        original.write_bytes(subprocess.check_output(["mtype", "-i", str(seed), "::/bin/ls.uelf"]))
        foreign.write_bytes(subprocess.check_output(["mtype", "-i", str(seed), "::/bin/yield.uelf"]))
        def copy(file, leaf):
            subprocess.run(["mcopy", "-o", "-i", str(scratch), str(file), "::/bin/" + leaf], check=True)
        def remove(leaf):
            subprocess.run(["mdel", "-i", str(scratch), "::/bin/" + leaf], check=True)

        copy(foreign, "ls.uelf")
        rejected(scratch, "seed differs from immutable kernel image: /bin/ls.uelf")
        copy(original, "ls.uelf")
        copy(original, "dir.uelf")
        rejected(scratch, "extra=['dir.uelf']")
        remove("dir.uelf")
        remove("ls.uelf")
        rejected(scratch, "missing=['ls.uelf']")
        copy(original, "ls.uelf")
        subprocess.run(["mren", "-i", str(scratch), "::/bin/traceroute.uelf", "::/bin/tracerou.uelf"], check=True)
        rejected(scratch, "missing=['traceroute.uelf']")
    print("BIN NEGATIVE AUDIT PASS: foreign image, duplicate alias, missing image, truncated VFAT name")


def report():
    manifest, aliases, routes, apps, _, embedded = inventory()
    lines = ["# BIN migration audit (#438)", "",
             "Baseline 67fc264: 55 names without a dedicated executable and 37 packaged legacy apps.",
             "Normal/Docker: 53 verified ELF32/i386 system images, 34 historical ELF files; 51 verified images",
             "when the portcheck profile is disabled. ipinfo, logs and webserver are later additions, not among the original 55.",
             "The following is a reproducible classification and test contract, not a claim that every",
             "functional suite has passed in the current hosted run. The merge gate must pass separately.", "",
             "## Original 55 names", "", "| Command | Result / canonical path | Kernel role | Functional regression |",
             "|---|---|---|---|"]
    for name in sorted(ORIGINAL):
        canonical = aliases.get(name, name)
        if canonical in manifest:
            row = manifest[canonical]
            result = ("Alias → " if name in aliases else "") + row.path
            if name == "yield": result += " (bare name stays shell-owned)"
            if name in ("su", "logout"): result += " (text session broker)"
            role = row.capability
        elif name in SHELL_ALIASES:
            result, role = "Shell alias → " + SHELL_ALIASES[name], "No child grant"
        else:
            result, role = "Excluded: notice only (#209)", "No socket or ELF"
        lines.append(f"| {name} | {result} | {role} | {TESTS[name]} |")
    lines += ["", "## Original 37 packaged applications", "",
              "| Command | Current historical file | Protected mode route |", "|---|---|---|"]
    for name in sorted(LEGACY):
        file = "/bin/" + name[:8] + ".elf" if name in apps else "Retired"
        if name == "ls": route = "/bin/ls.uelf (verified Ring 3)"
        elif name == "init": route = "Boot-only; excluded from scope (#97/#200)"
        elif name == "kcc": route = "Explicit LEGACY only; use kcc-user"
        elif name == "ide": route = "Protected text IDE broker; desktop IDE separate"
        elif name in ("clear", "hello", "cd"): route = "Shell-owned"
        elif name == "mac": route = "Ring 3 status; authenticated shell change"
        elif name in ("reboot", "shutdown"): route = "Root-confirmed power broker"
        elif name == "smpbench" or name in embedded: route = "Embedded Ring 3 / kernel broker"
        else: raise ValueError("legacy row not classified: " + name)
        lines.append(f"| {name} | {file} | {route} |")
    lines += ["", "The protected shell never resolves a bare name by loading these historical Ring 0",
              "files. Explicit legacy mode remains a separate opt-in contract. init boot handling",
              "and the SSH stub are unchanged. No additional paths or capabilities are granted by alias.",
              "", "## Verification and update", "",
              "- The host audit compares the frozen inventory, runtime help catalog, manifest, shell",
              "  alias table, bundled dispatch, seed directory (including full VFAT names), and each",
              "  installed ELF byte with its own immutable reference in the actual kernel ELF.",
              "  The negative audit rejects foreign images, duplicate alias files, missing images",
              "  and truncated VFAT names on a disposable disk copy.",
              "- The help regression checks all 94 catalog rows in normal text and GUI on 1/4 vCPU,",
              "  and disabled-profile text on 1/4 vCPU; it logs a result per original name.",
              "  Existing per-command suites exercise CPL3, permissions, negative",
              "  grants and cleanup; availability alone is not functional or CPL3 evidence.",
              "- Normal and Docker builds use the same seed builder. The Docker build runs the byte",
              "  audit too; its explicit trusted VM entropy setting remains unchanged.",
              "- There is no general POSIX PATH or alias executable. Use a bare command/alias or the",
              "  exact canonical /bin/name.uelf; private marked .uelf files have ordinary permissions.",
              "- A persistent data disk is never overwritten automatically. Back it up and install",
              "  matching known-good system files from the same trusted seed offline; keep user data.",
              "  Missing or altered installed images fail closed; never copy arbitrary writable",
              "  binaries into /bin or fall back to .elf. For a fresh disposable disk, use the new seed.",
              "", "Closure requires successful CI for the new tree and merge of #437 and #438.",
              "This report does not claim physical hardware validation.", ""]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path)
    parser.add_argument("--seed", type=Path)
    parser.add_argument("--disabled", action="store_true")
    parser.add_argument("--negative-probes", action="store_true")
    parser.add_argument("--write-report", action="store_true")
    args = parser.parse_args()
    rendered = report()
    path = ROOT / "kernel/docs/bin-audit.md"
    if args.write_report:
        path.write_text(rendered, encoding="utf-8")
    else:
        require(path.read_text(encoding="utf-8") == rendered, "BIN audit report out of date")
    require(bool(args.kernel) == bool(args.seed), "kernel and seed must be supplied together")
    require(not args.negative_probes or (args.kernel and not args.disabled),
            "negative probes require a complete normal seed")
    if args.kernel:
        check_seed(args.kernel, args.seed, args.disabled)
        if args.negative_probes:
            negative_probes(args.kernel, args.seed)
    else:
        print("BIN source inventory PASS (55 original migration names, 37 original legacy apps)")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as err:
        print("BIN AUDIT FAIL:", err, file=sys.stderr)
        raise SystemExit(1)
