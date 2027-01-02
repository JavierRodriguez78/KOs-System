#!/usr/bin/env python3
"""Host test of the web server's HTTPS (#619, kernel/docs/webserver-tls.md).

Builds the pinned Mbed TLS natively with the server profile
(kernel/user/web_tls_server_config.h; entropy only from a driver, as in KOs)
and links it with the real engine, connection service, static handler and
TLS adapter (kernel/user/webserver/tls/ws_kos_tls.c) over host sockets
(tools/tests/ws_tls_host_server.c, with ASan and UBSan). Then runs it
against OpenSSL, curl and Python's ssl with ephemeral laboratory
certificates:
  - TLS 1.3 negotiated and verified (CA, name), the site's bytes exact
    (small files, a 512 KiB file, three at once), EC P-256 and RSA 2048;
  - refused without answering: a TLS 1.2-only client, plain HTTP, garbage,
    a client that sends nothing or stops mid-handshake, one that leaves;
    a client that stops reading is cut at the send timeout;
  - refused at start, with nothing listening: a key that does not match,
    malformed certificate or key, an encrypted key, a missing key, a CA
    certificate as the leaf, a chain out of order, RSA 1024, and no entropy;
  - at the end, nothing open: sessions, credentials, sockets, files.
Nothing is downloaded; the certificates live in a temporary folder.

usage: webserver_tls_host_test.py MBEDTLS_ARCHIVE
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import signal
import socket
import ssl
import subprocess
import sys
import tarfile
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
USER = ROOT / "kernel" / "user"
WS = USER / "webserver"
sys.path.insert(0, str(ROOT / "tools"))
sys.dont_write_bytecode = True
from kos_tls_lib import SHA256, VERSION, SOURCES, INCLUDES   # noqa: E402


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def build(archive, out):
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise SystemExit("Mbed TLS archive SHA-256 mismatch")
    with tarfile.open(archive) as tf:
        tf.extractall(out, filter="data")
    src = out / f"mbedtls-{VERSION}"
    inc = [f"-I{src / d}" for d in INCLUDES]
    cfg = [f'-DMBEDTLS_USER_CONFIG_FILE="{USER / "web_tls_server_config.h"}"',
           f'-DTF_PSA_CRYPTO_USER_CONFIG_FILE="{ROOT / "tools/tests/ws_tls_host_psa_config.h"}"']
    files = [f for d in SOURCES for f in sorted((src / d).glob("*.c"))]
    objs = out / "obj"
    objs.mkdir()
    cc = os.environ.get("CC", "gcc")

    def compile_one(i_f):
        i, f = i_f
        o = objs / f"{i}.o"
        run(cc, "-O1", "-w", *cfg, *inc, "-c", f, "-o", o)
        return o
    with ThreadPoolExecutor(os.cpu_count() or 2) as pool:
        objects = list(pool.map(compile_one, enumerate(files)))
    exe = out / "server"
    run(cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
        "-fno-sanitize-recover=all", *cfg, *inc, f"-I{WS}", f"-I{USER}",
        ROOT / "tools/tests/ws_tls_host_server.c", WS / "tls/ws_kos_tls.c", *sorted(WS.glob("ws_*.c")),
        *objects, "-o", exe)
    return exe


def openssl(*args, **kw):
    return run("openssl", *args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **kw)


def make_pki(d):
    """A laboratory root, good leaves (EC, RSA) and the broken sets"""
    ca_key, ca = d / "ca.key", d / "ca.pem"
    openssl("req", "-new", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
            "-days", "2", "-subj", "/CN=KOs Lab Root", "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-keyout", ca_key, "-out", ca)
    ext = d / "leaf.ext"
    ext.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                   "extendedKeyUsage=serverAuth\nsubjectAltName=DNS:localhost,IP:127.0.0.1\n")

    def leaf(name, newkey):
        openssl("req", "-new", "-newkey", *newkey, "-nodes", "-subj", "/CN=localhost",
                "-keyout", d / f"{name}.key", "-out", d / f"{name}.csr")
        openssl("x509", "-req", "-in", d / f"{name}.csr", "-CA", ca, "-CAkey", ca_key, "-CAcreateserial",
                "-days", "1", "-sha256", "-extfile", ext, "-out", d / f"{name}.leaf")
        (d / f"{name}.crt").write_bytes((d / f"{name}.leaf").read_bytes() + ca.read_bytes())
    leaf("ec", ["ec", "-pkeyopt", "ec_paramgen_curve:prime256v1"])
    leaf("rsa", ["rsa:2048"])
    leaf("weak", ["rsa:1024"])
    leaf("other", ["ec", "-pkeyopt", "ec_paramgen_curve:prime256v1"])
    # a server certificate that names no host (no subjectAltName): #620
    bare = d / "bare.ext"
    bare.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                    "extendedKeyUsage=serverAuth\n")
    openssl("x509", "-req", "-in", d / "other.csr", "-CA", ca, "-CAkey", ca_key, "-CAcreateserial",
            "-days", "1", "-sha256", "-extfile", bare, "-out", d / "nonames.leaf")
    (d / "nonames.crt").write_bytes((d / "nonames.leaf").read_bytes() + ca.read_bytes())
    (d / "nonames.key").write_bytes((d / "other.key").read_bytes())
    # broken sets
    (d / "mismatch.crt").write_bytes((d / "ec.crt").read_bytes())
    (d / "mismatch.key").write_bytes((d / "other.key").read_bytes())
    (d / "garbage.crt").write_bytes(b"-----BEGIN CERTIFICATE-----\nnot a certificate\n-----END CERTIFICATE-----\n")
    (d / "garbage.key").write_bytes((d / "ec.key").read_bytes())
    (d / "badkey.crt").write_bytes((d / "ec.crt").read_bytes())
    (d / "badkey.key").write_bytes(b"-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n")
    (d / "nokey.crt").write_bytes((d / "ec.crt").read_bytes())
    (d / "cacert.crt").write_bytes(ca.read_bytes())
    (d / "cacert.key").write_bytes(ca_key.read_bytes())
    # the leaf, then a certificate that did not issue it
    (d / "order.crt").write_bytes((d / "ec.leaf").read_bytes() + (d / "other.leaf").read_bytes())
    (d / "order.key").write_bytes((d / "ec.key").read_bytes())
    (d / "locked.crt").write_bytes((d / "ec.crt").read_bytes())
    openssl("pkey", "-in", d / "ec.key", "-aes256", "-passout", "pass:secret", "-out", d / "locked.key")
    return ca


def make_site(d):
    site = d / "site"
    site.mkdir()
    files = {"index.html": b"<!doctype html><title>KOs</title><p>TLS 1.3</p>\n",
             "style.css": b"body { color: #123; }\n",
             "big.html": bytes((i * 31 + i // 1024) % 251 for i in range(512 * 1024))}
    for name, data in files.items():
        (site / name).write_bytes(data)
    return site, files


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Server:
    def __init__(self, exe, site, creds, name, env=None):
        self.port = free_port()
        self.p = subprocess.Popen([str(exe), str(self.port), str(site), str(creds), name],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                  env={**os.environ, **(env or {})})
        self.first = self.p.stdout.readline().strip()
        self.info = None
        if self.first.startswith("INFO "):          # the certificate's names and date, then READY
            self.info = self.first
            self.first = self.p.stdout.readline().strip()
        self.lines = []
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.p.stdout:
            self.lines.append(line.strip())

    def stop(self):
        self.p.terminate()
        self.p.wait(10)
        self.reader.join(5)
        err = self.p.stderr.read()
        assert self.p.returncode == 0, (self.p.returncode, err)
        assert "ERROR: AddressSanitizer" not in err and "runtime error" not in err, err
        summary = [x for x in self.lines if x.startswith("SUMMARY")]
        assert summary, self.lines
        return dict(kv.split("=") for kv in summary[-1].split()[1:])


def context(ca, version=ssl.TLSVersion.TLSv1_3):
    ctx = ssl.create_default_context(cafile=str(ca))
    ctx.minimum_version = ctx.maximum_version = version
    return ctx


def fetch(port, ca, path, name="localhost"):
    with socket.create_connection(("127.0.0.1", port), timeout=30) as raw:
        with context(ca).wrap_socket(raw, server_hostname=name) as s:
            assert s.version() == "TLSv1.3", s.version()
            s.sendall(f"GET /{path} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())
            data = b""
            while True:
                part = s.recv(65536)
                if not part:
                    break
                data += part
            head, _, body = data.partition(b"\r\n\r\n")
            return head.decode(), body, s.cipher()


def refused_at_start(exe, site, creds, name, reason, env=None):
    srv = Server(exe, site, creds, name, env)
    srv.p.wait(20)
    assert srv.p.returncode == 2, (name, srv.first, srv.p.stderr.read())
    assert srv.first.startswith("REFUSED") and reason in srv.first, (name, srv.first)
    assert srv.first.endswith("listening 0"), srv.first
    with socket.socket() as s:                  # nothing listens
        assert s.connect_ex(("127.0.0.1", srv.port)) != 0
    print(f"refused at start ({name}): {srv.first[len('REFUSED '):]}", flush=True)


def closed_without_answer(sock, budget):
    """Reads until the server closes: no HTTP bytes, at most a TLS alert"""
    sock.settimeout(budget)
    data = b""
    t0 = time.monotonic()
    try:
        while True:
            part = sock.recv(4096)
            if not part:
                break
            data += part
    except ConnectionResetError:
        pass
    assert b"HTTP/" not in data, data[:80]
    assert not data or data[0] == 0x15, data[:16]          # an alert record, if anything
    return time.monotonic() - t0


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    archive = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="kos-ws-tls-") as tmp:
        d = Path(tmp)
        exe = build(archive, d)
        creds = d / "creds"
        creds.mkdir()
        ca = make_pki(creds)
        site, files = make_site(d)

        # -- the good EC server
        srv = Server(exe, site, creds, "ec")
        assert srv.first == f"READY {srv.port}", srv.first
        assert srv.info.startswith("INFO names=localhost, 127.0.0.1 until=20") and srv.info.endswith("trusted=1"), srv.info
        print(f"certificate: {srv.info[5:]}", flush=True)
        port = srv.port
        for name, data in files.items():
            head, body, cipher = fetch(port, ca, name)
            assert head.startswith("HTTP/1.1 200 "), head
            assert body == data, (name, len(body), len(data))
        ctype = fetch(port, ca, "style.css")[0]
        assert "Content-Type: text/css" in ctype, ctype
        print(f"Python ssl: TLS 1.3 ({cipher[0]}), verified, {len(files)} files exact", flush=True)
        out = subprocess.run(["openssl", "s_client", "-connect", f"127.0.0.1:{port}", "-tls1_3",
                              "-CAfile", str(ca), "-verify_return_error", "-verify_hostname", "localhost",
                              "-servername", "localhost", "-quiet"],
                             input=b"GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n",
                             capture_output=True, timeout=30)
        assert out.returncode == 0, out.stderr.decode()
        assert out.stdout.endswith(files["index.html"]), out.stdout[-80:]
        brief = subprocess.run(["openssl", "s_client", "-connect", f"127.0.0.1:{port}", "-tls1_3",
                                "-CAfile", str(ca), "-verify_return_error", "-brief"],
                               input=b"", capture_output=True, timeout=30).stderr.decode()
        assert "Protocol version: TLSv1.3" in brief and "Verification: OK" in brief, brief
        print("openssl s_client: " + " / ".join(x.strip() for x in brief.splitlines()
                                                 if x.startswith(("Protocol", "Ciphersuite", "Peer signature type"))),
              flush=True)
        curl = subprocess.run(["curl", "-sS", "--tlsv1.3", "--cacert", str(ca), "--resolve",
                               f"localhost:{port}:127.0.0.1", f"https://localhost:{port}/big.html"],
                              capture_output=True, timeout=60)
        assert curl.returncode == 0 and curl.stdout == files["big.html"], curl.stderr
        print("curl: 512 KiB exact", flush=True)

        # three big downloads at once
        results = [None] * 3

        def one(i):
            results[i] = fetch(port, ca, "big.html")[1]
        threads = [threading.Thread(target=one, args=(i,)) for i in range(3)]
        for t in threads:
            t.start()
        for t in threads:
            t.join(60)
        assert all(r == files["big.html"] for r in results)
        print("three 512 KiB downloads at once: exact", flush=True)

        # refused without any answer
        try:
            fetch_ctx = context(ca, ssl.TLSVersion.TLSv1_2)
            with socket.create_connection(("127.0.0.1", port), timeout=10) as raw:
                fetch_ctx.wrap_socket(raw, server_hostname="localhost")
            raise AssertionError("a TLS 1.2 client was accepted")
        except ssl.SSLError as err:
            print(f"TLS 1.2 client refused: {err.reason}", flush=True)
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            s.sendall(b"GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n")
            closed_without_answer(s, 5)
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            s.sendall(os.urandom(300))
            closed_without_answer(s, 5)
        print("plain HTTP and garbage on the HTTPS port: closed, nothing in clear", flush=True)
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            waited = closed_without_answer(s, 6)
            assert 1.5 <= waited <= 3.5, waited
        # half a ClientHello, then nothing
        hello = bytearray()
        inner = ssl.MemoryBIO(), ssl.MemoryBIO()
        obj = context(ca).wrap_bio(*inner, server_hostname="localhost")
        try:
            obj.do_handshake()
        except ssl.SSLWantReadError:
            hello = inner[1].read()
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            s.sendall(hello[:len(hello) // 2])
            waited = closed_without_answer(s, 6)
            assert 1.5 <= waited <= 3.5, waited
        print("silent client and half a ClientHello: closed at the 2 s handshake deadline", flush=True)
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            s.sendall(hello)
        # a client that stops reading a big file: cut at the 3 s send timeout
        raw = socket.socket()
        raw.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)     # before the SYN: a small window
        raw.settimeout(10)
        raw.connect(("127.0.0.1", port))
        s = context(ca).wrap_socket(raw, server_hostname="localhost")
        s.sendall(b"GET /big.html HTTP/1.1\r\nHost: localhost\r\n\r\n")
        s.recv(100)
        time.sleep(6)
        got = 100
        try:
            while True:
                part = s.recv(65536)
                if not part:
                    break
                got += len(part)
        except (ssl.SSLError, ConnectionResetError):
            pass
        s.close()
        assert got < len(files["big.html"]), got
        print(f"stalled reader cut after {got} of {len(files['big.html'])} bytes", flush=True)
        # still serving afterwards
        assert fetch(port, ca, "index.html")[1] == files["index.html"]
        time.sleep(0.5)
        stats = srv.stop()
        assert stats["sessions"] == "0" and stats["credentials"] == "0", stats
        assert stats["sockets"] == "0" and stats["files"] == "0", stats
        assert int(stats["refused"]) >= 6 and int(stats["timeouts"]) >= 1, stats
        print(f"EC server: {stats['accepted']} connections, {stats['handshakes']} handshakes, "
              f"{stats['refused']} refused; released: 0 sessions, credentials, sockets, files", flush=True)

        # -- RSA 2048
        srv = Server(exe, site, creds, "rsa")
        assert srv.first == f"READY {srv.port}", srv.first
        head, body, cipher = fetch(srv.port, ca, "index.html")
        assert body == files["index.html"]
        stats = srv.stop()
        assert stats["sessions"] == "0" and stats["sockets"] == "0"
        print(f"RSA 2048 server: TLS 1.3 ({cipher[0]}), exact", flush=True)

        # -- refused at start: nothing listens, nothing served in clear
        refused_at_start(exe, site, creds, "mismatch", "does not match")
        refused_at_start(exe, site, creds, "garbage", "does not parse")
        refused_at_start(exe, site, creds, "badkey", "private key does not parse")
        refused_at_start(exe, site, creds, "locked", "private key does not parse")
        refused_at_start(exe, site, creds, "nokey", "no such certificate")
        refused_at_start(exe, site, creds, "missing", "no such certificate")
        refused_at_start(exe, site, creds, "cacert", "not for a TLS server")
        refused_at_start(exe, site, creds, "order", "not in order")
        refused_at_start(exe, site, creds, "weak", "not accepted")
        refused_at_start(exe, site, creds, "ec", "no trusted entropy", {"WS_TLS_NO_ENTROPY": "1"})
        # #620: names and validity (the leaves last a day, the root two)
        refused_at_start(exe, site, creds, "nonames", "names no host")
        now = int(time.time())
        refused_at_start(exe, site, creds, "ec", "has expired", {"WS_TLS_NOW": str(now + 3 * 86400)})
        refused_at_start(exe, site, creds, "ec", "not valid yet", {"WS_TLS_NOW": str(now - 10 * 86400)})
        srv = Server(exe, site, creds, "ec", {"WS_TLS_UNTRUSTED": "1", "WS_TLS_NOW": str(now + 3 * 86400)})
        assert srv.first == f"READY {srv.port}" and srv.info.endswith("trusted=0"), (srv.first, srv.info)
        assert fetch(srv.port, ca, "index.html")[1] == files["index.html"]
        srv.stop()
        print("without trusted time: served, dates not checked (the program warns)", flush=True)
        reload_test(exe, site, creds, ca, files)
        print("webserver TLS host test: PASS", flush=True)


def peer_cert(port, ca):
    with socket.create_connection(("127.0.0.1", port), timeout=30) as raw:
        with context(ca).wrap_socket(raw, server_hostname="localhost") as s:
            return s.getpeercert(binary_form=True)


def pem_leaf_der(path):
    text = path.read_text()
    first = text[:text.index("-----END CERTIFICATE-----") + 25]
    return ssl.PEM_cert_to_DER_cert(first)


def reload_test(exe, site, creds, ca, files):
    """#620: the credentials replaced while serving. New connections get the
    new certificate, a download in flight finishes on the old one, and a
    refused replacement leaves the current certificate in use."""
    live = creds / "live"
    def put(name):
        for ext in ("crt", "key"):
            (creds / f"live.{ext}").write_bytes((creds / f"{name}.{ext}").read_bytes())
    put("ec")
    srv = Server(exe, site, creds, "live")
    assert srv.first == f"READY {srv.port}", srv.first
    port = srv.port
    assert peer_cert(port, ca) == pem_leaf_der(creds / "ec.crt")
    # a slow download holds a session on the first certificate
    raw = socket.socket()
    raw.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    raw.settimeout(10)
    raw.connect(("127.0.0.1", port))
    slow = context(ca).wrap_socket(raw, server_hostname="localhost")
    assert slow.getpeercert(binary_form=True) == pem_leaf_der(creds / "ec.crt")
    slow.sendall(b"GET /big.html HTTP/1.1\r\nHost: localhost\r\n\r\n")
    data = slow.recv(1000)
    def wait_line(prefix):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            hits = [x for x in srv.lines if x.startswith(prefix)]
            if hits:
                srv.lines.remove(hits[0])
                return hits[0]
            time.sleep(0.05)
        raise AssertionError((prefix, srv.lines))
    put("other")
    srv.p.send_signal(signal.SIGUSR1)
    line = wait_line("RELOAD")
    assert line.startswith("RELOAD OK names=localhost"), line
    assert peer_cert(port, ca) == pem_leaf_der(creds / "other.crt")
    # the old session keeps its certificate and finishes exactly
    while True:
        part = slow.recv(65536)
        if not part:
            break
        data += part
    slow.close()
    assert data.partition(b"\r\n\r\n")[2] == files["big.html"], len(data)
    # a replacement that does not pass the checks: the current one stays
    put("mismatch")
    srv.p.send_signal(signal.SIGUSR1)
    line = wait_line("RELOAD")
    assert line.startswith("RELOAD REFUSED the private key does not match") and line.endswith("credentials=1"), line
    assert peer_cert(port, ca) == pem_leaf_der(creds / "other.crt")
    assert fetch(port, ca, "index.html")[1] == files["index.html"]
    stats = srv.stop()
    assert stats["sessions"] == "0" and stats["credentials"] == "0" and stats["sockets"] == "0", stats
    print("reload while serving: new connections get the new certificate, a download in flight "
          "finishes on the old one; a refused one leaves the current one; 0 sessions, credentials left",
          flush=True)


if __name__ == "__main__":
    main()
