#!/usr/bin/env python3
"""The web server's HTTPS (#619, kernel/docs/webserver-tls.md), in QEMU.

Boots the normal image like webserver_async_qemu_test.py (a site in
/home/users/0/www, an isolated e1000 link, host forwards to the guest's
ports 8443 and 8444) with ephemeral laboratory credentials made here by
OpenSSL: a root, and a server certificate for kos.test and 127.0.0.1 with
its EC P-256 key in /home/users/0/tls-lab (lab.crt, lab.key), plus broken
sets. As root in the text console:

  - refused at start, nothing listening and nothing served in clear: no
    such credentials, a key that does not match, a certificate that does
    not parse, and publishing the credentials' own folder;
  - `webserver serve lan --https --cert lab`: Python's ssl, OpenSSL and
    curl negotiate TLS 1.3 and verify the chain and the name against the
    laboratory root; every file byte for byte the same as a reference
    server (Python's http.server) sends; three 512 KiB downloads at once;
    the handshake time and the speed are recorded;
  - refused without any answer, the server going on: a TLS 1.2-only client,
    plain HTTP on the HTTPS port, garbage, half a ClientHello (closed at
    the 10 s deadline);
  - Ctrl+C with two downloads in flight: prefixes only, nothing answers;
  - `--stop-after 8` on 8444: good, refused and abandoned connections, then
    the server stops by itself and reports 0 sockets, files, jobs, TLS
    sessions and credentials still open;
  - the private key's bytes never appear in any response or on the screen;
    after the guest powers off the site is unchanged.

Not here (tools/webserver_tls_host_test.py covers them): no entropy (TCP
itself needs it in this image), more broken credential sets, and a client
that stops reading (QEMU's user network buffers the whole response).

Usage: webserver_tls_qemu_test.py ISO SEED   (KOS_QEMU_CPUS: 1 and 4 by default)
"""
from pathlib import Path
import base64
import functools
import http.server
import os
import re
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
from shell_scrollback_test import run
from webserver_listen_qemu_test import nothing_answers
import webserver_static_qemu_test as static

BIG = 512 * 1024
SITE = {
    "index.html": static.page("home", 3000),
    "styles.css": b"body { color: #123; }\n",
    "big.html": static.page("big", BIG),
}
LAB_DIR = "::/home/users/0/tls-lab"
NAME = "kos.test"


def openssl(*args):
    subprocess.run(["openssl", *map(str, args)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def make_credentials(d):
    """A laboratory root; lab (good), other (its key for mismatch), garbage"""
    openssl("req", "-new", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
            "-days", "2", "-subj", "/CN=KOs Lab Root", "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-keyout", d / "ca.key", "-out", d / "ca.pem")
    ext = d / "leaf.ext"
    ext.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                   f"extendedKeyUsage=serverAuth\nsubjectAltName=DNS:{NAME},IP:127.0.0.1\n")
    for name in ("lab", "other"):
        openssl("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                "-subj", f"/CN={NAME}", "-keyout", d / f"{name}.key", "-out", d / f"{name}.csr")
        openssl("x509", "-req", "-in", d / f"{name}.csr", "-CA", d / "ca.pem", "-CAkey", d / "ca.key",
                "-CAcreateserial", "-days", "1", "-sha256", "-extfile", ext, "-out", d / f"{name}.leaf")
        (d / f"{name}.crt").write_bytes((d / f"{name}.leaf").read_bytes() + (d / "ca.pem").read_bytes())
    files = {"lab.crt": d / "lab.crt", "lab.key": d / "lab.key",
             "mismatch.crt": d / "lab.crt", "mismatch.key": d / "other.key",
             "garbage.key": d / "lab.key"}
    (d / "garbage.crt").write_bytes(b"-----BEGIN CERTIFICATE-----\nnot a certificate\n-----END CERTIFICATE-----\n")
    files["garbage.crt"] = d / "garbage.crt"
    return d / "ca.pem", files


def key_secrets(key_pem):
    """Pieces of the private key that must never leave the server"""
    body = b"".join(l for l in key_pem.splitlines() if l and not l.startswith(b"-----"))
    der = base64.b64decode(body)
    return [body[i:i + 24] for i in range(0, len(body) - 24, 24)] + [der[i:i + 16] for i in range(0, len(der) - 16, 16)]


def released_all(text):
    return ("released: 0 sockets, 0 files, 0 jobs still open" in text and
            "released TLS: 0 sessions, 0 credentials still open" in text)


def tls_context(ca, version=ssl.TLSVersion.TLSv1_3):
    ctx = ssl.create_default_context(cafile=str(ca))
    ctx.minimum_version = ctx.maximum_version = version
    return ctx


class TlsGet(threading.Thread):
    """GET over TLS in a thread: the handshake time, the bytes, how it ended"""

    def __init__(self, port, ca, path, start=True):
        super().__init__(daemon=True)
        self.port, self.ca, self.path = port, ca, path
        self.data, self.version, self.cipher, self.error = b"", None, None, None
        self.handshake = None
        if start:
            self.start()

    def run(self):
        try:
            t = time.monotonic()
            with socket.create_connection(("127.0.0.1", self.port), timeout=120) as raw:
                with tls_context(self.ca).wrap_socket(raw, server_hostname=NAME) as s:
                    self.handshake = time.monotonic() - t
                    self.version, self.cipher = s.version(), s.cipher()[0]
                    s.sendall(f"GET {self.path} HTTP/1.1\r\nHost: {NAME}\r\n\r\n".encode())
                    while True:
                        part = s.recv(65536)
                        if not part:
                            break
                        self.data += part
        except (OSError, ssl.SSLError) as e:
            self.error = e

    def result(self, budget=300):
        self.join(budget)
        head, _, body = self.data.partition(b"\r\n\r\n")
        return head.decode("latin-1"), body


def closed_without_answer(port, payload, budget):
    """Sends payload, reads until the server closes: nothing in clear"""
    with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
        if payload:
            s.sendall(payload)
        s.settimeout(budget)
        data, t = b"", time.monotonic()
        try:
            while True:
                part = s.recv(4096)
                if not part:
                    break
                data += part
        except ConnectionResetError:
            pass
        assert b"HTTP/" not in data, data[:80]
        assert not data or data[0] == 0x15, data[:16]       # at most a TLS alert
        return time.monotonic() - t, data


def half_client_hello(ca):
    out = ssl.MemoryBIO()
    obj = tls_context(ca).wrap_bio(ssl.MemoryBIO(), out, server_hostname=NAME)
    try:
        obj.do_handshake()
    except ssl.SSLWantReadError:
        pass
    hello = out.read()
    return hello[:len(hello) // 2]


class Scenario(static.Scenario):
    def __init__(self):
        super().__init__()
        self.results = []
        self.second_port = static.free_port()
        self.seen = []                  # every byte a client got, for the key check

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on",
                "-netdev", f"user,id=lab,restrict=on,hostfwd=tcp:127.0.0.1:{self.host_port}-:8443,"
                           f"hostfwd=tcp:127.0.0.1:{self.second_port}-:8444",
                "-device", "e1000,netdev=lab"]

    def snapshot(self):
        saved = static.SITE
        static.SITE = SITE
        try:
            return super().snapshot()
        finally:
            static.SITE = saved

    def prepare(self, disk, temp):
        self.disk, self.temp = disk, temp
        self.vga = temp / "tls-vga.bin"
        config = temp / "network.cfg"
        config.write_text("ifname=eth0\nmode=static\nip=10.0.2.15\nmask=255.255.255.0\n"
                          "gateway=10.0.2.2\ndns=10.0.2.3\n", encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        for d in ("::/home/users", "::/home/users/0", static.SITE_DIR, LAB_DIR):
            subprocess.run(["mmd", "-D", "s", "-i", str(disk), d], capture_output=True)
        self.site = temp / "reference-site"
        self.site.mkdir()
        for name, data in SITE.items():
            (self.site / name).write_bytes(data)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(self.site / name), f"{static.SITE_DIR}/{name}"],
                           check=True)
        creds = temp / "creds"
        creds.mkdir()
        self.ca, files = make_credentials(creds)
        self.secrets = key_secrets((creds / "lab.key").read_bytes())
        for name, path in files.items():
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(path), f"{LAB_DIR}/{name}"], check=True)
        self.before = self.snapshot()

    def requests(self, screen, command, prompt_ready, expect, fresh, run_and_expect, key):
        class Quiet(http.server.SimpleHTTPRequestHandler):
            def log_message(self, *args):
                pass
        handler = functools.partial(Quiet, directory=str(self.site))
        reference = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=reference.serve_forever, daemon=True).start()
        try:
            self.serve(reference.server_address[1], screen, command, prompt_ready, expect, fresh, run_and_expect, key)
        finally:
            reference.shutdown()
        for text in [screen()] + self.seen:
            blob = text.encode() if isinstance(text, str) else text
            assert not any(piece in blob for piece in self.secrets), "the private key left the server"
        self.results.append("the key in no response and not on screen")

    def serve(self, ref_port, screen, command, prompt_ready, expect, fresh, run_and_expect, key):
        port = self.host_port
        # 1. refused at start: nothing listens, nothing in clear
        for cert, reason in (("missing", "no such certificate or key"),
                             ("mismatch", "does not match the certificate"),
                             ("garbage", "does not parse")):
            run_and_expect(f"webserver serve lan --https --cert {cert}", "nothing is served", 60)
            assert reason in screen(), screen()
            assert nothing_answers(port), f"something answers after the {cert} refusal"
        run_and_expect("webserver serve /home/users/0/tls-lab lan --https --cert lab", "may not be published")
        self.results.append("refused at start: missing, mismatched, malformed credentials, the key folder")

        # 2. serving: three clients, the same bytes as the reference server
        fresh()
        command("webserver serve lan --https --cert lab")
        expect(lambda: "serving /home/users/0/www on https://10.0.2.15:8443/ (lan)" in screen(), "serving")
        assert "TLS 1.3 only, certificate lab" in screen(), screen()
        import urllib.request
        for name, data in SITE.items():
            head, body = TlsGet(port, self.ca, "/" + name).result()
            with urllib.request.urlopen(f"http://127.0.0.1:{ref_port}/{name}", timeout=30) as r:
                ref = r.read()
            assert head.startswith("HTTP/1.1 200 ") and body == ref == data, (name, head[:80], len(body))
            self.seen.append(head.encode() + body)
        probe = TlsGet(port, self.ca, "/index.html")
        probe.result()
        assert probe.version == "TLSv1.3", probe.version
        brief = subprocess.run(["openssl", "s_client", "-connect", f"127.0.0.1:{port}", "-tls1_3",
                                "-CAfile", str(self.ca), "-verify_return_error", "-verify_hostname", NAME,
                                "-servername", NAME, "-brief"],
                               input=b"", capture_output=True, timeout=120).stderr.decode()
        assert "Protocol version: TLSv1.3" in brief and "Verification: OK" in brief, brief
        curl = subprocess.run(["curl", "-sS", "--tlsv1.3", "--cacert", str(self.ca), "--resolve",
                               f"{NAME}:{port}:127.0.0.1", "-w", "%{time_appconnect} %{time_total}",
                               "-o", str(self.temp / "curl.bin"), f"https://{NAME}:{port}/big.html"],
                              capture_output=True, timeout=300, text=True)
        assert curl.returncode == 0, curl.stderr
        got = (self.temp / "curl.bin").read_bytes()
        assert got == SITE["big.html"], len(got)
        self.seen.append(got)
        appconnect, total = map(float, curl.stdout.split())
        self.results.append(f"TLS 1.3 ({probe.cipher}) verified by Python, OpenSSL and curl; files as the "
                            f"reference server; handshake {probe.handshake:.2f} s; 512 KiB by curl at "
                            f"{BIG / 1024 / (total - appconnect):.0f} KiB/s")
        t0 = time.monotonic()
        three = [TlsGet(port, self.ca, "/big.html") for _ in range(3)]
        for g in three:
            head, body = g.result()
            assert body == SITE["big.html"], (head[:80], len(body), g.error)
            self.seen.append(body)
        self.results.append(f"3 x 512 KiB at once exact in {time.monotonic() - t0:.1f} s")

        # 3. refused without an answer; the server goes on
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=60) as raw:
                tls_context(self.ca, ssl.TLSVersion.TLSv1_2).wrap_socket(raw, server_hostname=NAME)
            raise AssertionError("a TLS 1.2 client was accepted")
        except ssl.SSLError as e:
            tls12 = e.reason
        closed_without_answer(port, f"GET /index.html HTTP/1.1\r\nHost: {NAME}\r\n\r\n".encode(), 30)
        closed_without_answer(port, os.urandom(300), 30)
        waited, _ = closed_without_answer(port, half_client_hello(self.ca), 40)
        assert 8 <= waited <= 25, waited
        head, body = TlsGet(port, self.ca, "/styles.css").result()
        assert body == SITE["styles.css"], head
        expect(lambda: "no TLS (handshake too slow)" in screen(), "the log names the slow handshake", 60)
        self.results.append(f"refused, nothing in clear: TLS 1.2 ({tls12}), plain HTTP, garbage, "
                            f"half a ClientHello (closed after {waited:.0f} s)")

        # 4. Ctrl+C mid-transfer: prefixes, everything released
        running = [TlsGet(port, self.ca, "/big.html") for _ in range(2)]
        expect(lambda: all(len(g.data) > 20000 for g in running), "downloads under way", 120)
        key("ctrl", "c")                # the kernel ends the process and releases what it held
        expect(lambda: "stopped (Ctrl+C)" in screen(), "Ctrl+C", 60)
        expect(prompt_ready, "prompt after Ctrl+C")
        for g in running:
            head, body = g.result(60)
            assert head.startswith("HTTP/1.1 200 ") and len(body) < BIG and SITE["big.html"].startswith(body)
        assert nothing_answers(port), "the site still answers after Ctrl+C"
        self.results.append("Ctrl+C mid-transfer: prefixes only, listener gone")

        # 5. --stop-after 8: good, refused and abandoned, then a clean stop
        port = self.second_port
        fresh()
        command("webserver serve lan 8444 --https --cert lab --stop-after 8")
        expect(lambda: "on https://10.0.2.15:8444/" in screen(), "serving on 8444", 60)
        gets = [TlsGet(port, self.ca, p, start=False) for p in ("/index.html", "/big.html", "/styles.css")]
        for g in gets:
            g.start()
        for g, want in zip(gets, ("index.html", "big.html", "styles.css")):
            assert g.result()[1] == SITE[want], (want, g.error)
        # one at a time from here: none lands on the busy slot's 503
        with socket.create_connection(("127.0.0.1", port), timeout=10):
            pass                                            # connects and leaves
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=60) as raw:
                tls_context(self.ca, ssl.TLSVersion.TLSv1_2).wrap_socket(raw, server_hostname=NAME)
        except ssl.SSLError:
            pass
        closed_without_answer(port, b"GET / HTTP/1.0\r\n\r\n", 30)
        missing = TlsGet(port, self.ca, "/missing.html")
        assert missing.result()[0].startswith("HTTP/1.1 404 "), missing.data[:60]
        last = TlsGet(port, self.ca, "/index.html")
        assert last.result()[1] == SITE["index.html"], last.error
        expect(lambda: "webserver: released:" in screen(), "the server stops after 8", 120)
        expect(prompt_ready, "prompt after the stop")
        text = screen()
        assert released_all(text), text
        m = re.search(r"stopped: (\d+) connections.*?TLS: (\d+) handshakes, (\d+) connections without TLS", text, re.S)
        assert m and m.group(1) == "8" and m.group(2) == "5" and m.group(3) == "3", text
        sleep = re.search(r"asleep (\d+)% of", text)
        self.results.append(f"--stop-after 8: 5 handshakes, 3 without TLS, 0 left open, asleep {sleep.group(1)}%")
        assert nothing_answers(port), "8444 still answers after the stop"


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[-1])
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    cpus = [c for c in os.environ.get("KOS_QEMU_CPUS", "1,4").split(",") if c]
    with tempfile.TemporaryDirectory(prefix="webserver-tls-") as root:
        trusted = authorized_iso(iso, Path(root))
        for cpu in cpus:
            os.environ["KOS_QEMU_CPUS"] = cpu
            scenario = Scenario()
            with tempfile.TemporaryDirectory(prefix="webserver-tls-vm-") as vm:
                run(trusted, seed, False, Path(vm), scenario=scenario)
                after = scenario.snapshot()
                assert after[1] == scenario.before[1], "site files changed"
            scenario.results.append("0 changes on the content disk")
            print(f"webserver HTTPS: PASS ({cpu} vCPU: " + "; ".join(scenario.results) + ")", flush=True)
