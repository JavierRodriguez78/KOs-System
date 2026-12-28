#!/usr/bin/env python3
"""Check the real protected cube3d ELF embedded in the verified kernel.

CI image consumers have mykernel.bin and the matching ISO, but not the
intermediate cube3d-user.elf. Extract the exact bounded, file-backed symbol
range from the kernel's ELF32 load segment before checking its symbols.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ELF_HEADER = struct.Struct("<16sHHIIIIIHHHHHH")
PROGRAM_HEADER = struct.Struct("<IIIIIIII")
MAX_DEMO = 2 * 1024 * 1024


def symbols(nm, path):
    result = {}
    for line in subprocess.check_output([nm, "-P", str(path)], text=True).splitlines():
        fields = line.split()
        if len(fields) >= 3:
            try:
                address = int(fields[2], 16)
            except ValueError:
                continue
            result.setdefault(fields[0], []).append((fields[1], address))
    return result


def unique_symbol(table, name, kinds):
    entries = table.get(name, [])
    if len(entries) != 1 or entries[0][0] not in kinds:
        raise ValueError(f"missing or incorrect symbol {name}: {entries}")
    return entries[0][1]


def embedded_elf(nm, kernel):
    table = symbols(nm, kernel)
    start = unique_symbol(table, "kos_cube3d_user_begin", ("R",))
    end = unique_symbol(table, "kos_cube3d_user_end", ("R",))
    length = end - start
    if not 0 < length <= MAX_DEMO:
        raise ValueError("invalid embedded cube3d length")
    with kernel.open("rb") as stream:
        size = kernel.stat().st_size
        raw = stream.read(ELF_HEADER.size)
        if len(raw) != ELF_HEADER.size:
            raise ValueError("truncated kernel header")
        ident, kind, machine, version, _, phoff, _, _, ehsize, phentsize, phnum, _, _, _ = ELF_HEADER.unpack(raw)
        if (ident[:7] != b"\x7fELF\x01\x01\x01" or kind != 2 or machine != 3 or version != 1
                or ehsize != ELF_HEADER.size or phentsize != PROGRAM_HEADER.size
                or not 1 <= phnum <= 128 or phoff < ehsize or phoff + phnum * phentsize > size):
            raise ValueError("invalid ELF32/i386 kernel header")
        offsets = []
        stream.seek(phoff)
        for _ in range(phnum):
            p_type, offset, vaddr, _, filesz, memsz, flags, _ = PROGRAM_HEADER.unpack(stream.read(phentsize))
            if p_type != 1:  # PT_LOAD
                continue
            if (filesz > memsz or offset + filesz > size
                    or vaddr + memsz > 0x100000000):
                raise ValueError("invalid kernel load segment")
            if start >= vaddr and end <= vaddr + filesz:
                if flags & 2 or not flags & 4:
                    raise ValueError("embedded demo is not read-only")
                offsets.append(offset + start - vaddr)
        if len(offsets) != 1:
            raise ValueError("embedded cube3d is not in exactly one file-backed segment")
        stream.seek(offsets[0])
        data = stream.read(length)
    if len(data) != length or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("missing or truncated embedded ELF32")
    return data


def check_adapter(nm, path):
    table = symbols(nm, path)
    unique_symbol(table, "g3d_system_device", ("T",))
    for name in ("user_query", "user_open", "user_draw", "user_present"):
        unique_symbol(table, name, ("t", "T"))


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: cube3d_link_test.py NM KERNEL_BIN")
    nm, kernel = sys.argv[1], Path(sys.argv[2])
    try:
        data = embedded_elf(nm, kernel)
        with tempfile.TemporaryDirectory(prefix="kos-cube3d-embedded-") as work:
            demo = Path(work) / "cube3d-user.elf"
            demo.write_bytes(data)
            check_adapter(nm, demo)
    except (OSError, ValueError, struct.error, subprocess.SubprocessError) as err:
        raise SystemExit(f"cube3d protected GPU adapter: FAIL: {err}")
    print(f"cube3d embedded protected GPU adapter symbols: PASS ({len(data)} bytes)")


if __name__ == "__main__":
    main()
