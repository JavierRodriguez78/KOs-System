#!/usr/bin/env python3
"""Convert Mozilla's NSS root store (certdata.txt) to a KCA2 bundle.

KCA2 keeps, for every root that Mozilla trusts to issue TLS server
certificates, the restrictions Mozilla places on it and that a plain PEM
export (such as curl's cacert.pem) drops:

- "server distrust after": certificates issued (notBefore) after this date
  under the root are no longer trusted, from CKA_NSS_SERVER_DISTRUST_AFTER;
- name constraints imposed by NSS itself (lib/certdb/genname.c), for roots
  whose own certificate carries none.

The input is checked against a pinned revision and SHA-256; nothing is
downloaded. Format (all integers little-endian):

    "KCA2" | u32 count | count x ( u32 der_len | DER | u32 policy_len | policy )

policy is a list of entries ( u8 tag | u8 len | value ):
    1  server distrust after, 13 bytes of UTCTime "YYMMDDHHMMSSZ"
    2  permitted DNS subtree, the ASCII name (e.g. ".tr")
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import tempfile

# The pinned source: NSS's root store at one Mercurial revision.
REVISION = "019b24a872d10bb0cb7b0a7fd38b1b76b31390fc"
NSS_BUILTINS_VERSION = "2.96"
SOURCE_URL = f"https://hg-edge.mozilla.org/projects/nss/raw-file/{REVISION}/lib/ckfw/builtins/certdata.txt"
SOURCE_SHA256 = "7feb7e5999cbe4a2d528ecfcc851f4e21f39ed86ea3f93bc1b0c149093944b3a"
COUNT = 112
BUNDLE_SHA256 = "b559e073abad68f9e77915d0d93a3c042baab1079e2bb5a53862bab64b64f7e9"
MAX_BUNDLE = 256 * 1024
MAX_ROOT = 16384
MAX_POLICY = 256

TAG_DISTRUST_AFTER = 1
TAG_PERMITTED_DNS = 2

# NSS's builtInNameConstraints, lib/certdb/genname.c at REVISION: the exact
# subject DN of the constrained root and its permitted DNS subtrees. ANSSI's
# IGC/A is no longer in the root store; it stays here so that its return
# would not go unconstrained.
IMPOSED_NAME_CONSTRAINTS = [
    (b"\x30\x81\x85"
     b"\x31\x0B\x30\x09\x06\x03\x55\x04\x06\x13\x02" b"FR"
     b"\x31\x0F\x30\x0D\x06\x03\x55\x04\x08\x13\x06" b"France"
     b"\x31\x0E\x30\x0C\x06\x03\x55\x04\x07\x13\x05" b"Paris"
     b"\x31\x10\x30\x0E\x06\x03\x55\x04\x0A\x13\x07" b"PM/SGDN"
     b"\x31\x0E\x30\x0C\x06\x03\x55\x04\x0B\x13\x05" b"DCSSI"
     b"\x31\x0E\x30\x0C\x06\x03\x55\x04\x03\x13\x05" b"IGC/A"
     b"\x31\x23\x30\x21\x06\x09\x2A\x86\x48\x86\xF7\x0D\x01\x09\x01"
     b"\x16\x14" b"igca@sgdn.pm.gouv.fr",
     [".fr", ".gp", ".gf", ".mq", ".re", ".yt", ".pm", ".bl", ".mf", ".wf", ".pf", ".nc", ".tf"]),
    (b"\x30\x81\xd2"
     b"\x31\x0b\x30\x09\x06\x03\x55\x04\x06\x13\x02" b"TR"
     b"\x31\x18\x30\x16\x06\x03\x55\x04\x07\x13\x0f" b"Gebze - Kocaeli"
     b"\x31\x42\x30\x40\x06\x03\x55\x04\x0a\x13\x39"
     b"Turkiye Bilimsel ve Teknolojik Arastirma Kurumu - TUBITAK"
     b"\x31\x2d\x30\x2b\x06\x03\x55\x04\x0b\x13\x24" b"Kamu Sertifikasyon Merkezi - Kamu SM"
     b"\x31\x36\x30\x34\x06\x03\x55\x04\x03\x13\x2d"
     b"TUBITAK Kamu SM SSL Kok Sertifikasi - Surum 1",
     [".tr"]),
]


def parse_certdata(text):
    """certdata.txt as a list of objects: attribute -> (type, value)."""
    objects, current, octal, key = [], {}, None, None
    for number, line in enumerate(text.splitlines(), 1):
        if octal is not None:
            if line == "END":
                current[key] = ("MULTILINE_OCTAL", bytes(octal))
                octal = None
                continue
            if not re.fullmatch(r"(\\[0-7]{3})+", line):
                raise ValueError(f"line {number}: malformed octal data")
            octal += bytes(int(x, 8) for x in line.split("\\")[1:])
            continue
        if line.startswith("#") or line == "BEGINDATA":
            continue
        if not line.strip():
            if current:
                objects.append(current)
                current = {}
            continue
        parts = line.split(" ", 2)
        if parts[0] in current:
            raise ValueError(f"line {number}: repeated attribute {parts[0]}")
        if len(parts) == 2 and parts[1] == "MULTILINE_OCTAL":
            key, octal = parts[0], bytearray()
        elif len(parts) == 3:
            current[parts[0]] = (parts[1], parts[2])
        else:
            raise ValueError(f"line {number}: malformed attribute")
    if octal is not None:
        raise ValueError("unterminated octal data")
    if current:
        objects.append(current)
    return objects


def value(obj, name, kind):
    found = obj.get(name)
    if not found or found[0] != kind:
        raise ValueError(f"missing or unexpected {name}")
    return found[1]


def distrust_after(cert):
    attr = cert.get("CKA_NSS_SERVER_DISTRUST_AFTER")
    if attr is None or attr == ("CK_BBOOL", "CK_FALSE"):
        return None
    if attr[0] != "MULTILINE_OCTAL" or not re.fullmatch(rb"[0-9]{12}Z", attr[1]):
        raise ValueError("unexpected server distrust-after value")
    return attr[1]


def der_element(data, pos, limit, tag):
    """Return (whole DER element, payload start, end), within its parent."""
    start = pos
    if pos + 2 > limit or data[pos] != tag:
        raise ValueError("unexpected DER certificate field")
    pos += 1
    length = data[pos]
    pos += 1
    if length & 0x80:
        n = length & 0x7f
        if not 1 <= n <= 3 or pos + n > limit or data[pos] == 0:
            raise ValueError("invalid DER certificate length")
        length = int.from_bytes(data[pos:pos+n], "big")
        pos += n
        if length < 128:
            raise ValueError("noncanonical DER certificate length")
    end = pos + length
    if end > limit:
        raise ValueError("truncated DER certificate field")
    return data[start:end], pos, end


def certificate_identity(der):
    """Read exact DER issuer, serial and subject from TBSCertificate.

    This is only a bounded structural identity check on the pinned NSS
    data, not a certificate verifier. TLS verification stays in Mbed TLS.
    """
    if not 0 < len(der) <= MAX_ROOT:
        raise ValueError("invalid DER certificate size")
    _, pos, end = der_element(der, 0, len(der), 0x30)
    if end != len(der):
        raise ValueError("trailing DER certificate data")
    _, pos, tbs_end = der_element(der, pos, end, 0x30)
    if pos < tbs_end and der[pos] == 0xa0:
        _, _, pos = der_element(der, pos, tbs_end, 0xa0)
    serial, payload, pos = der_element(der, pos, tbs_end, 0x02)
    if payload == pos:
        raise ValueError("empty DER certificate serial")
    _, _, pos = der_element(der, pos, tbs_end, 0x30)  # signature algorithm
    issuer, _, pos = der_element(der, pos, tbs_end, 0x30)
    _, _, pos = der_element(der, pos, tbs_end, 0x30)  # validity
    subject, _, _ = der_element(der, pos, tbs_end, 0x30)
    return issuer, serial, subject


def server_roots(objects):
    """The certificates Mozilla trusts to issue TLS server certificates."""
    certs = {}
    for obj in objects:
        if obj.get("CKA_CLASS") == ("CK_OBJECT_CLASS", "CKO_CERTIFICATE"):
            k = (value(obj, "CKA_ISSUER", "MULTILINE_OCTAL"), value(obj, "CKA_SERIAL_NUMBER", "MULTILINE_OCTAL"))
            if k in certs:
                raise ValueError("duplicate certificate")
            certs[k] = obj
    roots = []
    for obj in objects:
        if obj.get("CKA_CLASS") != ("CK_OBJECT_CLASS", "CKO_NSS_TRUST"):
            continue
        if obj.get("CKA_TRUST_SERVER_AUTH", ("", ""))[1] != "CKT_NSS_TRUSTED_DELEGATOR":
            continue
        k = (value(obj, "CKA_ISSUER", "MULTILINE_OCTAL"), value(obj, "CKA_SERIAL_NUMBER", "MULTILINE_OCTAL"))
        cert = certs.get(k)
        if cert is None:
            raise ValueError("trust record without its certificate")
        der = value(cert, "CKA_VALUE", "MULTILINE_OCTAL")
        subject = value(cert, "CKA_SUBJECT", "MULTILINE_OCTAL")
        # The source and final bundle have reviewed SHA-256 pins. Match the
        # trust record's actual DER issuer/serial and the certificate subject
        # (which determines imposed name constraints), not a legacy hash.
        if certificate_identity(der) != (k[0], k[1], subject):
            raise ValueError("certificate DER does not match its trust metadata")
        label = value(cert, "CKA_LABEL", "UTF8").strip('"')
        roots.append((label, der, subject, distrust_after(cert)))
    return roots


def policy(subject, distrust):
    out = b""
    if distrust:
        out += bytes([TAG_DISTRUST_AFTER, len(distrust)]) + distrust
    for dn, names in IMPOSED_NAME_CONSTRAINTS:
        if dn == subject:
            for name in names:
                n = name.encode("ascii")
                if not re.fullmatch(rb"\.?[a-z0-9-]+(\.[a-z0-9-]+)*", n) or len(n) > 63:
                    raise ValueError("unexpected imposed name constraint")
                out += bytes([TAG_PERMITTED_DNS, len(n)]) + n
    if len(out) > MAX_POLICY:
        raise ValueError("policy too large")
    return out


def pack(entries):
    """entries: (DER, policy bytes). Bounded the way web_tls.c reads it."""
    if not 0 < len(entries) <= 256:
        raise ValueError("invalid root count")
    if len({der for der, _ in entries}) != len(entries):
        raise ValueError("duplicate root")
    data = b"KCA2" + struct.pack("<I", len(entries))
    for der, rules in entries:
        if not 0 < len(der) <= MAX_ROOT or len(rules) > MAX_POLICY:
            raise ValueError("invalid root size")
        data += struct.pack("<I", len(der)) + der + struct.pack("<I", len(rules)) + rules
    if len(data) > MAX_BUNDLE:
        raise ValueError("bundle too large")
    return data


def convert(certdata, approved=SOURCE_SHA256, count=COUNT):
    """Returns (bundle, report lines)."""
    if hashlib.sha256(certdata).hexdigest() != approved:
        raise ValueError("certdata.txt is not the approved revision")
    roots = server_roots(parse_certdata(certdata.decode("utf-8")))
    if len(roots) != count:
        raise ValueError(f"unexpected root count {len(roots)}")
    report = []
    entries = []
    for label, der, subject, distrust in roots:
        rules = policy(subject, distrust)
        if distrust:
            report.append(f"distrusted for certificates issued after {distrust.decode()}: {label}")
        if any(subject == dn for dn, _ in IMPOSED_NAME_CONSTRAINTS):
            report.append(f"name constrained: {label}")
        entries.append((der, rules))
    return pack(entries), report


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("certdata", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--report", action="store_true", help="list the restricted roots")
    a = p.parse_args()
    data, report = convert(a.certdata.read_bytes())
    digest = hashlib.sha256(data).hexdigest()
    if BUNDLE_SHA256 and digest != BUNDLE_SHA256:
        raise SystemExit(f"converted bundle digest mismatch: {digest}")
    # One complete new file, atomic replacement. Never progressively edit roots.
    with tempfile.NamedTemporaryFile(dir=a.output.parent, delete=False) as f:
        temp = Path(f.name)
        try:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
            f.close()
            os.replace(temp, a.output)
        finally:
            temp.unlink(missing_ok=True)
    if a.report:
        print("\n".join(report))
    print(f"NSS {NSS_BUILTINS_VERSION} ({REVISION[:12]}): {COUNT} roots; {len(data)} bytes; SHA256 {digest}")


if __name__ == "__main__":
    main()
