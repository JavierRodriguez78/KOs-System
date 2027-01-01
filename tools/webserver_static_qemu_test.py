#!/usr/bin/env python3
"""The web server publishes a read-only content root (#617), in QEMU.

Boots the normal image (entropy authorized, as TCP needs) with a site in
/home/users/0/www and the disk kept writable (no QEMU snapshot), on an
isolated e1000 link: user networking with restrict=on and one host forward
to the guest's port 8080. As root in the text console it runs
`webserver serve lan 8080`, then a host client sends raw HTTP requests:

  - /, /styles.css, /sub/, /sub/page.htm, a 20 KiB page, a long name and an
    8.3 name in upper case: 200, the right type, the exact bytes;
  - HEAD: the same head, no body; two clients at the same time;
  - missing files 404; .txt, .php, .cssx behind an 8.3 alias, a hidden
    (attribute) page, a dot file and a folder: refused;
  - ../, %2e%2e, %2f, backslash (raw and %5c), %00, double encoding,
    //, the 8.3 alias of a long name, another letter case: refused, and
    nothing outside the root is ever sent;
  - POST 405 with Allow, no Host 400;
then, after Ctrl+C:
  - roots that may not be published are refused: another user's home, the
    home itself, /etc, /; a standard user cannot publish root's site;
  - nothing listens any more.
After the guest powers off, every file of the site and its directory
listing are byte for byte as before: the server wrote nothing.

Usage: webserver_static_qemu_test.py ISO SEED   (KOS_QEMU_CPUS: 1 and 4 by default)
"""
from pathlib import Path
import os
import socket
import subprocess
import sys
import tempfile
import threading
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
from shell_scrollback_test import run
from context_menu_test import wait
from account_test_helpers import create_account, switch_account
from webserver_listen_qemu_test import free_port, nothing_answers

SITE_DIR = "::/home/users/0/www"
OTHER = b"<!doctype html><title>private</title>never published\n"


def page(title, size):
    head = f"<!doctype html>\n<html><head><title>{title}</title>" \
           f"<link rel=stylesheet href=/styles.css></head><body>\n".encode()
    line = f"<p>{title}: KOs static content, read only.</p>\n".encode()
    body = head
    while len(body) < size:
        body += line
    return body + b"</body></html>\n"


SITE = {
    "index.html": page("home", 6000),          # more than one read chunk
    "styles.css": b"body { font-family: sans-serif; color: #222; }\nh1 { color: #036; }\n",
    "sub/index.html": page("sub", 300),
    "sub/page.htm": page("htm page", 500),
    "Big.html": page("big", 20000),
    "longfilename.html": page("long name", 200),
    "notes.txt": b"plain notes, not a served type\n",
    "secret.php": b"<?php echo 'source must never leave'; ?>\n",
    "data.cssx": b"not css: hidden behind an 8.3 alias\n",
    "hid.html": b"<p>hidden by attribute</p>\n",
    ".hidden.html": b"<p>dot file</p>\n",
}


def http(port, raw, timeout=20):
    """One request with exact bytes; returns (status, headers, body, closed)."""
    with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
        s.sendall(raw)
        s.settimeout(timeout)
        data = b""
        closed = False
        try:
            while True:
                chunk = s.recv(65536)
                if not chunk:
                    closed = True
                    break
                data += chunk
        except (socket.timeout, ConnectionResetError):
            pass
    head, _, body = data.partition(b"\r\n\r\n")
    lines = head.decode("latin-1").split("\r\n")
    status = int(lines[0].split()[1]) if lines and lines[0].startswith("HTTP/1.1 ") else 0
    headers = {}
    for line in lines[1:]:
        k, _, v = line.partition(":")
        headers[k.strip().lower()] = v.strip()
    return status, headers, body, closed


def get(port, path, method="GET"):
    return http(port, f"{method} {path} HTTP/1.1\r\nHost: kos.test\r\n\r\n".encode("latin-1"))


class Scenario:
    persist_scratch = True

    def __init__(self):
        self.host_port = free_port()
        self.results = []

    def snapshot(self):
        """Every site file's bytes and the recursive listing of the site."""
        listing = subprocess.run(["mdir", "-/", "-a", "-i", str(self.disk), SITE_DIR],
                                 check=True, capture_output=True).stdout
        # the volume's free space moves with other writes (logs, accounts)
        listing = b"\n".join(l for l in listing.splitlines() if not l.rstrip().endswith(b"bytes free"))
        files = {}
        for name in SITE:
            out = self.temp / "snap.bin"
            subprocess.run(["mcopy", "-o", "-i", str(self.disk), f"{SITE_DIR}/{name}", str(out)],
                           check=True, capture_output=True)
            files[name] = out.read_bytes()
        return listing, files

    def prepare(self, disk, temp):
        self.disk, self.temp = disk, temp
        self.vga = temp / "static-vga.bin"
        config = temp / "network.cfg"
        config.write_text("ifname=eth0\nmode=static\nip=10.0.2.15\nmask=255.255.255.0\n"
                          "gateway=10.0.2.2\ndns=10.0.2.3\n", encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        for d in ("::/home/users", "::/home/users/0", SITE_DIR, SITE_DIR + "/sub",
                  "::/home/users/1000", "::/home/users/1000/www"):
            subprocess.run(["mmd", "-D", "s", "-i", str(disk), d], capture_output=True)
        for name, data in SITE.items():
            f = temp / "site.bin"
            f.write_bytes(data)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(f), f"{SITE_DIR}/{name}"], check=True)
        subprocess.run(["mattrib", "-i", str(disk), "+h", f"{SITE_DIR}/hid.html"], check=True)
        f = temp / "other.bin"
        f.write_bytes(OTHER)
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(f), "::/home/users/1000/www/index.html"], check=True)
        listing = subprocess.run(["mdir", "-i", str(disk), SITE_DIR], check=True, capture_output=True).stdout.decode()
        # the alias cases this test relies on
        assert "DATA~1" in listing and "LONGFI~1" in listing and "INDEX~1" in listing, listing
        self.before = self.snapshot()

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on",
                "-netdev", f"user,id=lab,restrict=on,hostfwd=tcp:127.0.0.1:{self.host_port}-:8080",
                "-device", "e1000,netdev=lab"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i + 80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line):
            type_text(line)
            key("ret")

        def prompt_ready():
            rows = [r for r in screen().splitlines() if r.strip()]
            return bool(rows) and rows[-1].rstrip().endswith(("#", "$"))

        def expect(check, description, budget=30):
            try:
                wait(check, description, budget)
            except RuntimeError:
                print("VGA:\n" + screen(), flush=True)
                raise

        def fresh():
            command("clear")
            expect(lambda: len([r for r in screen().splitlines() if r.strip()]) == 1 and prompt_ready(),
                   "cleared prompt", 20)

        def run_and_expect(line, marker, budget=40):
            fresh()
            command(line)
            expect(lambda: marker in screen(), marker, budget)
            expect(prompt_ready, "prompt after " + line)

        try:
            self.requests(screen, command, prompt_ready, expect, fresh, run_and_expect, key)
        except AssertionError:
            print("VGA:\n" + screen(), flush=True)
            raise

    def requests(self, screen, command, prompt_ready, expect, fresh, run_and_expect, key):
        port = self.host_port
        fresh()
        command("webserver serve lan 8080")
        expect(lambda: "serving /home/users/0/www on http://10.0.2.15:8080/ (lan)" in screen(), "serving")
        assert "reachable from the local network" in screen()

        # the site, byte for byte
        served = {"/": "index.html", "/styles.css": "styles.css", "/sub/": "sub/index.html",
                  "/sub/index.html": "sub/index.html", "/sub/page.htm": "sub/page.htm",
                  "/Big.html": "Big.html", "/longfilename.html": "longfilename.html",
                  "/STYLES.CSS": "styles.css"}      # an 8.3-only name: its one name, any case
        for path, name in served.items():
            status, headers, body, closed = get(port, path)
            assert status == 200, (path, status, body[:200])
            want = "text/css; charset=utf-8" if name.endswith(".css") else "text/html; charset=utf-8"
            assert headers.get("content-type") == want, (path, headers)
            assert headers.get("content-length") == str(len(SITE[name])), (path, headers)
            assert headers.get("x-content-type-options") == "nosniff" and headers.get("connection") == "close"
            assert body == SITE[name], (path, len(body), len(SITE[name]))
            assert closed, path
        status, headers, body, _ = get(port, "/styles.css", "HEAD")
        assert status == 200 and body == b"" and headers["content-length"] == str(len(SITE["styles.css"]))
        # two clients at the same time: the second waits in the backlog
        out = [None, None]
        threads = [threading.Thread(target=lambda i=i, p=p: out.__setitem__(i, get(port, p)))
                   for i, p in enumerate(("/Big.html", "/index.html"))]
        for t in threads: t.start()
        for t in threads: t.join(40)
        assert out[0] and out[0][2] == SITE["Big.html"] and out[1] and out[1][2] == SITE["index.html"]
        self.results.append("site bytes, types, HEAD, two clients")

        # refused: missing, other types, aliases, hidden, traversal, encodings
        cases = [
            ("/missing.html", 404), ("/sub/missing.htm", 404), ("/nosuchdir/", 404),
            ("/index.htm", 404),                 # no alias of index.html (INDEX~1.HTM)
            ("/INDEX.HTML", 404), ("/Index.html", 404), ("/big.html", 404),   # other letter case
            ("/data.css", 404),                  # data.cssx is never css
            ("/DATA~1.CSS", 403), ("/INDEX~1.HTM", 403), ("/LONGFI~1.HTM", 403),
            ("/notes.txt", 403), ("/secret.php", 403), ("/data.cssx", 403),
            ("/hid.html", 403), ("/.hidden.html", 403), ("/sub", 403),
            ("/../etc/network.cfg", 403), ("/sub/../index.html", 403), ("/../1000/www/index.html", 403),
            ("/%2e%2e/%2e%2e/1000/www/index.html", 403), ("/%2E%2E/etc/x.html", 403),
            ("/%252e%252e/index.html", 403), ("/sub%2f..%2findex.html", 400), ("/%2fetc%2fx.html", 400),
            ("/a%5cb.html", 403), ("/..%5c..%5cindex.html", 403), ("/%00.html", 400), ("/index.html%00", 400),
            ("//etc/x.html", 403), ("/C:/x.html", 403), ("/index.html.", 403), ("/index.html%20", 403),
        ]
        for path, want in cases:
            status, headers, body, closed = get(port, path)
            assert status == want, (path, status, body[:120])
            assert closed and body.startswith(f"{want} ".encode()) and len(body) < 64, (path, body[:120])
            for secret in (b"<?php", b"never published", b"plain notes", b"not css", b"hidden by", b"dot file"):
                assert secret not in body
        status, headers, body, _ = http(port, b"GET /a\\b.html HTTP/1.1\r\nHost: k\r\n\r\n")
        assert status == 400, status
        status, headers, _, _ = http(port, b"POST / HTTP/1.1\r\nHost: k\r\nContent-Length: 3\r\n\r\nabc")
        assert status == 405 and headers.get("allow") == "GET, HEAD", (status, headers)
        status, _, _, _ = http(port, b"GET / HTTP/1.1\r\n\r\n")
        assert status == 400
        self.results.append(f"{len(cases) + 3} refused requests, nothing outside the root")

        key("ctrl", "c")
        expect(prompt_ready, "prompt after Ctrl+C")
        assert nothing_answers(port), "the site still answers after Ctrl+C"
        # roots that may not be published
        # the configuration refuses these; the kernel refuses another user's home
        for root, marker in (("/etc", "configuration refused"), ("/", "configuration refused"),
                             ("/home/users/0", "configuration refused"),
                             ("/home/users/1000/www", "may not be published")):
            run_and_expect(f"webserver serve {root} lan 8080", marker)
            assert "serving" not in screen(), (root, screen())
        run_and_expect("webserver serve /home/users/0/nothing lan 8080", "no such folder")
        create_account(command, screen, "webguest", "labpass")
        switch_account(command, screen, "webguest", "labpass")
        run_and_expect("webserver serve /home/users/0/www 8090", "may not be published")
        assert nothing_answers(port)
        self.results.append("refused roots, standard user, released at Ctrl+C")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[-1])
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    cpus = [c for c in os.environ.get("KOS_QEMU_CPUS", "1,4").split(",") if c]
    with tempfile.TemporaryDirectory(prefix="webserver-static-") as root:
        trusted = authorized_iso(iso, Path(root))
        for cpu in cpus:
            os.environ["KOS_QEMU_CPUS"] = cpu
            scenario = Scenario()
            with tempfile.TemporaryDirectory(prefix="webserver-static-vm-") as vm:
                run(trusted, seed, False, Path(vm), scenario=scenario)
                after = scenario.snapshot()
                assert after[1] == scenario.before[1], "site files changed"
                assert after[0] == scenario.before[0], (scenario.before[0].decode(), after[0].decode())
            scenario.results.append("0 changes on the content disk")
            print(f"webserver static site: PASS ({cpu} vCPU: " + "; ".join(scenario.results) + ")", flush=True)
