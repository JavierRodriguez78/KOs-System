#!/usr/bin/env python3
"""The web server's connection service (#618), in QEMU.

Boots the normal image like webserver_static_qemu_test.py (a site in
/home/users/0/www, an isolated e1000 link with one host forward to the
guest's port 8080) and, as root in the text console, runs
`webserver serve lan 8080`. Host clients then check, against a reference
server (Python's http.server on the same files) and with a standard client
(urllib) as well as raw sockets:

  - every file byte for byte, the same as the reference server sends;
  - three large downloads at the same time: all exact, and they overlap
    (each has its first bytes before any has finished), with the speed;
  - exhaustion: three clients that send half a request hold the pool, the
    next one gets 503 with Retry-After at once; two of them reset and
    their slots serve again, the third gets 408 at the header deadline;
  - a client that says nothing: 408 at the header deadline;
  - a client that resets half way through a download: the server goes on;
  - Ctrl+C with two downloads in flight: each client has a prefix of the
    file, never padding; nothing answers afterwards;
  - a restart with `--stop-after 30` (on port 8081: see qemu_args): 30
    mixed connections (parallel, HEAD, 404, 503), then the server stops by
    itself and reports 0 sockets, 0 files and 0 jobs still open, and how
    much of its time it slept (the rest of the system keeps the CPU);
  - port 8080, whose server Ctrl+C stopped, serves again.
After the guest powers off, the site is byte for byte as before.

Not here: a client that stops reading mid-response. Through QEMU's user
networking the host socket's send buffer grows to take the whole file, so
the guest never sees a full window; test_ws_server.c covers that case.

Usage: webserver_async_qemu_test.py ISO SEED   (KOS_QEMU_CPUS: 1 and 4 by default)
"""
from pathlib import Path
import functools
import http.server
import os
import re
import socket
import struct
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
from shell_scrollback_test import run
from webserver_listen_qemu_test import Client, nothing_answers
import webserver_static_qemu_test as static

BIG = 512 * 1024
SITE = {
    "index.html": static.page("home", 3000),
    "styles.css": b"body { color: #123; }\n",
    "big.html": static.page("big", BIG),
    "mid.html": static.page("mid", 60000),
}


def raw_get(port, path, method="GET", timeout=60):
    return static.http(port, f"{method} {path} HTTP/1.1\r\nHost: kos.test\r\n\r\n".encode(), timeout)


def urllib_get(base, path):
    try:
        with urllib.request.urlopen(base + path, timeout=60) as r:
            return r.status, r.headers.get_content_type(), r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get_content_type(), e.read()


class Download(threading.Thread):
    """GET in a thread, recording when the first and last bytes came."""

    def __init__(self, port, path, rcvbuf=None, stop_after=None, read=True):
        super().__init__(daemon=True)
        self.sock = socket.socket()
        if rcvbuf:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
        self.sock.settimeout(10)
        self.sock.connect(("127.0.0.1", port))
        self.sock.sendall(f"GET {path} HTTP/1.1\r\nHost: kos.test\r\n\r\n".encode())
        self.data = b""
        self.first = self.last = None
        self.closed = self.reset = False
        self.stop_after, self.read = stop_after, read
        self.started = time.monotonic()

    def run(self):
        if not self.read:
            return
        self.sock.settimeout(120)
        try:
            while True:
                chunk = self.sock.recv(65536)
                if not chunk:
                    self.closed = True
                    break
                self.first = self.first or time.monotonic()
                self.data += chunk
                self.last = time.monotonic()
                if self.stop_after and len(self.data) >= self.stop_after:
                    self.abort()
                    return
        except ConnectionResetError:
            self.reset = True
        except (socket.timeout, OSError):
            pass

    def abort(self):
        """Close with RST (SO_LINGER 0), as a client that crashed."""
        try:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            self.sock.close()
        except OSError:
            pass

    def body(self):
        head, _, body = self.data.partition(b"\r\n\r\n")
        return head, body


class Scenario(static.Scenario):
    def __init__(self):
        super().__init__()
        self.results = []
        self.second_port = static.free_port()

    def qemu_args(self, _temp):
        # a second forward: after Ctrl+C, QEMU's user network keeps retrying
        # the probe's connection to 8080 (the kernel drops a SYN while nothing
        # listens) and delivers it, with its bytes, once 8080 listens again;
        # the counted run uses 8081 so that stray connection is not in it
        return ["-cpu", "max,rdseed=on,hypervisor=on",
                "-netdev", f"user,id=lab,restrict=on,hostfwd=tcp:127.0.0.1:{self.host_port}-:8080,"
                           f"hostfwd=tcp:127.0.0.1:{self.second_port}-:8081",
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
        self.vga = temp / "async-vga.bin"
        config = temp / "network.cfg"
        config.write_text("ifname=eth0\nmode=static\nip=10.0.2.15\nmask=255.255.255.0\n"
                          "gateway=10.0.2.2\ndns=10.0.2.3\n", encoding="ascii")
        import subprocess
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        for d in ("::/home/users", "::/home/users/0", static.SITE_DIR):
            subprocess.run(["mmd", "-D", "s", "-i", str(disk), d], capture_output=True)
        self.site = temp / "reference-site"
        self.site.mkdir()
        for name, data in SITE.items():
            (self.site / name).write_bytes(data)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(self.site / name), f"{static.SITE_DIR}/{name}"],
                           check=True)
        self.before = self.snapshot()

    def requests(self, screen, command, prompt_ready, expect, fresh, run_and_expect, key):
        port = self.host_port
        base = f"http://127.0.0.1:{port}"
        # the reference server: the same files from the host
        handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=str(self.site))
        handler.log_message = lambda *a: None
        reference = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
        threading.Thread(target=reference.serve_forever, daemon=True).start()
        ref = f"http://127.0.0.1:{reference.server_address[1]}"
        try:
            self.serve(port, base, ref, screen, command, prompt_ready, expect, fresh, key)
        finally:
            reference.shutdown()

    def serve(self, port, base, ref, screen, command, prompt_ready, expect, fresh, key):
        fresh()
        command("webserver serve lan 8080")
        expect(lambda: "serving /home/users/0/www on http://10.0.2.15:8080/ (lan)" in screen(), "serving")
        assert "3 connections at once" in screen(), screen()

        # 1. the same bytes and types as the reference server, with urllib
        for name in SITE:
            ours, theirs = urllib_get(base, "/" + name), urllib_get(ref, "/" + name)
            assert ours[0] == theirs[0] == 200, (name, ours[0], theirs[0])
            assert ours[1] == theirs[1], (name, ours[1], theirs[1])
            assert ours[2] == theirs[2] == SITE[name], (name, len(ours[2]), len(theirs[2]))
        assert urllib_get(base, "/nothing.html")[0] == urllib_get(ref, "/nothing.html")[0] == 404
        self.results.append("same bytes and types as the reference server")

        # 2. one large download alone, then three at once: exact, overlapping
        t0 = time.monotonic()
        alone = Download(port, "/big.html")
        alone.start()
        alone.join(240)
        assert alone.body()[1] == SITE["big.html"]
        single = BIG / (time.monotonic() - t0) / 1024
        t0 = time.monotonic()
        downloads = [Download(port, "/big.html") for _ in range(3)]
        for d in downloads: d.start()
        for d in downloads: d.join(240)
        elapsed = time.monotonic() - t0
        for d in downloads:
            head, body = d.body()
            assert head.startswith(b"HTTP/1.1 200 ") and body == SITE["big.html"], (head[:80], len(body))
            assert d.closed
        assert max(d.first for d in downloads) < min(d.last for d in downloads), \
            [(d.first - t0, d.last - t0) for d in downloads]
        rate = 3 * BIG / elapsed / 1024
        self.results.append(f"{BIG // 1024} KiB alone at {single:.0f} KiB/s; 3 at once in {elapsed:.1f} s "
                            f"({rate:.0f} KiB/s in all)")

        # 3. exhaustion: three clients that send half a request hold the pool
        holders = []
        for _ in range(3):
            holders.append(Client(port))
            holders[-1].send(b"GET /big.html HTTP/1.1\r\nHo")
        time.sleep(2)
        t = time.monotonic()
        status, headers, body, closed = raw_get(port, "/index.html", timeout=20)
        assert status == 503 and headers.get("retry-after") == "1" and closed, (status, headers)
        assert time.monotonic() - t < 8
        # two reset: their slots serve again at once; the third gets 408
        for c in holders[:2]:
            c.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            c.close()
        ok = None
        for _ in range(10):
            status, _, body, _ = raw_get(port, "/index.html", timeout=20)
            if status == 200:
                ok = body
                break
            time.sleep(0.5)
        assert ok == SITE["index.html"], status
        data = holders[2].read_all(30)
        assert data.startswith(b"HTTP/1.1 408 "), data[:80]
        holders[2].close()
        self.results.append("503 at once when full; reset and half-request holders released")

        # 4. silence: 408 at the header deadline (10 s)
        quiet = Client(port)
        t = time.monotonic()
        data = quiet.read_all(40)
        assert data.startswith(b"HTTP/1.1 408 "), data[:80]
        quiet.close()
        assert 8 < time.monotonic() - t < 30
        # 5. a download that resets half way; the next one is exact
        d = Download(port, "/big.html", stop_after=40000)
        d.start()
        d.join(120)
        status, _, body, _ = raw_get(port, "/mid.html")
        assert status == 200 and body == SITE["mid.html"]
        self.results.append("408 for silence, a reset mid-download")

        # 6. Ctrl+C with two downloads in flight: prefixes, never padding
        running = [Download(port, "/big.html") for _ in range(2)]
        for d in running: d.start()
        expect(lambda: all(len(d.data) > 20000 for d in running), "downloads under way", 60)
        key("ctrl", "c")
        expect(prompt_ready, "prompt after Ctrl+C")
        for d in running:
            d.join(30)
            head, body = d.body()
            assert head.startswith(b"HTTP/1.1 200 ") and len(body) < BIG and SITE["big.html"].startswith(body)
        assert nothing_answers(port), "the site still answers after Ctrl+C"
        self.results.append("Ctrl+C mid-transfer: prefixes only, listener gone")

        # 7. 30 connections, then a clean stop by itself
        port = self.second_port
        fresh()
        command("webserver serve lan 8081 --stop-after 30")
        expect(lambda: "serving /home/users/0/www" in screen(), "serving on 8081")
        outcomes = []

        def one(path, method="GET"):
            t = time.monotonic()
            try:
                outcomes.append((path, method, raw_get(port, path, method)))
            except OSError as e:
                outcomes.append((path, method, (0, {"error": repr(e)}, b"", False)))
            timings.append((path, method, round(time.monotonic() - t, 2), outcomes[-1][2][0]))
        timings = []

        paths = ["/index.html", "/styles.css", "/mid.html", "/big.html", "/missing.html"] * 5
        threads = []
        for i, p in enumerate(paths[:25]):
            threads.append(threading.Thread(target=one, args=(p, "HEAD" if i % 7 == 3 else "GET")))
            threads[-1].start()
            if i % 5 == 4:
                for t in threads: t.join(240)
                threads = []
        for t in threads: t.join(240)
        # five more: one silent client that leaves, then four at once
        c = Client(port)
        c.close()
        burst = [threading.Thread(target=one, args=("/mid.html",)) for _ in range(4)]
        for t in burst: t.start()
        for t in burst: t.join(240)
        try:
            expect(lambda: "webserver: released:" in screen(), "the server stops after 30", 120)
            expect(prompt_ready, "prompt after the stop")
            text = screen()
            self.check_stop(text, outcomes)
        except (RuntimeError, AssertionError):
            for row in timings: print("client:", row, flush=True)
            raise
        assert nothing_answers(port), "8081 still answers after the stop"

        # 8. the port of the server stopped by Ctrl+C serves again
        port = self.host_port
        fresh()
        command("webserver serve lan 8080")
        expect(lambda: "serving /home/users/0/www on http://10.0.2.15:8080/" in screen(), "serving on 8080 again")
        for name in ("index.html", "big.html"):
            status, _, body, closed = raw_get(port, "/" + name)
            assert status == 200 and body == SITE[name] and closed, (name, status, len(body))
        key("ctrl", "c")
        expect(prompt_ready, "prompt after the last Ctrl+C")
        self.results.append("8080 serves again after Ctrl+C")

    def check_stop(self, text, outcomes):
        assert "released: 0 sockets, 0 files, 0 jobs still open" in text, text
        summary = re.search(r"stopped: (\d+) connections, (\d+) responses \((\d+) 2xx, (\d+) 4xx, (\d+) 5xx, "
                            r"(\d+) busy\)", text)
        assert summary, text
        accepted, responses, ok2, c4, c5, busy = map(int, summary.groups())
        assert accepted == 30, text
        served = {"/index.html": "index.html", "/styles.css": "styles.css", "/mid.html": "mid.html",
                  "/big.html": "big.html"}
        got = {"ok": 0, "404": 0, "503": 0}
        for path, method, (status, headers, body, closed) in outcomes:
            assert closed, (path, status)
            if status == 503:
                got["503"] += 1
            elif path == "/missing.html":
                assert status == 404, status
                got["404"] += 1
            else:
                assert status == 200, (path, status)
                want = SITE[served[path]]
                assert headers["content-length"] == str(len(want))
                assert body == (b"" if method == "HEAD" else want), (path, method, len(body))
                got["ok"] += 1
        assert got["ok"] == ok2 and got["404"] == c4 and got["503"] == c5 == busy, (got, text)
        sleep = re.search(r"asleep (\d+)% of", text)
        assert sleep, text
        self.results.append(f"restart, 30 connections ({got['ok']} exact, {got['404']} 404, {got['503']} busy), "
                            f"0 left open, asleep {sleep.group(1)}% of the time")
        assert int(sleep.group(1)) >= 30, text


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[-1])
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    cpus = [c for c in os.environ.get("KOS_QEMU_CPUS", "1,4").split(",") if c]
    with tempfile.TemporaryDirectory(prefix="webserver-async-") as root:
        trusted = authorized_iso(iso, Path(root))
        for cpu in cpus:
            os.environ["KOS_QEMU_CPUS"] = cpu
            scenario = Scenario()
            with tempfile.TemporaryDirectory(prefix="webserver-async-vm-") as vm:
                run(trusted, seed, False, Path(vm), scenario=scenario)
                after = scenario.snapshot()
                assert after[1] == scenario.before[1], "site files changed"
            scenario.results.append("0 changes on the content disk")
            print(f"webserver connections: PASS ({cpu} vCPU: " + "; ".join(scenario.results) + ")", flush=True)
