#!/usr/bin/env python3
"""Read-only Linux PCI preflight for KOs e1000 hardware validation."""
import json
from pathlib import Path
import re
import sys

# Keep in step with the PCI IDs in the KOs e1000 driver.
INTEL = 0x8086
MODELS = {0x100E: "82540EM", 0x100F: "82545EM", 0x1004: "82543GC"}
PCI_DEVICES = Path("/sys/bus/pci/devices")


def read(path):
    try:
        return path.read_text(encoding="ascii").strip()
    except (OSError, UnicodeError):
        return None


def number(path, base):
    value = read(path)
    try:
        return int(value, base) if value is not None else None
    except ValueError:
        return None


def link(interface):
    carrier = number(interface / "carrier", 10)
    speed = number(interface / "speed", 10)
    mtu = number(interface / "mtu", 10)
    duplex = read(interface / "duplex")
    return {
        "carrier": {1: "up", 0: "down"}.get(carrier),
        "speed_mbps": speed if carrier == 1 and speed is not None and speed > 0 else None,
        "duplex": duplex if carrier == 1 and duplex in ("full", "half") else None,
        "mtu": mtu if mtu is not None and mtu > 0 else None,
    }


def inventory(pci_root):
    candidates = []
    for device in sorted(pci_root.iterdir()):
        if not re.fullmatch(r"[0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7]", device.name):
            continue
        if number(device / "class", 16) != 0x020000 or number(device / "vendor", 16) != INTEL:
            continue
        product = number(device / "device", 16)
        if product not in MODELS:
            continue
        revision = number(device / "revision", 16)
        try:
            interfaces = sorted((device / "net").iterdir())
        except OSError:
            interfaces = []
        candidates.append({
            "pci_slot": device.name,
            "pci_id": f"{INTEL:04x}:{product:04x}",
            "revision": f"{revision:02x}" if revision is not None and 0 <= revision <= 255 else None,
            "model": MODELS[product],
            "host_links": [link(interface) for interface in interfaces],
        })
    return candidates


def main():
    if len(sys.argv) != 1:
        print(f"Usage: {Path(sys.argv[0]).name}", file=sys.stderr)
        return 2
    try:
        candidates = inventory(PCI_DEVICES)
    except OSError:
        print(json.dumps({"status": "not_run", "reason": "Linux PCI sysfs unavailable",
                          "kos_hardware_validated": False}))
        return 77
    print(json.dumps({
        "status": "candidates_detected" if candidates else "not_run",
        "reason": "KOs not booted; PCI IDs do not distinguish real and emulated devices"
                  if candidates else "No matching e1000 PCI IDs visible to this Linux host",
        "kos_hardware_validated": False,
        "candidates": candidates,
    }, indent=2))
    return 0 if candidates else 77


if __name__ == "__main__":
    raise SystemExit(main())
