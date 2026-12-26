#!/usr/bin/env python3
"""Host test of ipinfo's certificate inspection (#445): the TLS adapter's
handshake-only mode (kernel/user/web_tls.c) and the certificate report
(kernel/user/cert_report.c), built natively against the pinned Mbed TLS and
run against local TLS 1.3 servers with laboratory certificates: valid, expired,
wrong name, self-signed, no clock, and an address without SNI. Also Mozilla's
restrictions of a KCA2 bundle (tools/mozilla_roots.py): a root's distrust
date and imposed name constraints, inspected and in a strict handshake. Offline.

usage: ipinfo_cert_host_test.py MBEDTLS_ARCHIVE [--internet]
       --internet also inspects www.example.org:443 (needs the network)
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
import re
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
import mozilla_roots                                          # noqa: E402

FLAGS_EXPIRED, FLAGS_CN, FLAGS_NOT_TRUSTED, FLAGS_FUTURE = 0x01, 0x04, 0x08, 0x200
FLAGS_DISTRUSTED, FLAGS_NAME_CONSTRAINT = 0x01000000, 0x02000000    # web_tls.h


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
    (out / "ca.der.bin").write_bytes(der.read_bytes())
    return kca, hashlib.sha256(bundle).hexdigest(), leaves


def kca2(out, name, root, *rules):
    """A KCA2 laboratory bundle: the lab root with these (tag, value) rules"""
    data = mozilla_roots.pack([(root, b"".join(bytes([tag, len(v)]) + v for tag, v in rules))])
    path = out / f"{name}.kca"
    path.write_bytes(data)
    return path, hashlib.sha256(data).hexdigest()


def serve_once(leaf):
    """A TLS 1.3 server for one connection; returns (port, thread)"""
    key, crt = leaf
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(8)

    def server():
        try:
            with listener, listener.accept()[0] as raw:
                ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                ctx.minimum_version = ssl.TLSVersion.TLSv1_3
                ctx.load_cert_chain(crt, key)
                with ctx.wrap_socket(raw, server_side=True) as conn:
                    conn.settimeout(3)
                    conn.recv(16)
        except (OSError, ssl.SSLError):
            pass
    t = threading.Thread(target=server)
    t.start()
    return listener.getsockname()[1], t


def strict(exe, kca, digest, leaf, identity):
    """The result code of a strict (verified) handshake"""
    port, t = serve_once(leaf)
    p = subprocess.run([str(exe), str(kca), digest, "127.0.0.1", str(port), identity, "strict"],
                       capture_output=True, text=True, timeout=20)
    t.join(10)
    assert p.returncode == 0, p.stderr
    return int(p.stdout.split("RESULT=")[1].split()[0])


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


def check_trust_identity():
    """The NSS issuer/serial join must also match the actual certificate DER."""
    source = (ROOT / "kernel/vendor/mozilla-nss/certdata.txt").read_bytes()
    bundle, _ = mozilla_roots.convert(source)
    assert hashlib.sha256(bundle).hexdigest() == mozilla_roots.BUNDLE_SHA256
    objects = mozilla_roots.parse_certdata(source.decode("utf-8"))
    trusts = [x for x in objects if x.get("CKA_TRUST_SERVER_AUTH", ("", ""))[1] == "CKT_NSS_TRUSTED_DELEGATOR"]
    certs = [x for x in objects if x.get("CKA_CLASS") == ("CK_OBJECT_CLASS", "CKO_CERTIFICATE")]
    trust = trusts[0]
    cert = next(x for x in certs if x["CKA_ISSUER"] == trust["CKA_ISSUER"] and
                x["CKA_SERIAL_NUMBER"] == trust["CKA_SERIAL_NUMBER"])
    other = next(x for x in certs if x["CKA_VALUE"] != cert["CKA_VALUE"])
    assert len(mozilla_roots.server_roots([cert, trust])) == 1

    def reject(action):
        try:
            action()
        except ValueError:
            return
        raise AssertionError("inconsistent NSS trust metadata accepted")

    reject(lambda: mozilla_roots.convert(source + b"\n"))
    reject(lambda: mozilla_roots.server_roots([dict(cert, CKA_VALUE=other["CKA_VALUE"]), trust]))
    reject(lambda: mozilla_roots.server_roots([dict(cert, CKA_SUBJECT=("MULTILINE_OCTAL", b"\x30\0")), trust]))
    bad_issuer = ("MULTILINE_OCTAL", b"\x30\0")
    reject(lambda: mozilla_roots.server_roots([dict(cert, CKA_ISSUER=bad_issuer),
                                              dict(trust, CKA_ISSUER=bad_issuer)]))
    bad_serial = ("MULTILINE_OCTAL", b"\x02\x01\x01")
    reject(lambda: mozilla_roots.server_roots([dict(cert, CKA_SERIAL_NUMBER=bad_serial),
                                              dict(trust, CKA_SERIAL_NUMBER=bad_serial)]))
    reject(lambda: mozilla_roots.server_roots([cert, cert, trust]))
    reject(lambda: mozilla_roots.server_roots([trust]))
    der = cert["CKA_VALUE"][1]
    for damaged in (b"", der[:-1], der + b"x", b"\x30\x80" + der[2:], b"\x30\x81\x01\x00"):
        reject(lambda damaged=damaged: mozilla_roots.certificate_identity(damaged))
    print("NSS trust identity: pinned bundle unchanged; 12 tampered or malformed inputs rejected: PASS", flush=True)


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(__doc__)
    archive = Path(sys.argv[1]).resolve(strict=True)
    check_trust_identity()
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
        assert r["VERDICT"] == "valid" and r["RTC_VERDICT"] == "PROVISIONAL: RTC only (TLS time not verified)", r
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
        assert r["VERDICT"] == "NOT VERIFIED: dates not checked", r
        print("no clock: PASS", flush=True)

        # Mozilla's restrictions (KCA2): the same lab root, with rules
        root = (out / "ca.der.bin").read_bytes()
        good = leaves["good"]
        assert strict(exe, kca, digest, good, "tls.test") == 0
        k, h = kca2(out, "plain", root)
        assert strict(exe, k, h, good, "tls.test") == 0
        r = inspect(exe, k, h, good, "tls.test", expect_sni="tls.test")
        assert r["FLAGS"] == "0" and r["DISTRUST"] == "", r
        print("KCA2 without rules: PASS", flush=True)

        k, h = kca2(out, "distrusted", root, (1, b"250101000000Z"))
        r = inspect(exe, k, h, good, "tls.test", expect_sni="tls.test")
        assert int(r["FLAGS"]) == FLAGS_DISTRUSTED and "Mozilla stopped trusting its root" in r["WHY"], r
        assert r["DISTRUST"] == "2025-01-01 00:00:00 UTC", r
        assert strict(exe, k, h, good, "tls.test") != 0
        k, h = kca2(out, "distrust-later", root, (1, b"491231235959Z"))
        r = inspect(exe, k, h, good, "tls.test", expect_sni="tls.test")
        assert r["FLAGS"] == "0" and r["DISTRUST"] == "2049-12-31 23:59:59 UTC", r
        assert strict(exe, k, h, good, "tls.test") == 0
        print("root distrusted after a date: PASS (leaf issued before it is kept)", flush=True)

        for permitted, ok in ((b".test", True), (b"tls.test", True), (b".example", False),
                              (b"ls.test", False), (b".tls.test", False)):
            k, h = kca2(out, "nc-" + permitted.decode().strip("."), root, (2, permitted))
            r = inspect(exe, k, h, good, "tls.test", expect_sni="tls.test")
            flags = int(r["FLAGS"])
            assert (flags == 0) if ok else (flags == FLAGS_NAME_CONSTRAINT and
                                            "a name its root may not certify" in r["WHY"]), (permitted, r)
            assert (strict(exe, k, h, good, "tls.test") == 0) == ok, permitted
        # Names of other kinds are not constrained by DNS subtrees (RFC 5280)
        k, h = kca2(out, "nc-ip", root, (2, b".test"))
        assert inspect(exe, k, h, good, "127.0.0.1")["FLAGS"] == "0"
        print("imposed name constraints: PASS (.test, exact, other suffix, label boundary)", flush=True)

        for name, rules in (("bad-tag", [(9, b"x")]), ("bad-date", [(1, b"2501010000Z")]),
                            ("bad-name", [(2, b"Upper.test")]), ("two-dates", [(1, b"250101000000Z")] * 2)):
            k, h = kca2(out, name, root, *rules)
            assert strict(exe, k, h, good, "tls.test") != 0, name
        print("malformed KCA2 rules rejected: PASS", flush=True)

        # The vendored root store converts to the pinned KCA2
        real = out / "mozilla.kca"
        run(sys.executable, "-B", ROOT / "tools/mozilla_roots.py",
            ROOT / "kernel/vendor/mozilla-nss/certdata.txt", real, stdout=subprocess.DEVNULL)
        assert hashlib.sha256(real.read_bytes()).hexdigest() == mozilla_roots.BUNDLE_SHA256
        pinned = (ROOT / "kernel/user/web_roots.h").read_text()
        digits = "".join(re.findall(r"0x([0-9a-f]{2})", pinned))
        assert digits == mozilla_roots.BUNDLE_SHA256, "web_roots.h differs from mozilla_roots.py"
        print("Mozilla root store (KCA2): PASS", flush=True)

        if len(sys.argv) == 3 and sys.argv[2] == "--internet":
            ip = socket.gethostbyname("www.example.org")
            p = subprocess.run([str(exe), str(real), hashlib.sha256(real.read_bytes()).hexdigest(), ip, "443",
                                "www.example.org", "clock"], capture_output=True, text=True, timeout=20)
            print(p.stdout, flush=True)
            assert "RESULT=0" in p.stdout and "FLAGS=0" in p.stdout, p.stdout + p.stderr
            print("www.example.org: PASS", flush=True)
    print("ipinfo certificate inspection host test: PASS", flush=True)


if __name__ == "__main__":
    main()
