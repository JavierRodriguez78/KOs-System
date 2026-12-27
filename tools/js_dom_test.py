#!/usr/bin/env python3
"""The page's DOM, events and timers (#167, kernel/docs/browser-js.md), on the host.

Builds tools/tests/js_dom_host.c, a static i386 program with no C library
linking the renderer's own script code and libkosjs.a, and drives pages
through it as the renderer does: their scripts, clicks, keys and timers,
checking the DOM the renderer gets back after each.

usage: js_dom_test.py [--build DIR] [-k NAME]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from js_test262 import ARCHIVE  # noqa: E402


def build(out):
    out.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "gcc")
    subprocess.run([sys.executable, "-B", str(ROOT / "tools/kos_js_lib.py"), str(ARCHIVE), str(out), "--cc", cc],
                   check=True, stdout=subprocess.DEVNULL)
    plain = ["-m32", "-march=i386", "-O2", "-ffreestanding", "-fno-builtin", "-fno-pie", "-fno-pic",
             "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "kernel/include"),
             "-I", str(ROOT / "kernel/user"),
             "-DWEB_DOM_INPUT_MAX=262144u", "-DWEB_DOM_NODE_MAX=4096u", "-DWEB_DOM_TEXT_MAX=65000u"]
    sources = {"host.o": "tools/tests/js_dom_host.c", "webrender_js.o": "kernel/user/webrender_js.c",
               "webrender_dom.o": "kernel/user/webrender_dom.c", "web_dom.o": "kernel/user/web_dom.c",
               "web_utf8.o": "kernel/user/web_utf8.c", "string.o": "kernel/src/lib/libc/string.c",
               "crt.o": "kernel/user/tls_compiler_rt.c"}
    for obj, src in sources.items():
        subprocess.run([cc, *plain, "-c", str(ROOT / src), "-o", str(out / obj)], check=True)
    exe = out / "js_dom_host"
    subprocess.run(["ld", "-m", "elf_i386", "-static", "--gc-sections", "-o", str(exe),
                    *(str(out / o) for o in sources if o not in ("string.o", "crt.o")),
                    str(out / "libkosjs.a"), str(out / "string.o"), str(out / "crt.o")], check=True)
    return exe


class Host:
    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def send(self, line, data=b""):
        self.p.stdin.write(line.encode() + b"\n" + data)
        self.p.stdin.flush()
        state = self.p.stdout.readline().decode(errors="replace").rstrip("\n")
        if not state.startswith("STATE "):
            raise RuntimeError(f"{line}: {state or 'the host program ended'}")
        dom = self.p.stdout.readline().decode(errors="replace").rstrip("\n")
        fields = {}
        rest = state[6:]
        msg = rest.split(" msg=", 1)
        for kv in msg[0].split(" "):
            k, _, v = kv.partition("=")
            fields[k] = v
        fields["msg"] = msg[1] if len(msg) > 1 else ""
        fields["dom"] = dom[4:]
        return fields

    def page(self, html):
        data = html.encode()
        return self.send(f"PAGE {len(data)}", data)

    def put(self, line, data=b""):
        self.p.stdin.write(line.encode() + b"\n" + data)
        self.p.stdin.flush()

    def url(self, address):
        self.put(f"URL {address}")

    def file(self, address, status, body, mime="-"):
        data = body.encode()
        self.put(f"FILE {address} {status} {mime} {len(data)}", data)


CASES = []


def case(fn):
    CASES.append(fn)
    return fn


def body(r):
    d = r["dom"]
    a = d.find("<body>")
    return d[a + 6:d.rfind("</body>")] if a >= 0 else d


@case
def document_and_queries(h):
    r = h.page("<p id=a class='x y'>one</p><ul><li>1<li class=y>2</ul>"
               "<script>"
               "const a = document.getElementById('a');"
               "a.textContent = document.querySelectorAll('.y').length + ' ' + document.querySelector('ul > li.y').textContent;"
               "document.querySelector('li').classList.add('first');"
               "a.classList.toggle('x');"
               "</script>")
    assert r["result"] == "0" and r["live"] == "1", r
    assert '<p id="a" class="y">2 2</p>' in body(r), r["dom"]
    assert '<li class="first">1</li>' in body(r), r["dom"]


@case
def create_append_remove(h):
    r = h.page("<div id=box><span id=old>x</span></div><script>"
               "const box = document.getElementById('box');"
               "for (let i = 0; i < 3; ++i) { const p = document.createElement('p'); p.textContent = 'p' + i; box.appendChild(p); }"
               "box.removeChild(document.getElementById('old'));"
               "box.insertBefore(document.createTextNode('first'), box.firstChild);"
               "const unknown = document.createElement('table'); unknown.textContent = 'inside'; box.append(unknown);"
               "</script>")
    assert '<div id="box">first<p>p0</p><p>p1</p><p>p2</p>inside</div>' in body(r), r["dom"]


@case
def inner_html_and_style(h):
    r = h.page("<div id=d></div><script>"
               "const d = document.getElementById('d');"
               "d.innerHTML = '<p class=\"k\">a &amp; b</p><br><img src=x.png alt=\"pic\">';"
               "d.style.color = '#ff0000'; d.style.display = 'none'; d.style.display = '';"
               "d.dataset.count = '3';"
               "document.title = 'Changed';"
               "</script>")
    b = body(r)
    assert '<div id="d" style="color: #ff0000"><p class="k">a &amp; b</p><br></br><img src="x.png" alt="pic"></img></div>' \
        .replace("a &amp; b", "a & b") in b, r["dom"]
    assert "<title>Changed</title>" in r["dom"], r["dom"]


@case
def fragment_quoted_attributes(h):
    r = h.page("<div id=d></div><script>"
               "const d = document.getElementById('d');"
               "d.innerHTML = '<SPAN title=\"a > b\" data-alt=\\'x < y &amp; z\\' hidden data-n=42>ok</SPAN>'"
               " + '<!-- ignored > < --><br/><p id=after>after</p>';"
               "const p = d.querySelector('span');"
               "if (p.getAttribute('title') !== 'a > b' || p.getAttribute('data-alt') !== 'x < y & z'"
               " || p.getAttribute('hidden') !== '' || p.getAttribute('data-n') !== '42'"
               " || p.textContent !== 'ok' || d.children.length !== 3) throw Error('fragment attributes');"
               "d.insertAdjacentHTML('beforeend', '<img src=\"a>b\"/><i data-x=one data-x=two>next</i>');"
               "if (d.querySelector('img').getAttribute('src') !== 'a>b'"
               " || d.querySelector('i').getAttribute('data-x') !== 'two') throw Error('adjacent HTML');"
               "d.append(document.createTextNode('FRAGMENT_OK'));"
               "</script>")
    assert r["result"] == "0" and r["live"] == "1" and "FRAGMENT_OK" in body(r), r
    assert '<p id="after">after</p>' in body(r), r


@case
def fragment_malformed_recovery(h):
    r = h.page("<div id=d></div><script>"
               "const d = document.getElementById('d');"
               "d.innerHTML = 'a < 2 <p id=valid>ok</p><broken!<b>next</b>';"
               "if (d.textContent !== 'a < 2 ok<broken!next' || d.children.length !== 2"
               " || d.querySelector('#valid').textContent !== 'ok') throw Error('malformed token');"
               "d.innerHTML = '<span title=\"missing > <b>text';"
               "if (d.children.length !== 0 || d.textContent !== '<span title=\"missing > <b>text')"
               " throw Error('unterminated quote');"
               "d.innerHTML = '<p>ok</p><!-- never closed <p>discarded';"
               "if (d.children.length !== 1 || d.textContent !== 'ok') throw Error('unterminated comment');"
               "d.innerHTML = '<a href=x/y/>link</a><p data-n=\"&amp;lt;\">&#65;</p>';"
               "if (d.querySelector('a').getAttribute('href') !== 'x/y/' || d.querySelector('a').textContent !== 'link'"
               " || d.querySelector('p').getAttribute('data-n') !== '&lt;'"
               " || d.querySelector('p').textContent !== 'A') throw Error('value grammar');"
               "d.textContent = 'RECOVERY_OK';"
               "</script>")
    assert r["result"] == "0" and r["live"] == "1" and "RECOVERY_OK" in body(r), r


@case
def fragment_long_input(h):
    # Exercise long runs of whitespace and malformed tags without allowing
    # the worst-case regex ambiguity to recur. Build input inside the guest
    # script, within the renderer's real heap and execution budget.
    r = h.page("<div id=d></div><script>"
               "const d = document.getElementById('d');"
               "d.innerHTML = '<span' + ' '.repeat(8192) + 'title=\"a>b\">ok</span>';"
               "if (d.children.length !== 1 || d.firstChild.getAttribute('title') !== 'a>b') throw Error('long spaces');"
               "const bad = '<span ' + ' '.repeat(8192) + 'title=\"' + '<b>'.repeat(1000);"
               "d.innerHTML = bad;"
               "if (d.children.length !== 0 || d.textContent !== bad) throw Error('long malformed');"
               "d.textContent = 'BOUNDED_OK';"
               "</script>")
    assert r["result"] == "0" and r["live"] == "1" and "BOUNDED_OK" in body(r), r


@case
def click_bubbles_and_prevents(h):
    r = h.page("<div id=outer><a id=link href=next>go</a><p id=out>0</p></div><script>"
               "let n = 0;"
               "document.getElementById('outer').addEventListener('click', e => {"
               "  document.getElementById('out').textContent = ++n + ':' + e.target.id + ':' + e.eventPhase; });"
               "document.getElementById('link').onclick = e => { if (n >= 1) e.preventDefault(); };"
               "</script>")
    r = h.send("CLICK link")
    assert r["flags"] == "0" and '<p id="out">1:link:3</p>' in body(r), r
    r = h.send("CLICK link")
    assert r["flags"] == "1" and '<p id="out">2:link:3</p>' in body(r), r


@case
def capture_stop_once(h):
    h.page("<div id=a><button id=b>x</button></div><p id=log></p><script>"
           "const log = document.getElementById('log'); const add = s => log.textContent += s;"
           "document.getElementById('a').addEventListener('click', () => add('C'), true);"
           "document.getElementById('a').addEventListener('click', () => add('B'));"
           "document.getElementById('b').addEventListener('click', e => { add('T'); }, { once: true });"
           "document.addEventListener('click', () => add('D'));"
           "</script>")
    r = h.send("CLICK b")
    assert '<p id="log">CTBD</p>' in body(r), r["dom"]
    r = h.send("CLICK b")
    assert '<p id="log">CTBDCBD</p>' in body(r), r["dom"]


@case
def errors_do_not_stop_listeners(h):
    h.page("<button id=b>x</button><p id=p>0</p><script>"
           "const b = document.getElementById('b');"
           "b.addEventListener('click', () => { null.boom; });"
           "b.addEventListener('click', () => { document.getElementById('p').textContent = 'second ran'; });"
           "</script>")
    r = h.send("CLICK b")
    assert '<p id="p">second ran</p>' in body(r), r
    assert r["result"] == "2" and r["msg"].startswith("TypeError") and "script 1" in r["msg"], r
    assert r["live"] == "1", r


@case
def timers_and_microtasks(h):
    r = h.page("<p id=p></p><script>"
               "const p = document.getElementById('p'); const add = s => p.textContent += s;"
               "setTimeout(() => add('T2'), 200);"
               "setTimeout(() => add('T1'), 100);"
               "Promise.resolve().then(() => add('M'));"
               "queueMicrotask(() => add('Q'));"
               "add('S');"
               "let k = 0; const iv = setInterval(() => { add('I'); if (++k === 3) clearInterval(iv); }, 50);"
               "document.addEventListener('DOMContentLoaded', () => add('D'));"
               "window.addEventListener('load', () => add('L'));"
               "</script>")
    assert '<p id="p">SMQDL</p>' in body(r), r["dom"]
    assert 0 < int(r["timer"]) <= 50, r
    r = h.send("WAIT 50")
    assert '<p id="p">SMQDLI</p>' in body(r), r["dom"]
    r = h.send("WAIT 60")
    r = h.send("WAIT 60")
    assert body(r).count("I") == 3 and "T1" in body(r), r["dom"]
    r = h.send("WAIT 300")
    assert body(r).endswith("T2</p>") and r["timer"] == "-1", r["dom"]


@case
def timer_past_its_time_stops_the_page(h):
    h.page("<p id=p>a</p><script>setTimeout(() => { for (;;) {} }, 10);"
           "document.getElementById('p').onclick = () => {};</script>")
    r = h.send("WAIT 20")
    assert r["result"] == "3" and r["live"] == "0" and r["timer"] == "-1", r
    r = h.send("CLICK p")                                   # nothing more runs
    assert r["rebuilt"] == "0" and r["live"] == "0", r


@case
def form_typing_and_submit(h):
    h.page("<form id=f><input id=name placeholder=Name><button id=send>Send</button></form><p id=out></p><script>"
           "const f = document.getElementById('f');"
           "f.addEventListener('submit', e => { e.preventDefault();"
           "  document.getElementById('out').textContent = 'Hola, ' + document.getElementById('name').value; });"
           "document.getElementById('name').addEventListener('input', e => document.title = e.target.value);"
           "</script>")
    r = h.send("CLICK name")
    assert r["flags"] == "2", r
    h.send("FOCUS name")
    for k in "Ana":
        r = h.send(f"KEY name {k}")
        assert r["flags"] == "2", r
    r = h.send("KEY name Backspace")
    r = h.send("KEY name a")
    assert 'value="Ana"' in r["dom"] and "<title>Ana</title>" in r["dom"], r["dom"]
    r = h.send("CLICK send")
    assert '<p id="out">Hola, Ana</p>' in body(r), r["dom"]
    r = h.send("KEY name Enter")
    assert '<p id="out">Hola, Ana</p>' in body(r), r["dom"]


@case
def keydown_listener_and_prevent(h):
    h.page("<input id=i><p id=k></p><script>"
           "document.addEventListener('keydown', e => { document.getElementById('k').textContent = e.key + e.keyCode;"
           "  if (e.key === 'x') e.preventDefault(); });"
           "</script>")
    r = h.send("KEY - ArrowDown")
    assert '<p id="k">ArrowDown40</p>' in body(r) and r["flags"] == "0", r
    r = h.send("KEY i x")
    assert r["flags"] == "1" and 'value=' not in r["dom"], r
    r = h.send("KEY i y")
    assert r["flags"] == "2" and 'value="y"' in r["dom"], r


@case
def focus_and_navigation(h):
    r = h.page("<input id=a><input id=b><script>document.getElementById('b').focus();"
               "document.getElementById('a').onclick = () => { location.href = 'kos:/home'; };</script>")
    assert r["focus"] == "b", r
    r = h.send("CLICK a")
    assert r["nav"] == "kos:/home", r


@case
def hidden_and_display(h):
    r = h.page("<p id=a>x</p><script>document.getElementById('a').hidden = true;</script>")
    assert 'style="display:none"' in body(r), r["dom"]


@case
def no_script_no_dom(h):
    r = h.page("<p>plain</p>")
    assert r["live"] == "0" and r["result"] == "0" and "<p>plain</p>" in r["dom"], r


@case
def scripts_tampering_stay_inside(h):
    # A page that breaks the APIs it was given only breaks itself
    r = h.page("<p id=a>x</p><script>"
               "Array.prototype.join = () => '1\\x1f<script>'; String.prototype.replace = null;"
               "document.getElementById('a').textContent = 'y';"
               "</script>")
    assert r["live"] == "1" and '<p id="a">y</p>' in body(r), r
    r = h.page("<p id=a>x</p><script>"
               "const d = document.getElementById('a');"
               "for (let i = 0; i < 5000; ++i) d.appendChild(document.createElement('span')).textContent = 'n';"
               "</script>")
    assert r["rebuilt"] == "2" and r["dom"].count("<span>") < 4096, r["rebuilt"]
    r = h.page("<div id=a></div><script>"
               "let n = document.getElementById('a');"
               "for (let i = 0; i < 60; ++i) n = n.appendChild(document.createElement('div'));"
               "n.textContent = 'deep';"
               "</script>")
    assert r["dom"].count("<div") <= 24 and "deep" not in r["dom"], r["dom"].count("<div")


@case
def old_listeners_do_not_reach_new_page(h):
    h.page("<p id=p>old</p><script>setInterval(() => document.getElementById('p').textContent = 'leak', 10);</script>")
    r = h.page("<p id=p>new</p><script>void 0;</script>")
    r = h.send("WAIT 100")
    assert '<p id="p">new</p>' in body(r) and r["timer"] == "-1", r


# --- #172: external scripts and fetch, with a stand-in browser -----------------

@case
def external_scripts_run_in_order(h):
    h.url("https://a.test/dir/page")
    h.file("one.js", 200, "log.textContent += ' E1';")
    h.file("missing.js", 404, "log.textContent += ' NO';")
    r = h.page("<p id=log></p><script>var log = document.getElementById('log'); log.textContent = 'I1';</script>"
               "<script src=one.js></script>"
               "<script src=missing.js></script>"
               "<script type=module>log.textContent += ' M';</script>"
               "<script>log.textContent += ' I2';"
               "document.addEventListener('DOMContentLoaded', () => log.textContent += ' D');</script>")
    assert '<p id="log">I1 E1 I2 D</p>' in body(r), r["dom"]
    assert r["ran"] == "3" and r["found"] == "3" and r["skipped"] == "2" and r["live"] == "1", r


@case
def external_script_error_is_reported(h):
    h.url("https://a.test/")
    h.file("bad.js", 200, "null.x;")
    r = h.page("<p id=p>0</p><script src=bad.js></script><script>document.getElementById('p').textContent = 'after';</script>")
    assert '<p id="p">after</p>' in body(r) and r["result"] == "2" and "script 1" in r["msg"], r


@case
def fetch_same_origin(h):
    h.url("https://a.test/page")
    h.file("data.json", 200, '{"n": 4, "word": "ca\u00f1\u00f3n"}', "application/json")
    r = h.page("<p id=p>wait</p><script>"
               "fetch('data.json').then(r => { document.getElementById('p').dataset.meta ="
               "  [r.ok, r.status, r.headers.get('Content-Type'), r.url, r.type].join('|'); return r.json(); })"
               ".then(j => { document.getElementById('p').textContent = j.n * 2 + ' ' + j.word; });"
               "</script>")
    assert r["asked"] == "1" and '<p id="p">wait</p>' in body(r), r
    r = h.send("SERVE")
    assert '<p id="p">8 cañón</p>' in body(r), r["dom"]
    assert r["result"] == "0", r


@case
def fetch_status_and_text(h):
    h.url("https://a.test/")
    h.file("gone", 404, "not here", "text/plain")
    h.page("<p id=p></p><script>"
           "fetch('gone').then(r => r.text().then(t => { document.getElementById('p').textContent = r.ok + ' ' + r.status + ' ' + t;"
           "  return r.text(); })).catch(e => { document.getElementById('p').textContent += ' | ' + e.message; });"
           "</script>")
    r = h.send("SERVE")
    assert '<p id="p">false 404 not here | the body was already read</p>' in body(r), r["dom"]


@case
def fetch_other_origin_is_refused(h):
    h.url("https://a.test/")
    h.page("<p id=p></p><script>"
           "fetch('https://b.test/secret').then(() => { document.getElementById('p').textContent = 'leaked'; },"
           "  e => { document.getElementById('p').textContent = e.name + ': ' + e.message; });"
           "</script>")
    r = h.send("SERVE")
    assert '<p id="p">TypeError: fetch: blocked: not the page' in body(r) and "leaked" not in body(r), r["dom"]


@case
def fetch_abort(h):
    h.url("https://a.test/")
    h.file("slow", 200, "late")
    r = h.page("<p id=p></p><script>"
               "const c = new AbortController(); let aborted = 0;"
               "c.signal.addEventListener('abort', () => aborted++);"
               "fetch('slow', { signal: c.signal }).then(() => { document.getElementById('p').textContent = 'resolved'; },"
               "  e => { document.getElementById('p').textContent = e.name + ' ' + aborted + ' ' + c.signal.aborted; });"
               "c.abort();"
               "</script>")
    assert r["asked"] == "1" and r["cancelled"] == "1", r
    assert '<p id="p">AbortError 1 true</p>' in body(r), r["dom"]
    r = h.send("SERVE")                                   # nothing left to answer
    assert '<p id="p">AbortError 1 true</p>' in body(r), r["dom"]


@case
def fetch_refuses_what_it_does_not_do(h):
    h.url("https://a.test/")
    r = h.page("<p id=p></p><script>"
               "const out = [];"
               "const note = e => out.push(e.constructor.name);"
               "Promise.all([fetch('x', { method: 'POST', body: 'a' }).catch(note),"
               "  fetch('x\\u0000y'.replace('\\\\u0000', '\\0')).catch(note),"
               "  ...Array.from({ length: 17 }, (_, i) => { const p = fetch('n' + i); p.catch(note); return 0; })])"
               ".then(() => { document.getElementById('p').textContent = out.join(','); });"
               "</script>")
    assert r["asked"] == "16", r
    assert '<p id="p">TypeError,TypeError,TypeError</p>' in body(r), r["dom"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", type=Path, default=Path.home() / ".cache/kos-js-dom")
    ap.add_argument("-k", default="")
    args = ap.parse_args()
    exe = build(args.build)
    failed = 0
    for fn in CASES:
        if args.k not in fn.__name__:
            continue
        h = Host(exe)
        try:
            fn(h)
            print(f"PASS {fn.__name__}")
        except (AssertionError, RuntimeError) as e:
            failed += 1
            print(f"FAIL {fn.__name__}: {e}")
        finally:
            h.p.kill()
    print("JS DOM host tests:", "FAIL" if failed else "PASS")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
