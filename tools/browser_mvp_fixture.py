#!/usr/bin/env python3
"""One HTTP exchange for tools/browser_mvp_test.py (#174), inetd style.

QEMU's guestfwd=...-cmd: starts this once per guest connection, with the
connection on stdin and stdout. It stands in for a small web site at
http://10.0.2.100:
  /          a page with its own style sheet and a link to /next
  /next      the page the link opens
  /doc.pdf   a document the browser cannot show (application/pdf)
  /packed    a page sent gzip-compressed, which the browser never asked for

usage: browser_mvp_fixture.py LOG
"""
import gzip
import os
import sys

# Colors the browser's own sheet never uses: seeing them proves the page's
# <style> was read (h1, .lead, a), selector list included
PAGE = b"""<!DOCTYPE html>
<html><head><title>MVP lab</title>
<style>
body { color: #111111 }
h1, h2 { color: #8b1a4a }
.lead { color: #0b6e2a }
a:hover, a { color: #6a3fb5 }
@media print { .lead { color: black } }
</style>
<style media="print">.lead { color: #000000 }</style>
</head><body>
<h1>MVP lab</h1>
<p class=lead>A page with its own style sheet.</p>
<p><a href=/next>Open the next page</a></p>
</body></html>
"""

NEXT = b"""<!DOCTYPE html>
<html><head><title>Next lab page</title></head><body>
<h1>Next lab page</h1>
<p>Reached by following a link.</p>
</body></html>
"""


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
    path = sys.argv[1]
    request = read_request()
    line = request.split(b"\r\n", 1)[0].decode(errors="replace")
    log(path, line)
    parts = line.split(" ")
    target = parts[1] if len(parts) > 1 else "/"
    if target == "/":
        answer(b"200 OK", b"text/html; charset=utf-8", PAGE)
    elif target == "/next":
        answer(b"200 OK", b"text/html; charset=utf-8", NEXT)
    elif target == "/doc.pdf":
        answer(b"200 OK", b"application/pdf", b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n1 0 obj <<>> endobj\n%%EOF\n")
    elif target == "/packed":
        answer(b"200 OK", b"text/html; charset=utf-8", gzip.compress(NEXT), b"Content-Encoding: gzip\r\n")
    else:
        answer(b"404 Not Found", b"text/plain", b"no such fixture")


if __name__ == "__main__":
    main()
