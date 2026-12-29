#!/usr/bin/env python3
"""Offline TLS 1.3 client transport proof; temporary lab CAs never shipped."""
import os
from pathlib import Path
import socket
import ssl
import subprocess
from ci_compile import host_compile
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
VERSION = "4.1.2"
SHA256 = "392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126"

def run(*args, **kw):
    return subprocess.run(args, check=True, **kw)

def build(src, out):
    build_dir = out / "build"
    run("cmake", "-S", src, "-B", build_dir, "-DENABLE_PROGRAMS=OFF",
        "-DENABLE_TESTING=OFF", "-DCMAKE_BUILD_TYPE=Release")
    run("cmake", "--build", build_dir, "--parallel", "4")
    user = ROOT / "kernel/user"
    exe = out / "client"
    host_compile(os.environ.get("CC", "gcc"), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
        "-I", user, "-I", src/"include", "-I", src/"tf-psa-crypto/include",
        "-I", src/"tf-psa-crypto/drivers/builtin/include",
        "-I", build_dir/"tf-psa-crypto/include",
        user/"web_tls.c", ROOT/"tools/tests/web_tls_host_client.c",
        *(build_dir/"library"/f"lib{name}.a" for name in ("mbedtls","mbedx509","tfpsacrypto")),
        "-o", exe)
    return exe

def make_ca(out, name):
    key, cert = out/(name+".key"), out/(name+".pem")
    run("openssl","req","-new","-x509","-newkey","ec","-pkeyopt","ec_paramgen_curve:prime256v1",
        "-nodes","-days","2","-subj",f"/CN={name}", "-addext","basicConstraints=critical,CA:TRUE",
        "-addext","keyUsage=critical,keyCertSign,cRLSign","-keyout",key,"-out",cert,
        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    der=out/(name+".der")
    run("openssl","x509","-in",cert,"-outform","DER","-out",der)
    return key,cert,der

def make_server(out,key,ca):
    sk,csr,crt=out/"server.key",out/"server.csr",out/"server.pem"
    ext=out/"server.ext"
    ext.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:tls.test\n")
    run("openssl","req","-new","-newkey","ec","-pkeyopt","ec_paramgen_curve:prime256v1",
        "-nodes","-subj","/CN=tls.test","-keyout",sk,"-out",csr,
        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    run("openssl","x509","-req","-in",csr,"-CA",ca,"-CAkey",key,"-CAcreateserial",
        "-days","1","-sha256","-extfile",ext,"-out",crt,
        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    return sk,crt

def scenario(exe, ca, key, crt, name, mode, success, version=ssl.TLSVersion.TLSv1_3, digest=None):
    errors=[]
    with socket.socket() as listener:
        listener.bind(("127.0.0.1",0));listener.listen(1);listener.settimeout(8)
        port=listener.getsockname()[1]
        def server():
            try:
                with listener.accept()[0] as raw:
                    raw.settimeout(6)
                    if mode=="timeout":
                        time.sleep(0.7);return
                    ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
                    ctx.minimum_version=ctx.maximum_version=version
                    ctx.load_cert_chain(crt,key)
                    def sni(_sock, value, _ctx):
                        if success and value != (None if name.replace(".","").isdigit() else name):
                            raise ValueError("SNI missing")
                    ctx.set_servername_callback(sni)
                    with ctx.wrap_socket(raw,server_side=True) as conn:
                        data=b""
                        while len(data)<4:
                            part=conn.recv(4-len(data))
                            if not part:break
                            data+=part
                        if data==b"ping":
                            conn.sendall(b"pong")
                            if success:
                                conn.unwrap().close()
                            elif mode=="truncated":
                                os.close(conn.detach())
                        elif success:
                            errors.append("missing exact request")
            except (OSError,ValueError) as err:
                if success:errors.append(str(err))
        t=threading.Thread(target=server)
        t.start()
        args=[exe,ca,str(port),name,mode]+([digest] if digest is not None else [])
        p=subprocess.run(args,capture_output=True,text=True,timeout=10)
        t.join(9)
        assert not t.is_alive(),mode
        assert not errors,(errors,p.stdout,p.stderr)
        assert (p.returncode==0)==success,(mode,p.returncode,p.stdout,p.stderr)
        assert ("TLS13 VERIFIED ECHO PASS" in p.stdout)==success,(mode,p.stdout)
        expected={"wrong-ca":{-0x2700},"wrong-name":{-0x2700},"no-clock":{-0x2700},
                  "overlap":{-0x2700},"timeout":{-0x6800},"cancel":{-0x6c00},
                  "wrong-eku":{-0x2700,-0x7a00},"tls12":{-0x7780,-0x6e80},"truncated":{-0x7280,-0x6c00},
                  **{n:{-0x2700} for n in ("cn-only","bad-ip","dns-as-ip","expired","future","incomplete","bad-digest","wildcard-deep")}}
        if mode in expected:
            code=int(p.stdout.strip().split("TLS RESULT ")[-1])
            assert code in expected[mode],(mode,code,p.stdout,p.stderr)
        print(f"{mode}/{name}/{version.name}: PASS",flush=True)

def main():
    if len(sys.argv)!=2:
        raise SystemExit("usage: web_tls_host_test.py <verified Mbed TLS 4.1.2 archive>")
    import hashlib, tarfile
    archive=Path(sys.argv[1]).resolve(strict=True)
    if hashlib.sha256(archive.read_bytes()).hexdigest()!=SHA256:
        raise SystemExit("Mbed TLS archive SHA256 mismatch")
    with tempfile.TemporaryDirectory(prefix="kos-tls-host-") as d:
        out=Path(d)
        # Exercise the actual i386 UTC adapter with scripted syscall responses.
        # Freestanding link, no libc/multilib runtime or real KOs syscalls.
        utc=out/"utc-retry"
        host_compile(os.environ.get("CC","gcc"),"-m32","-std=c11","-Wall","-Wextra","-Werror",
            "-ffreestanding","-fno-pie","-fno-stack-protector","-nostdlib","-static","-no-pie",
            "-D__kcc__","-I",ROOT/"kernel/include","-I",ROOT/"kernel/user",
            "-include",ROOT/"tools/tests/web_utc_retry_syscall.h",
            ROOT/"kernel/user/web_utc.c",ROOT/"tools/tests/web_utc_retry_test.c","-o",utc)
        run(utc)
        print("Trusted UTC: transient sample retry, permanent denial and bounded waits PASS",flush=True)
        # Exact upstream archive verified before extracting. No external network.
        with tarfile.open(archive) as tf:
            tf.extractall(out,filter="data")
        exe=build(out/f"mbedtls-{VERSION}",out)
        key,cert,der=make_ca(out,"lab-ca")
        _,_,wrong=make_ca(out,"other-ca")
        sk,crt=make_server(out,key,cert)
        # The two-second uncertainty interval must not predate a freshly issued certificate.
        time.sleep(2)
        scenario(exe,der,sk,crt,"tls.test","good",True)
        scenario(exe,wrong,sk,crt,"tls.test","wrong-ca",False)
        scenario(exe,der,sk,crt,"wrong.test","wrong-name",False)
        scenario(exe,der,sk,crt,"tls.test","no-clock",False)
        scenario(exe,der,sk,crt,"tls.test","overlap",False)
        scenario(exe,der,sk,crt,"tls.test","timeout",False)
        scenario(exe,der,sk,crt,"tls.test","cancel",False)
        scenario(exe,der,sk,crt,"tls.test","tls12",False,ssl.TLSVersion.TLSv1_2)
        scenario(exe,der,sk,crt,"tls.test","truncated",False)

if __name__=="__main__":
    main()
