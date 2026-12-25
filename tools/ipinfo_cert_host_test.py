#!/usr/bin/env python3
"""Host test of ipinfo's certificate inspection (#445): the TLS adapter's
handshake-only mode (kernel/user/web_tls.c) and the certificate report
(kernel/user/cert_report.c), built natively against the pinned Mbed TLS and
run against local TLS 1.3 servers with laboratory certificates: valid, expired,
wrong name, self-signed, no clock, and an address without SNI. Offline.

usage: ipinfo_cert_host_test.py MBEDTLS_ARCHIVE [--internet]
       --internet also inspects www.example.org:443 (needs the network)
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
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
sys.path.insert(0, str(ROOT / "tools"))
sys.dont_write_bytecode = True
from kos_tls_lib import SHA256, VERSION, SOURCES, INCLUDES   # noqa: E402
import web_ca_bundle                                          # noqa: E402

FLAGS_EXPIRED, FLAGS_CN, FLAGS_NOT_TRUSTED, FLAGS_FUTURE = 0x01, 0x04, 0x08, 0x200


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def build(archive, out):
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise SystemExit("Mbed TLS archive SHA-256 mismatch")
    with tarfile.open(archive) as tf:
        tf.extractall(out, filter="data")
    src = out / f"mbedtls-{VERSION}"
    inc = [f"-I{src / d}" for d in INCLUDES] + [f"-I{USER}"]
    files = [f for d in SOURCES for f in sorted((src / d).glob("*.c"))]
    objs = out / "obj"
    objs.mkdir()
    cc = os.environ.get("CC", "gcc")

    def compile_one(i_f):
        i, f = i_f
        o = objs / f"{i}.o"
        run(cc, "-O1", "-w", *inc, "-c", f, "-o", o)
        return o
    with ThreadPoolExecutor(os.cpu_count() or 2) as pool:
        objects = list(pool.map(compile_one, enumerate(files)))
    exe = out / "client"
    run(cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
        *inc, USER / "web_tls.c", USER / "cert_report.c", ROOT / "tools/tests/ipinfo_cert_host_client.c",
        *objects, "-o", exe)
    return exe


def openssl(*args):
    run("openssl", *args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def make_pki(out):
    """A laboratory root and leaves signed by it, plus a self-signed leaf"""
    ca_key, ca = out / "ca.key", out / "ca.pem"
    openssl("req", "-new", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
            "-days", "30", "-subj", "/CN=KOs Lab Root", "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-keyout", ca_key, "-out", ca)
    leaves = {}
    for name, san, dates in (("good", "DNS:tls.test,IP:127.0.0.1", None),
                             ("expired", "DNS:tls.test", ("200101000000Z", "200201000000Z"))):
        key, csr, crt, ext = (out / f"{name}.{e}" for e in ("key", "csr", "pem", "ext"))
        ext.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                       f"extendedKeyUsage=serverAuth\nsubjectAltName={san}\n")
        openssl("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
                "-subj", "/CN=tls.test", "-keyout", key, "-out", csr)
        if dates:
            # openssl x509 has no explicit dates before 3.4: a minimal CA (OpenSSL 3.0)
            db = out / f"{name}-db"
            db.mkdir()
            (db / "index.txt").write_text("")
            cnf = out / f"{name}.cnf"
            cnf.write_text(f"[ca]\ndefault_ca=lab\n[lab]\ndatabase={db}/index.txt\nnew_certs_dir={db}\n"
                           f"serial={db}/serial\ndefault_md=sha256\npolicy=any\n[any]\ncommonName=supplied\n")
            (db / "serial").write_text("1000\n")
            openssl("ca", "-batch", "-config", cnf, "-cert", ca, "-keyfile", ca_key, "-in", csr, "-out", crt,
                    "-extfile", ext, "-startdate", dates[0], "-enddate", dates[1], "-notext")
        else:
            openssl("x509", "-req", "-in", csr, "-CA", ca, "-CAkey", ca_key, "-CAcreateserial", "-sha256",
                    "-extfile", ext, "-out", crt, "-days", "10")
        leaves[name] = (key, crt)
    key, crt = out / "self.key", out / "self.pem"
    openssl("req", "-new", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes",
            "-days", "10", "-subj", "/CN=tls.test", "-addext", "subjectAltName=DNS:tls.test",
            "-keyout", key, "-out", crt)
    leaves["self"] = (key, crt)
    der = out / "ca.der"
    openssl("x509", "-in", ca, "-outform", "DER", "-out", der)
    bundle = web_ca_bundle.pack([der.read_bytes()])
    kca = out / "roots.kca"
    kca.write_bytes(bundle)
    return kca, hashlib.sha256(bundle).hexdigest(), leaves


def inspect(exe, kca, digest, leaf, identity, clock="clock", expect_sni=None):
    key, crt = leaf
    seen = {}
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(8)
        port = listener.getsockname()[1]

        def server():
            try:
                with listener.accept()[0] as raw:
                    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
                    ctx.load_cert_chain(crt, key)
                    ctx.set_servername_callback(lambda _s, name, _c: seen.__setitem__("sni", name))
                    with ctx.wrap_socket(raw, server_side=True) as conn:
                        conn.settimeout(3)
                        seen["data"] = conn.recv(16)     # handshake only: nothing must come
            except (OSError, ssl.SSLError):
                pass
        t = threading.Thread(target=server)
        t.start()
        p = subprocess.run([str(exe), str(kca), digest, "127.0.0.1", str(port), identity, clock],
                           capture_output=True, text=True, timeout=20)
        t.join(10)
    assert p.returncode == 0, p.stderr
    out = dict(line.split("=", 1) for line in p.stdout.splitlines() if "=" in line)
    assert out["RESULT"] == "0", p.stdout
    assert out["READ"] != "0" and out["WRITE"] != "0" and int(out["READ"]) < 0 and int(out["WRITE"]) < 0, out
    assert not seen.get("data"), seen                # no application data was sent
    assert seen.get("sni") == expect_sni, (seen, expect_sni)
    return out


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    archive = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="ipinfo-cert-") as d:
        out = Path(d)
        exe = build(archive, out)
        kca, digest, leaves = make_pki(out)
        time.sleep(2)      # the clock's uncertainty window must not predate the fresh certificates

        r = inspect(exe, kca, digest, leaves["good"], "tls.test", expect_sni="tls.test")
        assert r["FLAGS"] == "0" and r["WHY"] == "" and r["VERSION"] == "TLSv1.3", r
        assert r["COUNT"] == "2" and r["SAN"] == "tls.test, IP 127.0.0.1", r
        leaf, root = r["CERT0"].split("|"), r["CERT1"].split("|")
        assert leaf[0] == "CN=tls.test" and leaf[1] == "CN=KOs Lab Root" and leaf[4] == "EC P-256", leaf
        assert root[0] == "CN=KOs Lab Root" and root[6:] == ["1", "1"], root    # self-signed, the bundled root
        assert 8 <= int(r["DAYS"]) <= 10, r
        print("valid certificate: PASS", flush=True)

        r = inspect(exe, kca, digest, leaves["good"], "wrong.test", expect_sni="wrong.test")
        assert int(r["FLAGS"]) & FLAGS_CN and "the name is not among its names" in r["WHY"], r
        print("wrong name: PASS", flush=True)

        r = inspect(exe, kca, digest, leaves["expired"], "tls.test", expect_sni="tls.test")
        assert int(r["FLAGS"]) & FLAGS_EXPIRED and "expired" in r["WHY"] and int(r["DAYS"]) < 0, r
        assert r["CERT0"].split("|")[3] == "2020-02-01 00:00:00 UTC", r
        print("expired: PASS", flush=True)

        r = inspect(exe, kca, digest, leaves["self"], "tls.test", expect_sni="tls.test")
        assert int(r["FLAGS"]) & FLAGS_NOT_TRUSTED and "not issued by a trusted root" in r["WHY"], r
        assert r["COUNT"] == "1" and r["CERT0"].split("|")[6:] == ["1", "0"], r
        print("self-signed: PASS", flush=True)

        # An address: no SNI, its IP SAN is checked
        r = inspect(exe, kca, digest, leaves["good"], "127.0.0.1", expect_sni=None)
        assert r["FLAGS"] == "0", r
        print("address without SNI: PASS", flush=True)

        # No clock: the certificate is still shown, the dates are not checked
        # by KOs (this host build of Mbed TLS checks them itself: HAVE_TIME)
        r = inspect(exe, kca, digest, leaves["good"], "tls.test", "no-clock", expect_sni="tls.test")
        assert r["NO_TIME"] == "1" and r["FLAGS"] == "0" and r["COUNT"] == "2", r
        print("no clock: PASS", flush=True)

        if len(sys.argv) == 3 and sys.argv[2] == "--internet":
            pem = ROOT / "kernel/vendor/cacert/cacert-2026-12-03.pem"
            real = out / "mozilla.kca"
            run(sys.executable, "-B", ROOT / "tools/web_ca_bundle.py", pem, real)
            ip = socket.gethostbyname("www.example.org")
            p = subprocess.run([str(exe), str(real), hashlib.sha256(real.read_bytes()).hexdigest(), ip, "443",
                                "www.example.org", "clock"], capture_output=True, text=True, timeout=20)
            print(p.stdout, flush=True)
            assert "RESULT=0" in p.stdout and "FLAGS=0" in p.stdout, p.stdout + p.stderr
            print("www.example.org: PASS", flush=True)
    print("ipinfo certificate inspection host test: PASS", flush=True)


if __name__ == "__main__":
    main()
