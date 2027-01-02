#!/usr/bin/env python3
"""The web server's protected certificate store (#620,
kernel/docs/webserver-certstore.md), in QEMU.

The image boots with trusted UTC (utc_reference=, as web_tls_qemu_test.py)
and RDSEED entropy. Ephemeral credentials are made here by OpenSSL: a
laboratory root; lab and next, two server certificates for kos.test and
127.0.0.1 with their own EC keys; and broken sets (a key of another
certificate, a chain that does not parse, an empty chain, a certificate
naming no host, an expired one). They are copied to /home/users/0/import
and, for the standard user, /home/examples/tls-guest (readable by all).

Text console (1 and 4 vCPU):
  - the distributed image has no store folder; `cert list`: empty;
  - HTTPS with a name the store does not have: refused, nothing answers;
  - import refused, the store unchanged: key of another certificate,
    malformed chain, missing chain file, empty chain, no host named,
    expired (with the date);
  - import of lab; `cert list` shows it; root's own programs (cat, ls, cp)
    cannot read, list or copy /etc/tls, and cannot publish it;
  - serving lab: the certificate clients get is lab's, verified; then lab
    replaced by next, a replacement that fails the checks, and serving
    again: next's certificate (the failed one left it intact);
  - another name imported and removed; `cert list` shows lab alone;
  - a standard user: import refused by the kernel (the checks passed, the
    store said no), HTTPS refused, list and remove refused;
  - the private keys' bytes appear in no response and not on the screen;
    after power-off the store holds lab.kcs only (no .new or .old left).

Graphical console, two terminal tabs (1 vCPU): the reload while serving.
Tab 1 serves lab; tab 2 imports next over it: clients get next's
certificate within seconds, without a restart; then tab 2 imports a set
that fails the checks: clients keep getting next's.

Usage: webserver_certstore_qemu_test.py ISO SEED   (KOS_QEMU_CPUS: 1 and 4)
"""
from pathlib import Path
import os
import socket
import ssl
import subprocess
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import glyph_text_origin, run
from web_tls_qemu_test import boot_iso
from webserver_listen_qemu_test import nothing_answers
import webserver_static_qemu_test as static
import webserver_tls_qemu_test as tlsq

NAME = tlsq.NAME
IMPORT = "/home/users/0/import"
GUEST_IMPORT = "/home/examples/tls-guest"   # readable by every user


def openssl(*args):
    subprocess.run(["openssl", *map(str, args)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def make_credentials(d):
    """lab, next (good), mismatch, garbage, empty, nonames, expired"""
    ca, files = tlsq.make_credentials(d)
    ca_key = d / "ca.key"
    ext = d / "leaf.ext"
    def request(name):
        openssl("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                "-subj", f"/CN={NAME}", "-keyout", d / f"{name}.key", "-out", d / f"{name}.csr")
    request("next")
    openssl("x509", "-req", "-in", d / "next.csr", "-CA", ca, "-CAkey", ca_key, "-CAcreateserial",
            "-days", "1", "-sha256", "-extfile", ext, "-out", d / "next.leaf")
    (d / "next.crt").write_bytes((d / "next.leaf").read_bytes() + ca.read_bytes())
    # a server certificate that names no host
    bare = d / "bare.ext"
    bare.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                    "extendedKeyUsage=serverAuth\n")
    request("nonames")
    openssl("x509", "-req", "-in", d / "nonames.csr", "-CA", ca, "-CAkey", ca_key, "-CAcreateserial",
            "-days", "1", "-sha256", "-extfile", bare, "-out", d / "nonames.crt")
    # expired in 2021: `openssl ca` is the portable way to set past dates
    request("expired")
    db = d / "ca-db"
    db.mkdir()
    (db / "index.txt").write_text("")
    (db / "serial").write_text("1000\n")
    cnf = d / "ca.cnf"
    cnf.write_text(f"[ca]\ndefault_ca = lab\n[lab]\ndatabase = {db}/index.txt\nnew_certs_dir = {db}\n"
                   f"serial = {db}/serial\ndefault_md = sha256\npolicy = any\nunique_subject = no\n"
                   "[any]\ncommonName = supplied\n")
    openssl("ca", "-batch", "-config", cnf, "-cert", ca, "-keyfile", ca_key, "-in", d / "expired.csr",
            "-out", d / "expired.crt", "-startdate", "200101000000Z", "-enddate", "210101000000Z",
            "-extfile", ext, "-notext")
    (d / "empty.crt").write_bytes(b"")
    for name in ("next.crt", "next.key", "nonames.crt", "nonames.key", "expired.crt", "expired.key", "empty.crt"):
        files[name] = d / name
    return ca, files


def leaf_der(crt):
    text = Path(crt).read_text()
    return ssl.PEM_cert_to_DER_cert(text[:text.index("-----END CERTIFICATE-----") + 25])


def served_cert(port, ca, budget=60):
    """The certificate a verifying TLS 1.3 client gets"""
    with socket.create_connection(("127.0.0.1", port), timeout=budget) as raw:
        with tlsq.tls_context(ca).wrap_socket(raw, server_hostname=NAME) as s:
            assert s.version() == "TLSv1.3", s.version()
            der = s.getpeercert(binary_form=True)
            s.sendall(f"GET /index.html HTTP/1.1\r\nHost: {NAME}\r\n\r\n".encode())
            data = b""
            while True:
                part = s.recv(65536)
                if not part:
                    break
                data += part
            return der, data


def try_cert(port, ca):
    """served_cert, or None while nothing serves yet"""
    try:
        return served_cert(port, ca, 20)[0]
    except (OSError, ssl.SSLError):
        return None


class Base(static.Scenario):
    def __init__(self):
        super().__init__()
        self.seen = []

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on",
                "-netdev", f"user,id=lab,restrict=on,hostfwd=tcp:127.0.0.1:{self.host_port}-:8443",
                "-device", "e1000,netdev=lab"]

    def prepare(self, disk, temp):
        self.disk, self.temp = disk, temp
        self.vga = temp / "store-vga.bin"
        # the distributed image brings no store
        assert subprocess.run(["mdir", "-i", str(disk), "::/etc/tls"], capture_output=True).returncode != 0, \
            "the image has /etc/tls"
        config = temp / "network.cfg"
        config.write_text("ifname=eth0\nmode=static\nip=10.0.2.15\nmask=255.255.255.0\n"
                          "gateway=10.0.2.2\ndns=10.0.2.3\n", encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        for folder in ("::/home/users", "::/home/users/0", static.SITE_DIR, "::" + IMPORT,
                       "::/home/examples", "::" + GUEST_IMPORT, "::/srv", "::/srv/site"):
            subprocess.run(["mmd", "-D", "s", "-i", str(disk), folder], capture_output=True)
        for name, data in tlsq.SITE.items():
            f = temp / "site.bin"
            f.write_bytes(data)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(f), f"{static.SITE_DIR}/{name}"], check=True)
        creds = temp / "creds"
        creds.mkdir()
        self.creds = creds
        self.ca, files = make_credentials(creds)
        self.secrets = tlsq.key_secrets((creds / "lab.key").read_bytes()) + \
            tlsq.key_secrets((creds / "next.key").read_bytes())
        for name, path in files.items():
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(path), f"::{IMPORT}/{name}"], check=True)
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(f), "::/srv/site/index.html"], check=True)
        for name in ("lab.crt", "lab.key"):
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(files[name]), f"::{GUEST_IMPORT}/{name}"], check=True)

    def check_secrets(self):
        for blob in self.seen:
            blob = blob.encode() if isinstance(blob, str) else blob
            assert not any(piece in blob for piece in self.secrets), "a private key left the store"
            assert b"KOSCRED1" not in blob, "a store record was shown"

    def store_files(self):
        out = subprocess.run(["mdir", "-b", "-i", str(self.disk), "::/etc/tls"], capture_output=True, text=True)
        return sorted(Path(l.strip()).name.lower() for l in out.stdout.splitlines() if l.strip())


class Console(Base):
    """The store from the text console"""

    def requests(self, screen, command, prompt_ready, expect, fresh, run_and_expect, key):
        port = self.host_port
        imp = lambda name, crt, key_file=None: (
            f"webserver cert import {name} {IMPORT}/{crt}.crt {IMPORT}/{key_file or crt}.key")

        def shown():
            self.seen.append(screen())
            return self.seen[-1]

        run_and_expect("webserver cert list", "the certificate store is empty", 60)
        run_and_expect("webserver serve lan --https --cert lab", "nothing is served", 60)
        assert "no such certificate in the store" in shown() and "webserver cert import lab" in screen(), screen()
        assert nothing_answers(port)
        self.results.append("empty store: no HTTPS, nothing answers")

        refusals = (
            (imp("lab", "mismatch"), "does not match the certificate"),
            (imp("lab", "garbage"), "does not parse"),
            (f"webserver cert import lab {IMPORT}/nothere.crt {IMPORT}/lab.key", "no such file"),
            (imp("lab", "empty", "lab"), "empty"),
            (imp("lab", "nonames"), "names no host"),
            (imp("lab", "expired"), "has expired"),
        )
        for line, reason in refusals:
            run_and_expect(line, "not imported", 90)
            assert reason in shown(), (line, screen())
        assert "valid until 2021-01-01" in screen(), screen()
        run_and_expect("webserver cert list", "the certificate store is empty", 60)
        self.results.append("import refused, store unchanged: another key, malformed, missing, empty, "
                            "no host named, expired")

        run_and_expect(imp("lab", "lab"), "imported lab into the protected store", 90)
        assert f"for {NAME}, 127.0.0.1; valid until" in shown(), screen()
        assert "clock is not trusted" not in screen(), screen()      # the dates were checked
        run_and_expect("webserver cert list", f"lab: for {NAME}, 127.0.0.1", 60)
        # root's own programs: no read, no listing, no copy, no publishing
        for line in ("cat /etc/tls/lab.kcs", "ls /etc/tls", "tree /etc/tls", f"mv /etc/tls/lab.kcs {IMPORT}/x",
                     "rm /etc/tls/lab.kcs", "webserver serve /etc/tls lan 8443"):
            fresh()
            command(line)
            expect(prompt_ready, f"prompt after {line}", 40)
            out = shown().split(line, 1)[-1]
            assert "KOSC" not in out and "Ring 3 program finished with code 0" not in out, (line, out)
            # the name may appear only in the refusal itself, never as a listing
            for row in out.splitlines():
                assert "lab.kcs" not in row or any(w in row.lower() for w in ("denied", "refused", "cannot", "not ")), (line, out)
        self.results.append("imported; root's cat, ls, tree, mv, rm and serve of /etc/tls refused")

        def serve_once(expected, label):
            fresh()
            command("webserver serve lan --https --cert lab --stop-after 1")
            expect(lambda: "certificate lab from the protected store" in screen(), f"serving {label}", 60)
            der, data = served_cert(port, self.ca)
            self.seen.append(data)
            assert der == leaf_der(self.creds / f"{expected}.crt"), f"not {expected}'s certificate"
            assert data.partition(b"\r\n\r\n")[2] == tlsq.SITE["index.html"]
            expect(lambda: "released TLS: 0 sessions, 0 credentials" in screen(), f"{label} stopped", 60)
            assert tlsq.released_all(shown()), screen()
        serve_once("lab", "lab")
        run_and_expect(imp("lab", "next"), "imported lab into the protected store", 90)
        run_and_expect(imp("lab", "mismatch"), "not imported", 90)
        serve_once("next", "the replacement")
        self.results.append("served lab, verified; replaced by next; a failed replacement left next intact")

        run_and_expect(imp("spare", "lab"), "imported spare", 90)
        run_and_expect("webserver cert remove spare", "removed spare from the store", 60)
        run_and_expect("webserver cert remove spare", "not removed: no such certificate", 60)
        run_and_expect("webserver cert list", "lab: for", 60)
        assert "spare" not in screen().split("webserver cert list", 1)[-1], screen()
        self.results.append("another name imported and removed")

        create_account(command, screen, "webguest", "labpass")
        switch_account(command, screen, "webguest", "labpass")
        run_and_expect(f"webserver cert import guest {GUEST_IMPORT}/lab.crt {GUEST_IMPORT}/lab.key",
                       "not imported", 90)
        assert "the certificate store is for root" in shown(), screen()
        run_and_expect("webserver serve /srv/site --https --cert lab", "nothing is served", 60)
        assert "the certificate store is for root" in shown(), screen()
        for line in ("webserver cert list", "webserver cert remove lab"):
            run_and_expect(line, "the certificate store is for root", 60)
        self.results.append("standard user: import refused by the kernel, HTTPS, list and remove refused")
        self.check_secrets()
        self.results.append("no key byte in a response or on screen")


class Reload(Base):
    """Two graphical terminal tabs: replacing the certificate while serving"""

    def exercise(self, shot, qmp, type_text, key):
        try:
            self.reload(shot, qmp, type_text, key)
        except Exception:
            # the screen, for the log: a PPM next to the test's output when asked
            where = os.environ.get("KOS_SHOT_DIR")
            if where:
                width, height, rgb = shot()
                out = Path(where) / "certstore-reload.ppm"
                out.write_bytes(f"P6 {width} {height} 255\n".encode() + rgb)
                print(f"screen saved: {out}", flush=True)
            raise

    def reload(self, shot, qmp, type_text, key):
        port = self.host_port
        tabs = ProgressTabs(shot, qmp, type_text, key)
        tabs.prepare_second()

        def on_screen(text, budget=60):
            wait(lambda: glyph_text_origin(shot(), text) is not None, text, budget)

        # command() does not wait for the prompt: each command is typed once
        # the last line of the one before is on screen
        tabs.command(f"webserver cert import lab {IMPORT}/lab.crt {IMPORT}/lab.key")
        on_screen("no longer needed", 90)
        tabs.command("webserver serve lan --https --cert lab")
        lab, nxt = leaf_der(self.creds / "lab.crt"), leaf_der(self.creds / "next.crt")
        assert wait(lambda: try_cert(port, self.ca), "the HTTPS server answering", 90) == lab
        tabs.select(1, prompt=True)
        tabs.command(f"webserver cert import lab {IMPORT}/next.crt {IMPORT}/next.key")
        t = time.monotonic()
        wait(lambda: try_cert(port, self.ca) == nxt, "the replaced certificate served", 90)
        took = time.monotonic() - t
        on_screen("no longer needed", 60)
        tabs.command(f"webserver cert import lab {IMPORT}/mismatch.crt {IMPORT}/mismatch.key")
        on_screen("not imported", 90)
        for _ in range(3):                   # past the server's 2 s look at the store
            time.sleep(2)
            der, data = served_cert(port, self.ca)
            assert der == nxt, "a refused replacement changed the certificate"
            self.seen.append(data)
        tabs.select(0)
        on_screen("new connections use it", 20)
        self.check_secrets()
        self.results.append(f"replaced while serving: served within {took:.1f} s of the import, no restart; "
                            "a refused replacement kept it")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[-1])
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    cpus = [c for c in os.environ.get("KOS_QEMU_CPUS", "1,4").split(",") if c]
    def trusted(root):
        # the reference is checked against the clock at boot within a small
        # tolerance: each boot gets an ISO made just before it
        return boot_iso(iso, Path(root), True, True, int(time.time()))

    with tempfile.TemporaryDirectory(prefix="webserver-store-") as work:
        for index, cpu in enumerate(cpus):
            os.environ["KOS_QEMU_CPUS"] = cpu
            scenario = Console()
            with tempfile.TemporaryDirectory(prefix="webserver-store-vm-") as vm:
                run(trusted(Path(work) / f"console{index}"), seed, False, Path(vm), scenario=scenario)
                files = scenario.store_files()
                assert files == ["lab.kcs"], files
            scenario.results.append("on disk: lab.kcs only")
            print(f"certificate store: PASS ({cpu} vCPU: " + "; ".join(scenario.results) + ")", flush=True)
        os.environ["KOS_QEMU_CPUS"] = cpus[0]
        scenario = Reload()
        with tempfile.TemporaryDirectory(prefix="webserver-store-gui-") as vm:
            run(trusted(Path(work) / "reload"), seed, True, Path(vm), scenario=scenario)
        print(f"certificate reload: PASS ({cpus[0]} vCPU: " + "; ".join(scenario.results) + ")", flush=True)
