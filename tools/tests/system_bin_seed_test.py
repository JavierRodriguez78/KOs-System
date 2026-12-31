#!/usr/bin/env python3
"""Host regressions for shared manifest and non-destructive seed initialization."""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from disk_image import initialize
from system_bin import load_manifest, selected_binaries, verify_elf

def reject(action):
    try:
        action()
    except (ValueError, FileNotFoundError):
        return
    raise AssertionError("Expected refusal")

with tempfile.TemporaryDirectory(prefix="system-bin-host-") as raw:
    temp = Path(raw)
    manifest = load_manifest()
    assert manifest["portcheck"].path == "/bin/portcheck.uelf"
    assert manifest["portcheck"].version == 3
    assert manifest["portcheck"].image == "Portcheck"
    assert manifest["portcheck"].capability == "RootTcpDiagnostic"
    assert manifest["traceroute"].path == "/bin/traceroute.uelf"
    assert manifest["traceroute"].image == "Traceroute"
    assert manifest["traceroute"].capability == "TraceDiagnostic"
    assert manifest["traceroute"].enabled == "AlwaysEnabled"
    assert manifest["browser"].path == "/bin/browser.uelf"
    assert manifest["browser"].image == "Browser"
    assert manifest["browser"].capability == "None"
    assert manifest["browser"].enabled == "AlwaysEnabled"
    assert manifest["kcurses"].path == "/bin/kcurses.uelf"
    assert manifest["kcurses"].image == "KCurses"
    assert manifest["kcurses"].capability == "ForegroundConsole"
    assert (manifest["kcurses"].alias, manifest["kcurses"].alias2) == ("kcurses_demo", "kcursers_demo")
    assert "kcurses_demo" not in manifest and "kcursers_demo" not in manifest
    assert manifest["help"].path == "/bin/help.uelf"
    assert manifest["help"].image == "Help"
    assert manifest["help"].capability == "ForegroundConsole"
    assert manifest["kcc-user"].path == "/bin/kcc-user.uelf"
    assert manifest["kcc-user"].image == "KccUser"
    assert manifest["kcc-user"].capability == "ProjectCompiler"
    assert manifest["runuser"].path == "/bin/runuser.uelf"
    assert manifest["runuser"].capability == "RunUserDemo"
    assert manifest["run-kcc-user"].path == "/bin/run-kcc-user.uelf"
    assert manifest["run-kcc-user"].capability == "PrivateExec"
    assert manifest["run-kcc-user"].image == "RunKcc"
    for name in ("ps", "threads"):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].capability == "None"
        assert manifest[name].enabled == "AlwaysEnabled"
    assert manifest["ps"].image == "Ps" and manifest["threads"].image == "Threads"
    for name in ("kill", "suspend", "resume"):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].image == name.capitalize()
        assert manifest[name].capability == "ProcessControl"
    for name in ("sleep", "yield"):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].image == name.capitalize()
        assert manifest[name].capability == "None"
    for name in ("netstats", "rxsnap"):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].image == name.capitalize()
        assert manifest[name].capability == "None"
    assert manifest["cpustat"].path == "/bin/cpustat.uelf"
    assert manifest["cpustat"].image == "Cpustat"
    assert manifest["cpustat"].capability == "CpuTelemetry"
    assert manifest["cpuload"].path == "/bin/cpuload.uelf"
    assert manifest["cpuload"].capability == "CpuLoad"
    assert manifest["cpuload"].image == "Cpuload"
    assert manifest["cpumodel"].path == "/bin/cpumodel.uelf"
    assert manifest["cpumodel"].capability == "None"
    assert manifest["cpumodel"].image == "Cpumodel"
    for name in ("cpuquota", "cpuadapt"):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].capability == "CpuAdmin"
        assert manifest[name].image == name.capitalize()
    for name in ("gpuinfo", "gputri", "gpuscene", "gpucompute"):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].capability == ({"gpuinfo":"GpuInventory","gpucompute":"GpuCompute"}.get(name,"None"))
    for name,image in (("gfxinfo","Gfxinfo"),("logo","Logo"),("logo32","LogoWindow"),("gfxinit","Gfxinit"),("gfxclear","Gfxclear")):
        assert manifest[name].path == f"/bin/{name}.uelf"
        assert manifest[name].capability == "None" and manifest[name].image == image
    assert manifest["ipinfo"].path == "/bin/ipinfo.uelf"
    assert manifest["ipinfo"].capability == "Ipinfo"
    assert manifest["ipinfo"].image == "Ipinfo"
    assert manifest["cursor"].capability == "CursorAdmin" and manifest["cursor"].image == "Cursor"
    assert manifest["cursor"].path == "/bin/cursor.uelf"
    assert manifest["mousedbg"].capability == "None" and manifest["mousedbg"].image == "Mousedbg"
    assert manifest["mousespace"].capability == "MouseAdmin" and manifest["mousespace"].image == "Mousespace"
    assert manifest["mousespace"].path == "/bin/mousespace.uelf"
    for name, image in (("hdainfo", "HdaInfo"), ("hdatone", "HdaTone"), ("pipes","Pipes"), ("mkpipe","Mkpipe"), ("rmpipe","Rmpipe"), ("mqueues","Mqueues"), ("mkmq","Mkmq"), ("rmmq","Rmmq"), ("mqsend","Mqsend"), ("mqrecv","Mqrecv"), ("whoami","Whoami")):
        assert manifest[name].capability == "None" and manifest[name].image == image
        assert manifest[name].path == f"/bin/{name}.uelf"
    for name in ("adduser","passwd"):
        assert manifest[name].capability == "AccountAdmin" and manifest[name].path == f"/bin/{name}.uelf"
    for name in ("su","logout"):
        assert manifest[name].capability == "SessionControl" and manifest[name].path == f"/bin/{name}.uelf"
    assert manifest["ls"].path == "/bin/ls.uelf"
    assert manifest["ls"].alias == "dir"
    assert manifest["ls"].capability == "DirectoryRead" and manifest["ls"].image == "Ls"
    assert not set(("dir", "clear", "cls", "hello", "neofetch")).intersection(manifest)
    assert manifest["logs"].path == "/bin/logs.uelf" and manifest["logs"].alias == ""
    assert manifest["logs"].capability == "LogRead" and manifest["logs"].image == "Logs"
    bad = temp / "manifest.inc"
    bad.write_text('KOS_SYSTEM_BIN("other", "/bin/other.uelf", "", "", 1, DirectoryRead, Ls, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("ls", "/bin/ls.uelf", "dir", "", 1, DirectoryRead, HelloUser, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("other", "/bin/other.uelf", "", "", 1, LogRead, Logs, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("logs", "/bin/logs.uelf", "", "", 1, None, Logs, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("other", "/bin/other.uelf", "", "", 1, MouseAdmin, Mousespace, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("mousespace", "/bin/mousespace.uelf", "", "", 1, MouseAdmin, Mousedbg, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("other", "/bin/other.uelf", "", "", 1, Ipinfo, Ipinfo, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text('KOS_SYSTEM_BIN("ipinfo", "/bin/ipinfo.uelf", "", "", 1, Ipinfo, Portcheck, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    base = 'KOS_SYSTEM_BIN("one", "/bin/one.uelf", "alias", "", 1, None, HelloUser, PortcheckEnabled)\n'
    bad.write_text(base + 'KOS_SYSTEM_BIN("two", "/bin/two.uelf", "alias", "", 1, None, HelloUser, PortcheckEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text(base + 'KOS_SYSTEM_BIN("two", "/bin/two.uelf", "other", "alias", 1, None, HelloUser, AlwaysEnabled)\n')
    reject(lambda: load_manifest(bad))
    bad.write_text(base.replace('"alias", ""', '"alias", "alias"'))
    reject(lambda: load_manifest(bad))
    bad.write_text(base.replace("/bin/one.uelf", "/home/one.uelf"))
    reject(lambda: load_manifest(bad))
    elf = temp / "test.uelf"
    header = bytearray(64)
    header[:7] = b"\x7fELF\x01\x01\x01"
    header[16] = 2; header[18] = 3
    elf.write_bytes(header)
    assert list(selected_binaries([("portcheck", str(elf))]))[0][0] == manifest["portcheck"]
    reject(lambda: list(selected_binaries([("portcheck", str(elf)), ("portcheck", str(elf))])))
    reject(lambda: list(selected_binaries([("unknown", str(elf))])))
    reject(lambda: list(selected_binaries([("dir", str(elf))])))
    header[4] = 2
    elf.write_bytes(header)
    reject(lambda: verify_elf(elf))
    seed, disk = temp / "seed", temp / "disk"
    seed.write_bytes(b"old trusted image")
    initialize(seed, disk)
    disk.write_bytes(b"user persistent data")
    seed.write_bytes(b"new trusted image")
    initialize(seed, disk)
    assert disk.read_bytes() == b"user persistent data" and seed.read_bytes() == b"new trusted image"
print("System /bin seed validation and persistent disk preservation: PASS")
