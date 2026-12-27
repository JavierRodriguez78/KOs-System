#!/usr/bin/env python3
"""One HTTP exchange for tools/browser_fetch_test.py (#172), inetd style.

QEMU's guestfwd=...-cmd: starts this once per guest connection, with the
connection on stdin and stdout. Two of them stand in for two web origins:
  A  http://10.0.2.100  the page, its own script, its data, two redirects
                        and a request that never ends (to be cancelled)
  B  http://10.0.2.101  another origin: anything it is asked is logged, and
                        the test checks that the browser asked it nothing

usage: browser_fetch_fixture.py A|B LOG
"""
import os
import select
import sys
import time

PAGE = b"""<!DOCTYPE html>
<html><head><title>Fetch lab</title></head><body>
<h1>Fetch lab</h1>
<p id=external>External script: not run</p>
<p id=foreign>Other-origin script: not run</p>
<p id=same>Same origin: waiting</p>
<p id=other>Other origin: waiting</p>
<p id=hop>Redirect to other origin: waiting</p>
<p id=samehop>Same-origin redirect: waiting</p>
<p id=abort>Abort: waiting</p>
<p><a href=/leave>A page that leaves a request open</a></p>
<script>var $ = function (id) { return document.getElementById(id); };</script>
<script src=/lib.js></script>
<script src="http://10.0.2.101/evil.js"></script>
<script>
document.addEventListener('DOMContentLoaded', function () {
  var show = function (id, label) {
    return [function (text) { $(id).textContent = label + ': ' + text; },
            function (e) { $(id).textContent = label + ': refused (' + e.name + ')'; }];
  };
  var s = show('same', 'Same origin');
  fetch('/data.json').then(function (r) { return r.json(); })
    .then(function (j) { return j.count + ' ' + j.fruit; }).then(s[0], s[1]);
  var o = show('other', 'Other origin');
  fetch('http://10.0.2.101/data.json').then(function (r) { return r.text(); }).then(o[0], o[1]);
  var h = show('hop', 'Redirect to other origin');
  fetch('/hop').then(function (r) { return r.text(); }).then(h[0], h[1]);
  var sh = show('samehop', 'Same-origin redirect');
  fetch('/same-hop').then(function (r) {
    return r.json().then(function (j) { return j.count + ' ' + j.fruit + (r.redirected ? ', redirected' : ''); });
  }).then(sh[0], sh[1]);
  var c = new AbortController();
  var a = show('abort', 'Abort');
  fetch('/slow?abort', { signal: c.signal }).then(function () { return 'answered'; }).then(a[0], a[1]);
  setTimeout(function () { c.abort(); }, 300);
});
</script>
</body></html>
"""

LEAVE = b"""<!DOCTYPE html>
<html><head><title>Leaving lab</title></head><body>
<h1>Leaving lab</h1>
<p id=state>Request: not asked</p>
<script>
fetch('/slow?leave').then(function () { document.getElementById('state').textContent = 'Request: answered'; });
document.getElementById('state').textContent = 'Request: open';
</script>
</body></html>
"""

LIB = b"document.getElementById('external').textContent = 'External script: lib.js ran';\n"
EVIL = b"document.getElementById('foreign').textContent = 'Other-origin script: RAN';\n"
DATA = b'{"count": 7, "fruit": "apples"}'


def log(path, line):
    with open(path, "a") as f:
        f.write(line + "\n")


def read_request():
    data = b""
    while b"\r\n\r\n" not in data and len(data) < 8192:
        part = os.read(0, 1024)
        if not part:
            break
        data += part
    return data


def answer(status, ctype, body, extra=b""):
    head = b"HTTP/1.1 " + status + b"\r\n"
    if ctype:
        head += b"Content-Type: " + ctype + b"\r\n"
    head += extra + b"Content-Length: " + str(len(body)).encode() + b"\r\nConnection: close\r\n\r\n"
    os.write(1, head + body)


def main():
    origin, path = sys.argv[1], sys.argv[2]
    request = read_request()
    line = request.split(b"\r\n", 1)[0].decode(errors="replace")
    log(path, f"{origin} {line}")
    parts = line.split(" ")
    target = parts[1] if len(parts) > 1 else "/"
    if origin == "B":
        if target == "/evil.js":
            answer(b"200 OK", b"text/javascript", EVIL)
        else:
            answer(b"200 OK", b"application/json", DATA)
        return
    if target == "/":
        answer(b"200 OK", b"text/html; charset=utf-8", PAGE)
    elif target == "/leave":
        answer(b"200 OK", b"text/html; charset=utf-8", LEAVE)
    elif target == "/lib.js":
        answer(b"200 OK", b"text/javascript", LIB)
    elif target == "/data.json":
        answer(b"200 OK", b"application/json", DATA)
    elif target == "/hop":
        answer(b"302 Found", None, b"", b"Location: http://10.0.2.101/data.json\r\n")
    elif target == "/same-hop":
        answer(b"302 Found", None, b"", b"Location: /data.json\r\n")
    elif target.startswith("/slow"):
        # Never answers: it waits for the browser to close the connection
        started = time.monotonic()
        while time.monotonic() - started < 60:
            ready, _, _ = select.select([0], [], [], 1.0)
            if ready and not os.read(0, 1024):
                log(path, f"A closed {target} after {time.monotonic() - started:.1f} s")
                return
        log(path, f"A still open {target}")
    else:
        answer(b"404 Not Found", b"text/plain", b"no such fixture")


if __name__ == "__main__":
    main()
