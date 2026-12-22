#!/usr/bin/env python3
"""Offline certificate/SAN/root policy tests, with ephemeral lab PKI."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import time

from web_tls_host_test import SHA256, VERSION, build, make_ca, run, scenario
from web_ca_bundle import pack, convert

def leaf(out, key, ca, name, san, eku="serverAuth", dates=None):
    out.mkdir()
    sk, csr, crt = out/"leaf.key", out/"leaf.csr", out/"leaf.pem"
    ext = out/"leaf.ext"
    ext.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                   f"extendedKeyUsage={eku}\n" + (f"subjectAltName={san}\n" if san else ""))
    run("openssl","req","-new","-newkey","ec","-pkeyopt","ec_paramgen_curve:prime256v1",
        "-nodes","-subj",f"/CN={name}","-keyout",sk,"-out",csr,
        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    if dates:
        index=out/"index"; index.touch(); serial=out/"serial"; serial.write_text("01\n")
        conf=out/"ca.cnf"
        conf.write_text(f"[ca]\ndefault_ca=issuer\n[issuer]\ncertificate={ca}\nprivate_key={key}\n"
                        f"database={index}\nnew_certs_dir={out}\nserial={serial}\n"
                        "default_md=sha256\npolicy=policy\n[policy]\ncommonName=supplied\n")
        run("openssl","ca","-batch","-config",conf,"-in",csr,"-out",crt,"-notext",
            "-startdate",dates[0],"-enddate",dates[1],"-extfile",ext,
            stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    else:
        run("openssl","x509","-req","-in",csr,"-CA",ca,"-CAkey",key,"-CAcreateserial",
            "-days","1","-sha256","-extfile",ext,"-out",crt,
            stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    return sk,crt

def intermediate(out, root_key, root_cert):
    key,csr,crt=out/"inter.key",out/"inter.csr",out/"inter.pem"
    ext=out/"inter.ext"
    ext.write_text("basicConstraints=critical,CA:TRUE,pathlen:0\nkeyUsage=critical,keyCertSign,cRLSign\n")
    run("openssl","req","-new","-newkey","ec","-pkeyopt","ec_paramgen_curve:prime256v1","-nodes",
        "-subj","/CN=Intermediate","-keyout",key,"-out",csr,
        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    run("openssl","x509","-req","-in",csr,"-CA",root_cert,"-CAkey",root_key,"-CAcreateserial",
        "-days","2","-sha256","-extfile",ext,"-out",crt,
        stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    return key,crt

def tests(exe,out,pem):
    root_key,root_cert,root=make_ca(out,"Root")
    _,_,foreign=make_ca(out,"Other")
    ik,ic=intermediate(out,root_key,root_cert)
    controls={
        "cn-only":leaf(out/"cn",root_key,root_cert,"tls.test",None),
        "ip":leaf(out/"ip",root_key,root_cert,"ignored.test","IP:127.0.0.1"),
        "dns-as-ip":leaf(out/"dnsip",root_key,root_cert,"127.0.0.1","DNS:127.0.0.1"),
        "wildcard":leaf(out/"wild",root_key,root_cert,"ignored.test","DNS:*.example.test"),
        "wrong-eku":leaf(out/"eku",root_key,root_cert,"tls.test","DNS:tls.test","clientAuth"),
        "expired":leaf(out/"expired",root_key,root_cert,"tls.test","DNS:tls.test",
                       dates=("20200101000000Z","20200102000000Z")),
        "future":leaf(out/"future",root_key,root_cert,"tls.test","DNS:tls.test",
                      dates=("20980101000000Z","20980102000000Z")),
        "chain":leaf(out/"chain",ik,ic,"tls.test","DNS:tls.test"),
    }
    sk,crt=controls["chain"]
    chain=out/"chain.pem";chain.write_bytes(crt.read_bytes()+ic.read_bytes())
    bundle=out/"lab.kca";bundle.write_bytes(pack([foreign.read_bytes(),root.read_bytes()]))
    digest=hashlib.sha256(bundle.read_bytes()).hexdigest()
    time.sleep(2)
    scenario(exe,root,sk,chain,"tls.test","good",True)
    scenario(exe,foreign,sk,chain,"tls.test","wrong-ca",False)
    scenario(exe,root,sk,chain,"wrong.test","wrong-name",False)
    scenario(exe,root,sk,crt,"tls.test","incomplete",False)
    for mode in ("cn-only","wrong-eku","expired","future"):
        scenario(exe,root,*controls[mode],"tls.test",mode,False)
    scenario(exe,root,*controls["ip"],"127.0.0.1","good",True)
    scenario(exe,root,*controls["ip"],"127.0.0.2","bad-ip",False)
    scenario(exe,root,*controls["dns-as-ip"],"127.0.0.1","dns-as-ip",False)
    scenario(exe,root,*controls["wildcard"],"one.example.test","good",True)
    scenario(exe,root,*controls["wildcard"],"two.one.example.test","wildcard-deep",False)
    scenario(exe,bundle,sk,chain,"tls.test","good",True,digest=digest)
    scenario(exe,bundle,sk,chain,"tls.test","bad-digest",False,digest="00"*32)
    damaged=out/"bad.kca";damaged.write_bytes(bundle.read_bytes()+b"x")
    scenario(exe,damaged,sk,chain,"tls.test","bad-digest",False,digest=digest)
    # Structurally invalid data must be refused even with a matching test digest.
    def check_bundle(path, expected):
        p=subprocess.run([exe,path,"0","tls.test","bundle-only",
            hashlib.sha256(path.read_bytes()).hexdigest()],capture_output=True,text=True,timeout=10)
        assert (p.returncode==0)==expected,(path,p.stdout,p.stderr)
        assert "BUNDLE LOAD RESULT " in p.stdout
    check_bundle(bundle,True)
    check_bundle(damaged,False)
    bad_root=out/"leaf.kca"
    der=out/"leaf.der"
    run("openssl","x509","-in",crt,"-outform","DER","-out",der)
    bad_root.write_bytes(pack([der.read_bytes()]))
    check_bundle(bad_root,False)
    print("Atomic structure and non-CA rejection: PASS",flush=True)
    # Official candidate must parse, but cannot trust the independent laboratory CA.
    public=out/"public.kca";public.write_bytes(convert(pem.read_bytes()))
    check_bundle(public,True)
    print("Official candidate roots parsed: PASS",flush=True)
    scenario(exe,public,sk,chain,"tls.test","wrong-ca",False,
             digest=hashlib.sha256(public.read_bytes()).hexdigest())
    try: convert(pem.read_bytes()+b"x")
    except ValueError: pass
    else: raise AssertionError("altered snapshot accepted")
    print("CA snapshot tampering: PASS",flush=True)

def main():
    if len(sys.argv)!=3: raise SystemExit("usage: web_ca_test.py ARCHIVE MOZILLA_PEM")
    archive,pem=[Path(s).resolve(strict=True) for s in sys.argv[1:]]
    if hashlib.sha256(archive.read_bytes()).hexdigest()!=SHA256:
        raise SystemExit("TLS archive SHA256 mismatch")
    with tempfile.TemporaryDirectory(prefix="kos-ca-test-") as d:
        out=Path(d)
        with tarfile.open(archive) as tf: tf.extractall(out,filter="data")
        exe=build(out/f"mbedtls-{VERSION}",out)
        tests(exe,out,pem)

if __name__=="__main__": main()
