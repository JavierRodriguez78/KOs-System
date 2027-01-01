"""Shared /bin manifest reader for seed construction. The kernel trusts only
its own compiled table and embedded bytes, never this module or disk metadata.
"""
from dataclasses import dataclass
from pathlib import Path
import re
import struct

MANIFEST = Path(__file__).resolve().parents[1] / "kernel/include/lib/system_bin_manifest.inc"
ROW = re.compile(
    r'KOS_SYSTEM_BIN\("([a-z0-9_-]{1,48})", "(/bin/[a-z0-9_-]{1,48}\.uelf)", '
    r'"([a-z0-9_-]{0,48})", "([a-z0-9_-]{0,48})", ([1-9][0-9]*), ([A-Za-z]+), ([A-Za-z]+), ([A-Za-z]+)\)'
)


@dataclass(frozen=True)
class Entry:
    name: str
    path: str
    alias: str
    alias2: str
    version: int
    capability: str
    image: str
    enabled: str


def load_manifest(path=MANIFEST):
    entries = {}
    names, paths = set(), set()
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("//"):
            continue
        row = ROW.fullmatch(line)
        if not row:
            raise ValueError(f"Invalid system /bin manifest row: {line}")
        name, target, alias, alias2, version, capability, image, enabled = row.groups()
        spellings = [value for value in (name, alias, alias2) if value]
        if (target != f"/bin/{name}.uelf" or target.casefold() in paths
                or len(set(spellings)) != len(spellings) or names.intersection(spellings)
                or int(version) > 0xffffffff):
            raise ValueError(f"Ambiguous system /bin manifest: {name}")
        # A new capability/image must be implemented in the kernel and seed
        # validation explicitly, rather than silently accepting a new string.
        if capability not in {"None", "RootTcpDiagnostic", "TraceDiagnostic", "ForegroundConsole", "ProjectCompiler", "RunUserDemo", "PrivateExec", "ProcessControl", "CpuTelemetry", "CpuLoad", "CpuAdmin", "GpuInventory", "GpuCompute", "Ipinfo", "CursorAdmin", "MouseAdmin", "AccountAdmin", "SessionControl", "DirectoryRead", "LogRead", "TcpServer"} or image not in {"HelloUser", "Portcheck", "Traceroute", "Browser", "KCurses", "Help", "KccUser", "RunKcc", "Ps", "Threads", "Kill", "Suspend", "Resume", "Sleep", "Yield", "Netstats", "Rxsnap", "Cpustat", "Cpuload", "Cpumodel", "Cpuquota", "Cpuadapt", "Gpuinfo", "Gputri", "Gpuscene", "Gpucompute", "Ipinfo", "Gfxinfo", "Logo", "LogoWindow", "Gfxinit", "Gfxclear", "Cursor", "Mousedbg", "Mousespace", "HdaInfo", "HdaTone", "Pipes", "Mkpipe", "Rmpipe", "Mqueues", "Mkmq", "Rmmq", "Mqsend", "Mqrecv", "Whoami", "Adduser", "Passwd", "Su", "Logout", "Ls", "Logs", "Webserver"} \
                or enabled not in {"PortcheckEnabled", "AlwaysEnabled"}:
            raise ValueError(f"Unknown system /bin policy: {name}")
        if ((capability == "RootTcpDiagnostic") != (image == "Portcheck")
                or (capability == "RootTcpDiagnostic" and name != "portcheck")
                or (capability == "RunUserDemo" and image != "HelloUser")
                or (capability == "DirectoryRead") != (image == "Ls")
                or (capability == "DirectoryRead" and name != "ls")
                or (capability == "LogRead") != (image == "Logs")
                or (capability == "LogRead" and name != "logs")
                or (capability == "TcpServer") != (image == "Webserver")
                or (capability == "TcpServer" and name != "webserver")
                or (capability == "PrivateExec") != (image == "RunKcc")
                or (capability == "CpuTelemetry") != (image == "Cpustat")
                or (capability == "CpuLoad") != (image == "Cpuload")
                or (capability == "CpuAdmin") != (image in {"Cpuquota", "Cpuadapt"})
                or (capability == "GpuInventory") != (image == "Gpuinfo")
                or (capability == "GpuCompute") != (image == "Gpucompute")
                or (capability == "Ipinfo") != (image == "Ipinfo")
                or (capability == "Ipinfo" and name != "ipinfo")
                or (capability == "CursorAdmin") != (image == "Cursor")
                or (capability == "SessionControl") != (image in {"Su", "Logout"})
                or (capability == "SessionControl" and name != image.lower())
                or (capability == "AccountAdmin") != (image in {"Adduser", "Passwd"})
                or (capability == "MouseAdmin") != (image == "Mousespace")
                or (capability == "MouseAdmin" and name != "mousespace")
                or (capability == "ProcessControl") != (image in {"Kill", "Suspend", "Resume"})
                or (capability == "ProcessControl" and name != image.lower())):
            raise ValueError(f"Invalid executor role/image pairing: {name}")
        entries[name] = Entry(name, target, alias, alias2, int(version), capability, image, enabled)
        names.update(spellings)
        paths.add(target.casefold())
    if not entries:
        raise ValueError("Empty system /bin manifest")
    return entries


def verify_elf(path):
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"Expected regular protected executable: {path}")
    if not 52 <= path.stat().st_size <= 2 * 1024 * 1024:
        raise ValueError(f"Invalid protected executable size: {path}")
    with path.open("rb") as file:
        header = file.read(52)
    if header[:7] != b"\x7fELF\x01\x01\x01" or struct.unpack_from("<HH", header, 16) != (2, 3):
        raise ValueError(f"Expected ELF32/i386 ET_EXEC: {path}")


def selected_binaries(requests):
    manifest = load_manifest()
    selected = set()
    for name, file in requests:
        if name not in manifest or name in selected:
            raise ValueError(f"Unknown or repeated system /bin command: {name}")
        selected.add(name)
        path = Path(file)
        verify_elf(path)
        yield manifest[name], path
