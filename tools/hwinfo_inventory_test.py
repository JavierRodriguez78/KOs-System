#!/usr/bin/env python3
"""Ring 3 hardware inventory with redaction and authorization, in QEMU (#333).

Boots the text shell with test identifiers in SMBIOS types 1, 2 and 3 and a
disk serial, then compiles a probe with kcc-user and runs it:
  - as root: identifiers withheld by default, complete only with the
    explicit request (KOS_HW_WANT_IDENTIFIERS);
  - as the ordinary account "user": withheld even with the request, and the
    record says the request was denied.
The probe also checks the ABI's validation (size, version, section, flags,
index, address) and that every section's records come back with their
origin. It never prints an identifier; none may reach the serial log.

usage: hwinfo_inventory_test.py ISO SEED_IMAGE
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import run

SYSTEM_SERIAL = "KOSSYS3330"
UUID = "0B3A9C3E-5D11-4E2A-8F60-3330C0FFEE01"
BOARD_SERIAL = "KOSBRD3331"
CHASSIS_SERIAL = "KOSCHS3332"
CHASSIS_ASSET = "KOSAST3333"
DISK_SERIAL = "KOSDSK3334"
SECRETS = (SYSTEM_SERIAL, UUID, UUID.lower(), BOARD_SERIAL, CHASSIS_SERIAL, CHASSIS_ASSET, DISK_SERIAL)
USER_UID = 1001     # the seed's ordinary account "user" (user_service.cpp)

PROBE = r"""#include <stdio.h>
#include <kos/hw_inventory.h>
static kos_hw_record_t r;
static int same(const char* a, const char* b) { while (*a && *a == *b) { ++a; ++b; } return *a == *b; }
static int ask(unsigned section, unsigned index, unsigned flags) {
    unsigned char* p = (unsigned char*)&r;
    unsigned i;
    for (i = 0; i < sizeof r; ++i) p[i] = 0x5A;
    r.size = KOS_HW_RECORD_SIZE; r.version = KOS_HW_INVENTORY_VERSION;
    r.section = section; r.index = index; r.flags = flags;
    return kos_hw_query(&r);
}
/* The identifier fields of the current record, by section. */
static kos_hw_text_t* ids[2];
static int identifiers(unsigned section) {
    ids[0] = ids[1] = 0;
    if (section == KOS_HW_SYSTEM) { ids[0] = &r.u.system.serial; ids[1] = &r.u.system.uuid; }
    else if (section == KOS_HW_BOARD) { ids[0] = &r.u.board.serial; ids[1] = &r.u.board.asset; }
    else if (section == KOS_HW_CHASSIS) { ids[0] = &r.u.chassis.serial; ids[1] = &r.u.chassis.asset; }
    else if (section == KOS_HW_MEMORY) { ids[0] = &r.u.memory.serial; ids[1] = &r.u.memory.asset; }
    else if (section == KOS_HW_DISK) ids[0] = &r.u.disk.serial;
    return ids[0] != 0;
}
static unsigned count[KOS_HW_SECTIONS];
/* The identified test disk (ata0-slave); the boot disk comes first. */
static int test_disk(unsigned flags) {
    unsigned i;
    for (i = 0; i < count[KOS_HW_DISK]; ++i)
        if (ask(KOS_HW_DISK, i, flags) == KOS_SC_OK && same(r.u.disk.model, "KOS-INV-DISK")) return 1;
    return 0;
}
int main(int argc, char** argv) {
    unsigned op = KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_HW_INVENTORY);
    unsigned s, i, k, admin, granted = 0, withheld = 0, denied = 0;
    int root;
    if (argc != 2 || sizeof r != 544) return 70;
    root = same(argv[1], "root");
    /* Validation */
    ask(0, 0, 0);
    if (__builtin_kos_syscall(op, (uint32_t)&r, 543, 0) != KOS_SC_E_ARGUMENT) return 71;
    if (__builtin_kos_syscall(op, (uint32_t)&r, 544, 1) != KOS_SC_E_ARGUMENT) return 72;
    if (__builtin_kos_syscall(op, 0x00100000u, 544, 0) != KOS_SC_E_ADDRESS) return 73;
    ask(0, 0, 0); r.version = 2;
    if (kos_hw_query(&r) != KOS_SC_E_VERSION) return 74;
    ask(0, 0, 0); r.size = 540;
    if (kos_hw_query(&r) != KOS_SC_E_ARGUMENT) return 75;
    if (ask(KOS_HW_SECTIONS, 0, 0) != KOS_SC_E_ARGUMENT) return 76;
    if (ask(KOS_HW_SUMMARY, 0, 2) != KOS_SC_E_ARGUMENT) return 77;
    if (ask(KOS_HW_SUMMARY, 1, 0) != KOS_SC_E_NOT_FOUND) return 78;
    /* Summary */
    if (ask(KOS_HW_SUMMARY, 0, 0) != KOS_SC_OK || r.size != 544 || r.section != 0) return 79;
    for (s = 0; s < KOS_HW_SECTIONS; ++s) count[s] = r.u.summary.count[s];
    admin = (r.result & KOS_HW_CALLER_ADMIN) != 0;
    if (admin != (unsigned)root) return 80;
    if (r.u.summary.smbios != KOS_HW_SMBIOS_VALID || count[KOS_HW_SYSTEM] != 1 || !count[KOS_HW_BOARD] ||
        !count[KOS_HW_CHASSIS] || !count[KOS_HW_MEMORY] || count[KOS_HW_FIRMWARE] != 1 || !count[KOS_HW_PCI] ||
        !count[KOS_HW_DISK]) return 81;
    printf("HWINV summary system=%u board=%u chassis=%u memory=%u pci=%u disk=%u volume=%u gap=%u\n",
           count[1], count[2], count[3], count[4], count[6], count[7], count[8], count[9]);
    /* Every record of every section, without and with the request. */
    for (s = 1; s < KOS_HW_SECTIONS; ++s) {
        if (ask(s, count[s], 0) != KOS_SC_E_NOT_FOUND) return 82;
        for (i = 0; i < count[s]; ++i) {
            if (ask(s, i, 0) != KOS_SC_OK || r.section != s || r.index != i) return 83;
            if (!r.sources || r.status > KOS_HW_PARTIAL) return 84;
            if (r.result & (KOS_HW_IDS_INCLUDED | KOS_HW_IDS_DENIED)) return 85;
            if (identifiers(s)) for (k = 0; k < 2; ++k) {
                if (!ids[k]) continue;
                if (ids[k]->value[0]) return 86;                      /* no value without a grant */
                if (ids[k]->state == KOS_HW_REPORTED || ids[k]->state == KOS_HW_GENERIC) return 87;
            }
            if (ask(s, i, KOS_HW_WANT_IDENTIFIERS) != KOS_SC_OK) return 88;
            if (root && (r.result & KOS_HW_IDS_DENIED)) return 89;
            if (!root && !(r.result & KOS_HW_IDS_DENIED)) return 90;
            if (identifiers(s)) {
                if (r.result & KOS_HW_IDS_INCLUDED) ++granted;
                if (r.result & KOS_HW_IDS_WITHHELD) ++withheld;
                if (r.result & KOS_HW_IDS_DENIED) ++denied;
                for (k = 0; k < 2; ++k) if (ids[k] && !root && ids[k]->value[0]) return 91;
            }
        }
    }
    /* The test identifiers themselves */
    ask(KOS_HW_SYSTEM, 0, KOS_HW_WANT_IDENTIFIERS);
    if (!same(r.u.system.manufacturer.value, "KOs Test Labs") || !same(r.u.system.product.value, "HW-333")) return 92;
    if (root) {
        if (r.u.system.serial.state != KOS_HW_REPORTED || !same(r.u.system.serial.value, "@SYSTEM@")) return 93;
        if (!same(r.u.system.uuid.value, "@UUID@")) return 94;
        ask(KOS_HW_BOARD, 0, KOS_HW_WANT_IDENTIFIERS);
        if (!same(r.u.board.serial.value, "@BOARD@")) return 95;
        ask(KOS_HW_CHASSIS, 0, KOS_HW_WANT_IDENTIFIERS);
        if (!same(r.u.chassis.serial.value, "@CHASSIS@") || !same(r.u.chassis.asset.value, "@ASSET@")) return 96;
        if (!test_disk(KOS_HW_WANT_IDENTIFIERS)) return 103;
        if (!same(r.u.disk.serial.value, "@DISK@") || !(r.result & KOS_HW_IDS_INCLUDED)) return 97;
        if (!granted || withheld) return 98;
    } else {
        if (r.u.system.serial.state != KOS_HW_WITHHELD || r.u.system.uuid.state != KOS_HW_WITHHELD) return 99;
        if (granted || !withheld || !denied) return 100;
    }
    if (ask(KOS_HW_FIRMWARE, 0, 0) != KOS_SC_OK) return 101;
    printf("HWINV firmware vendor=%s boot=%u status=%u\n", r.u.firmware.vendor.value, r.u.firmware.boot, r.status);
    /* The text shell boots through Multiboot1: no loader firmware signal, so
       the boot mode is unverified and the record says it is partial. */
    if (!r.u.firmware.bios_present || r.u.firmware.boot != KOS_HW_BOOT_UNVERIFIED ||
        r.u.firmware.secure_boot != KOS_HW_SECURE_BOOT_UNVERIFIED || r.status != KOS_HW_PARTIAL) return 104;
    if (!(r.sources & KOS_HW_FROM_LOADER) || !(r.sources & KOS_HW_FROM_SMBIOS)) return 105;
    if (!test_disk(0) || r.u.disk.kind != KOS_HW_DISK_ATA || r.u.disk.serial.state != KOS_HW_WITHHELD ||
        !same(r.u.disk.location, "ata0-slave")) return 102;
    printf("HWINV %s PASS granted=%u withheld=%u denied=%u\n", root ? "ROOT" : "USER", granted, withheld, denied);
    return 0;
}
"""


class Probe:
    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        self.serial = work / "serial.log"
        source = work / "hwinv.c"
        text = PROBE
        for key, value in (("@SYSTEM@", SYSTEM_SERIAL), ("@UUID@", UUID), ("@BOARD@", BOARD_SERIAL),
                           ("@CHASSIS@", CHASSIS_SERIAL), ("@ASSET@", CHASSIS_ASSET), ("@DISK@", DISK_SERIAL)):
            text = text.replace(key, value)
        source.write_text(text)
        for uid in (0, USER_UID):
            for folder in ("::/home/users", f"::/home/users/{uid}"):
                if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                    subprocess.run(["mmd", "-i", str(disk), folder], check=True)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(source), f"::/home/users/{uid}/hwinv.c"], check=True)

    def qemu_args(self, _work):
        # The scratch disk is the run()'s IDE disk; these only add SMBIOS data
        # and give that disk's controller slot a second, identified disk.
        return ["-smbios", f"type=1,manufacturer=KOs Test Labs,product=HW-333,serial={SYSTEM_SERIAL},uuid={UUID}",
                "-smbios", f"type=2,manufacturer=KOs Test Labs,product=HWB-333,serial={BOARD_SERIAL}",
                "-smbios", f"type=3,manufacturer=KOs Test Labs,serial={CHASSIS_SERIAL},asset={CHASSIS_ASSET}",
                "-drive", f"file={self.extra},if=none,id=inv,format=raw",
                "-device", f"ide-hd,drive=inv,bus=ide.0,unit=1,model=KOS-INV-DISK,serial={DISK_SERIAL}"]

    def exercise(self, shot, qmp, type_text, key):
        account = "root"

        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            raw = self.vga.read_bytes()[::2]
            return "\n".join(raw[i:i + 80].decode("ascii", "replace").rstrip() for i in range(0, len(raw), 80))

        def prompt():
            rows = screen().rstrip().splitlines()
            return bool(rows) and rows[-1].startswith(account + "@kos:") and rows[-1].rstrip().endswith(("#", "$"))

        def enter(line):
            type_text(line)
            key("ret")

        def log():
            return self.serial.read_text(errors="replace")

        def command(line, marker, seconds=60):
            enter("clear")
            wait(prompt, "clear prompt")
            at = len(log())
            enter(line)
            try:
                wait(lambda: marker in log()[at:] or marker in screen(), line, seconds)
                wait(prompt, "returned prompt", 30)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
            return log()[at:] + "\n" + screen()

        for who, uid in (("root", 0), ("user", USER_UID)):
            if who == "user":
                switch_account(enter, screen, "user", "user")
                account = "user"
                wait(prompt, "ordinary user prompt")
            enter(f"cd /home/users/{uid}")
            wait(prompt, "home folder")
            command("kcc-user --project -o hwinv.uelf ./hwinv.c", "hwinv.uelf (", 240)
            out = command(f"run-kcc-user /home/users/{uid}/hwinv.uelf {who}", f"HWINV {who.upper()} PASS", 60)
            for line in out.splitlines():
                if line.startswith("HWINV "):
                    print("  " + line.strip(), flush=True)
        leaked = [s for s in SECRETS if s in log()]
        assert not leaked, f"{len(leaked)} test identifier(s) in the serial log"
        assert "SMBIOS: 3." in log() or "SMBIOS: 2." in log(), "no SMBIOS line in the log"
        print("Ring 3 inventory: root explicit grant, ordinary user denied, no identifier in the log: PASS",
              flush=True)


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    iso, seed = (Path(p).resolve(strict=True) for p in sys.argv[1:3])
    os.environ.setdefault("KOS_QEMU_CPUS", "2")
    with tempfile.TemporaryDirectory(prefix="kos-hwinv-") as raw:
        work = Path(raw)
        probe = Probe()
        probe.extra = work / "inv.img"
        with probe.extra.open("wb") as f:
            f.truncate(16 * 1024 * 1024)
        run(iso, seed, False, work, scenario=probe)
    print("hardware inventory in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
