#!/usr/bin/env python3
"""ipinfo's RDAP over TLS 1.3 against the real Internet (#444).

Boots the normal image with entropy=rdseed-vm and QEMU's user network, then
runs ipinfo --text on a domain and an address and reads the VGA text screen: the
answers must come from the registry's and the RIR's RDAP servers (RDAP ...),
with their certificates checked against the RTC (no utc_reference= here).
Needs Internet access; not part of CI.

usage: ipinfo_rdap_test.py ISO DISK.img [--keep DIR]
"""
from pathlib import Path
import argparse
import sys
import tempfile
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
from shell_scrollback_test import run
from context_menu_test import wait

CASES = (
    ("ipinfo --text example.com", ("Domain (RDAP rdap.verisign.com)", "Name:       example.com", "Expires:",
                            "TLS time not verified", "(RDAP rdap.arin.net)\n",
                            # some networks reset TLS to example.com: any outcome, said plainly
                            "TLS certificate of example.com (")),
    ("ipinfo --text www.example.org", ("TLS certificate of www.example.org (", "TLSv1.3", "Verdict:    PROVISIONAL: RTC only (TLS time not verified)",
                                "www.example.org is among them", "Chain:", "(bundled root)", "days left)")),
    ("ipinfo --text 8.8.8.8", ("Network of 8.8.8.8 (RDAP rdap.arin.net)", "Holder:     Google LLC",
                        "Range:      8.8.8.0/24", "TLS certificate of 8.8.8.8 (port 443",
                        "8.8.8.8 is among them", "asked without SNI")),
    # .es has no RDAP server in IANA's bootstrap: the domain stays WHOIS (which
    # whois.nic.es may not answer), the network is RIPE's RDAP
    ("ipinfo --text nic.es", ("(RDAP rdap.db.ripe.net)\n", "Country:    ES")),
    # A certificate that does not verify is shown, and says why (wrong names
    # and self-signed ones: ipinfo_cert_host_test.py, few such hosts offer TLS 1.3)
    ("ipinfo --text expired-ecc-dv.ssl.com", ("Verdict:    NOT VALID: expired", "(expired ", "Subject:    CN=expired-ecc-dv.ssl.com")),
    # TLS 1.2 only: said plainly
    ("ipinfo --text tls-v1-2.badssl.com", ("does not offer TLS 1.3",)),
)


class Scenario:
    def __init__(self, keep):
        self.keep = keep
        self.screens = []

    def prepare(self, _disk, temp):
        self.vga = temp / "ipinfo-vga.bin"

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on", "-nic", "user,model=e1000"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i + 80].decode("ascii", "replace") for i in range(0, len(data), 80))

        for line, expected in CASES:
            type_text("clear")
            key("ret")
            wait(lambda: screen().rstrip().endswith("root@kos:/#"), "cleared shell", 20)
            type_text(line)
            key("ret")
            # The report is longer than the screen: keep every line seen
            seen = []
            def done():
                s = screen()
                for l in s.splitlines():
                    l = l.rstrip()
                    if l and l not in seen:
                        seen.append(l)
                return " DNS questions, " in s
            try:
                wait(done, line, 120)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
            flat = "\n".join(seen) + "\n"
            print(f"--- {line}\n{flat}", flush=True)
            missing = [e for e in expected if e not in flat]
            assert "Domain (RDAP" not in flat or not line.endswith(".es"), line
            assert not missing, f"{line}: missing {missing}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="ipinfo-rdap-") as root:
        trusted = authorized_iso(args.iso.resolve(strict=True), Path(root))
        with tempfile.TemporaryDirectory(prefix="ipinfo-vm-") as vm:
            run(trusted, args.disk.resolve(strict=True), False, Path(vm), scenario=Scenario(None))
    print("ipinfo RDAP and certificates over TLS 1.3 (domain, address, WHOIS fallback, invalid certificates): PASS", flush=True)


if __name__ == "__main__":
    main()
