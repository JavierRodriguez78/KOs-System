#!/usr/bin/env python3
"""Read only ACPI table bytes from an isolated QEMU BIOS; no KOs DMA use."""
import json
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RAM = 128 * 1024 * 1024
MAX_TABLE = 65536
MAX_ROOT = 128

def capture(binary, vendor):
    with tempfile.TemporaryDirectory(prefix="kos-iommu-acpi-") as tmp:
        base = Path(tmp)
        sockpath, data = base / "qmp.sock", base / "table"
        cmd = ["qemu-system-i386", "-accel", "tcg", "-machine", "q35",
               "-m", "128", "-smp", "1", "-nodefaults", "-device", "VGA",
               "-device", "pci-testdev,id=peercheck",
               "-device", f"{vendor}-iommu", "-display", "none", "-nic", "none",
               "-monitor", "none", "-serial", "none", "-qmp",
               f"unix:{sockpath},server=on,wait=off", "-no-reboot"]
        vm = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 20
            while not sockpath.exists():
                if vm.poll() is not None or time.monotonic() > deadline:
                    raise RuntimeError("QEMU fixture did not start")
                time.sleep(.1)
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(8)
                sock.connect(str(sockpath))
                with sock.makefile("rwb") as stream:
                    json.loads(stream.readline())
                    def q(method, **args):
                        stream.write(json.dumps({"execute": method, "arguments": args}).encode() + b"\n")
                        stream.flush()
                        while (line := stream.readline()):
                            reply = json.loads(line)
                            if "error" in reply:
                                raise RuntimeError(reply["error"])
                            if "return" in reply:
                                return reply["return"]
                        raise RuntimeError("QMP closed")
                    q("qmp_capabilities")
                    def read(addr, n):
                        # Only guest RAM/legacy firmware area, never MMIO.
                        assert 0 <= addr < RAM and 0 < n <= 0x20000 and addr + n <= RAM
                        q("pmemsave", val=addr, size=n, filename=str(data))
                        b = data.read_bytes()
                        assert len(b) == n
                        return b
                    def find_rsdp():
                        ebda = int.from_bytes(read(0x40E, 2), "little") << 4
                        areas = [(0xE0000, 0x20000)]
                        if 0x80000 <= ebda <= 0x9FC00:
                            areas.insert(0, (ebda, 1024))
                        for addr, n in areas:
                            b = read(addr, n)
                            for i in range(0, n-19, 16):
                                if b[i:i+8] == b"RSD PTR " and sum(b[i:i+20]) % 256 == 0:
                                    return addr+i
                        return None
                    rsdp_addr = None
                    while time.monotonic() < deadline:
                        rsdp_addr = find_rsdp()
                        if rsdp_addr is not None:
                            break
                        time.sleep(.25)
                    assert rsdp_addr is not None, "No ACPI RSDP from QEMU BIOS"
                    q("stop")
                    rsdp = read(rsdp_addr, 36)
                    assert rsdp[:8] == b"RSD PTR " and sum(rsdp[:20]) % 256 == 0
                    xsdt = struct.unpack_from("<Q", rsdp, 24)[0] if rsdp[15] >= 2 else 0
                    root = xsdt or struct.unpack_from("<I", rsdp, 16)[0]
                    step = 8 if xsdt else 4
                    h = read(root, 36)
                    length = struct.unpack_from("<I", h, 4)[0]
                    assert 36 <= length <= 36 + MAX_ROOT * step and (length-36) % step == 0
                    rt = read(root, length)
                    assert sum(rt) % 256 == 0
                    spans = [(root, rt)]
                    dsdt = None
                    for off in range(36, length, step):
                        addr = int.from_bytes(rt[off:off+step], "little")
                        hdr = read(addr, 36)
                        if hdr[:4] in (b"DMAR", b"IVRS", b"MCFG", b"FACP", b"SSDT"):
                            n = struct.unpack_from("<I", hdr, 4)[0]
                            assert 36 <= n <= MAX_TABLE
                            hdr = read(addr, n)
                            assert sum(hdr) % 256 == 0
                        if hdr[:4] == b"FACP":
                            assert dsdt is None and len(hdr) >= 116
                            legacy = struct.unpack_from("<I", hdr, 40)[0]
                            extended = struct.unpack_from("<Q", hdr, 140)[0] if hdr[8] >= 2 and len(hdr) >= 148 else 0
                            dsdt = extended or legacy
                            assert dsdt
                        spans.append((addr, hdr))
                    assert dsdt and all(addr != dsdt for addr, _ in spans)
                    dh = read(dsdt, 36)
                    dn = struct.unpack_from("<I", dh, 4)[0]
                    assert dh[:4] == b"DSDT" and 36 < dn <= MAX_TABLE
                    payload = read(dsdt, dn)
                    assert sum(payload) % 256 == 0
                    spans.append((dsdt, payload))
                    dump = base / "snapshot.bin"
                    with dump.open("wb") as f:
                        f.write(rsdp)
                        for addr, payload in spans:
                            f.write(struct.pack("<QI", addr, len(payload)))
                            f.write(payload)
                    # Query only virtual PCI inventory, tying the declared requester
                    # to the injected VGA rather than assuming a slot number.
                    buses = q("query-pci")
                    vgas = [d for bus in buses for d in bus["devices"]
                            if d["class_info"]["class"] == 0x300]
                    assert len(vgas) == 1 and vgas[0]["bus"] == 0
                    d = vgas[0]
                    rid = (d["bus"] << 8) | (d["slot"] << 3) | d["function"]
                    peers = [p for bus in buses for p in bus["devices"]
                             if p.get("qdev_id") == "peercheck"]
                    assert len(peers) == 1 and peers[0]["bus"] == 0
                    p = peers[0]
                    peer_rid = (p["bus"] << 8) | (p["slot"] << 3) | p["function"]
                    assert peer_rid != rid
                    subprocess.run([str(binary), str(dump), vendor, str(rid), str(peer_rid)], check=True)
        finally:
            if vm.poll() is None:
                vm.terminate()
            try:
                vm.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                vm.kill()
                vm.communicate()

if __name__ == "__main__":
    executable = Path(sys.argv[1]).resolve(strict=True)
    for name in ("intel", "amd"):
        capture(executable, name)
    print("Both emulated ACPI DMAR/IVRS table snapshots: PASS", flush=True)
