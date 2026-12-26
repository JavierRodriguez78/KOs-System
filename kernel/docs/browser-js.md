# JavaScript in KOs Browser (#162, #167, #172)

KOs Browser runs ECMAScript with [QuickJS](https://bellard.org/quickjs/)
2026-06-04: an interpreter, with no JIT. It runs inside the page's
[isolated renderer](browser-renderer-ipc.md), one engine per document. The
renderer has no files, network, window or console, and a page's scripts get
less: the language, and the page (#167): its document, events, timers and
microtasks, and `fetch` from the page's own origin (#172). There is no
storage, cookies or modules. QuickJS's OS library (`quickjs-libc`: files,
processes, timers, workers) is not built.

Web pages and the bundled `kos:/` pages run their scripts. A web page's
external scripts and fetches come from its own origin only, through the
browser ([fetch](browser-fetch.md)); built-in pages fetch nothing.

## What a page's scripts get

| | |
| --- | --- |
| Language | ECMAScript as QuickJS implements it: classes, private fields, generators, async functions and promises, destructuring, BigInt, Proxy, Reflect, typed arrays, `Map`/`Set`/`WeakRef`, RegExp with Unicode properties, JSON, `Date` (UTC) |
| Scripts | classic `<script>` elements (no `type`, or a JavaScript MIME type), in document order, after the page's first frame: inline ones, and external ones (`src=`) of the page's own origin, each fetched when its turn comes ([fetch](browser-fetch.md)). One that does not load and `type=module` ones are counted as not run. At most 64 per page. |
| Time | 2 seconds for all of a page's scripts, measured on the renderer's clock. The engine checks it every few thousand bytecodes and inside regular expressions. |
| Memory | a 6 MiB heap and a 1 MiB stack, in the renderer's own address space. A script can nest about 2,700 calls before `InternalError: stack overflow`, which it can catch. |
| Clock | `Date` gets the browser's time when the page loaded (trusted UTC, else the RTC, else the epoch), moving with the renderer's clock. Time zone: UTC. |
| Threads | none. `Atomics.wait` throws, as on a browser's main thread. |
| The page | `document`, its elements, events, timers and microtasks: [below](#the-page-167) |

A script that throws is reported, and the page's next scripts still run. A
script past the time or the heap stops, and with it the page's other
scripts. The page stays as drawn either way. Leaving the page (a link, Back,
F5 or a new address) makes the kernel stop its renderer: a running script
ends with it, whatever it was doing.

The status line tells how they ended:

| Status line | |
| --- | --- |
| `… \| running 2 scripts` | they run, or wait for an external script (the page already shows) |
| `… \| 2 scripts ran` | all ran to their end |
| `Script error: TypeError: not a function (script 1, line 2)` | one threw: the first error, with its script and line |
| `Scripts stopped: they ran past the page's 2 seconds` | |
| `Scripts stopped: they used up the page's memory` | |
| `… \| 2 scripts ran, 1 not run` | a module script, or an external one that did not load (another origin, a failure, not 2xx) |

**kos:/javascript** checks the language when it opens (status `1 script ran`).
It links to four demos: a page its script changes (kos:/javascript-dom), a
script that never ends, one that fills its memory, and one that throws.

## The page (#167)

The scripts' tree lives in the page's JavaScript context, built by
[js_dom.js](../user/js_dom.js) before the page's scripts run. The renderer
hands its parsed DOM over, and after every task that changed the tree takes
it back flattened, restyles it, lays it out and paints a new frame. The
renderer's DOM keeps its budgets (4,096 nodes, 65,000 bytes of text, 24
levels): a tree past them is drawn cut, and the status line says
`page cut short`.

| | |
| --- | --- |
| `document` | `getElementById`, `querySelector(All)` (type, `#id`, `.class`, `[attr]`, `[attr=v]` and its `~= \|= ^= $= *=` forms, `*`, `:not()`, `:first-child`, `:last-child`, `:focus`; descendant, `>`, `+` and `~`), `getElementsByTagName/ClassName/Name`, `createElement`, `createTextNode`, `createDocumentFragment`, `body`, `head`, `documentElement`, `title` (read and set: the browser's title changes), `activeElement`, `readyState`, `forms`, `links`, `images` |
| Nodes | `parentNode`, `childNodes`, `firstChild`, `nextSibling`… `appendChild`, `insertBefore`, `removeChild`, `replaceChild`, `remove`, `append`, `prepend`, `replaceChildren`, `before`, `after`, `replaceWith`, `cloneNode`, `contains`, `textContent` |
| Elements | `id`, `className`, `classList` (`add`, `remove`, `toggle`, `contains`, `replace`), attributes (`get/set/remove/has/toggleAttribute`), `dataset`, `style` (the style attribute, a property at a time: `el.style.color = '#f00'`, `display = 'none'`), `hidden`, `innerHTML`, `outerHTML`, `insertAdjacentHTML`, `matches`, `closest`, `children`, `focus()`, `click()` |
| Events | `addEventListener` (`capture`, `once`), `removeEventListener`, `dispatchEvent`, `on…` properties; capture, target and bubbling phases; `preventDefault`, `stopPropagation`, `stopImmediatePropagation`. `Event`, `CustomEvent`, `MouseEvent`, `KeyboardEvent`, `InputEvent`, `SubmitEvent` |
| From the user | `click` (`clientX`, `clientY`) on the element drawn under the pointer; `keydown` and `keyup` (`key`, `code`, `keyCode`, modifiers) on the focused link or control, else the body; `input` and `submit` from form fields |
| Loading | `DOMContentLoaded` on the document, then `load` on the window, once the page's scripts ran |
| Tasks | `setTimeout`, `setInterval` (at least 10 ms), `clear…`, `requestAnimationFrame` (16 ms), `queueMicrotask`, promise jobs |
| Window | `window`, `self`, `location` (read; setting `href`, `assign()` or `replace()` opens the address as a link would), `navigator`, `performance.now()`, `innerWidth`, `innerHeight`; `console` and `alert` do nothing |

What the user does goes to the page first, then to the browser's default,
unless a listener called `preventDefault()`: a click follows its link, Enter
and Space follow the focused link or press the focused button, the arrows,
Home and End scroll.

**Forms**: `<form>`, `<input>` (text fields; `type=submit`, `button`,
`reset` and `hidden`) and `<button>` are drawn, take the focus (a click, or
Tab) and take typed text (with Backspace). A submit button or Enter in a
field sends `submit` to the form's listeners. A form is never sent anywhere:
KOs Browser has no forms for the network. Without a script the fields still
show, but typing into them needs the page's DOM.

**Tasks**: the renderer runs one task at a time between the browser's
messages: an event, or the earliest timer due. After each come its promise
jobs, then a new frame if the tree changed. A listener that throws never
stops the others: its error is reported once, on the status line, like a
script's. Each task has 1 second of its own, apart from the page's 2 seconds
for its scripts. A task past its second, or past the heap, stops the page's
scripts: no timer or event runs again, and the page stays as drawn.

**The tree left behind**: each document has its own renderer process, and
leaving it ends that process with its timers and listeners. The kernel
checks the document's generation on every message, so nothing of an old
page can reach the next one.

**Separation**: the object js_dom.js gives the renderer is never reachable
from the page. A page that replaces the built-ins (`Array.prototype.join`,
`Map.prototype.get`) only breaks its own scripts: the code that flattens the
tree uses the built-ins as they were before the page's scripts ran. The
renderer checks every record it gets back (UTF-8, depth, order, budgets)
before it becomes its DOM.

**kos:/javascript-dom** shows it: buttons whose listeners rewrite their own
text and toggle the page's classes, a timer, the last key pressed, a local
form that greets the name typed into it, and the order a script, a
microtask, `DOMContentLoaded` and a timer run in.

## How it is built

| File | |
| --- | --- |
| [vendor/quickjs](../vendor/quickjs/UPSTREAM.md) | the release archive, unmodified, pinned by SHA-256 |
| [tools/kos_js_lib.py](../../tools/kos_js_lib.py) | checks and unpacks it, and compiles the engine's core (`quickjs.c`, `libregexp.c`, `libunicode.c`, `cutils.c`, `dtoa.c`) with KOs's C library into `libkosjs.a`: freestanding i386, no libgcc, nothing downloaded |
| [user/js_libc](../user/js_libc) | the C headers QuickJS includes: only what KOs defines |
| [user/js_runtime.c](../user/js_runtime.c) | malloc on the page's heap (boundary tags, size classes), a complete `snprintf`, `Date`'s clock, and the single-threaded atomics gcc calls for `-march=i386` |
| [user/js_math.c](../user/js_math.c) | libm on the x87 FPU |
| [user/js_page.c](../user/js_page.c) | one page's engine: limits, the interrupt, the private stack, error messages, tasks |
| [user/js_dom.js](../user/js_dom.js) | the page's DOM, events, timers and `window`, in JavaScript; `kos_js_lib.py` embeds it |
| [user/js_dom.c](../user/js_dom.c) | the renderer's side of it: the tree in and out as records, one task per event, timer or fetch response |
| [user/webrender_dom.c](../user/webrender_dom.c) | the renderer's DOM as records, and the records checked and turned back into it |
| [user/webrender_js.c](../user/webrender_js.c) | finds the page's scripts and runs them, waiting for each external one, then their events, timers and fetches |

ECMAScript requires double-precision arithmetic, and the x87 FPU computes in
extended precision. Scripts therefore run with the FPU rounding to double.
js_math.c raises the precision inside its own functions and uses the FPU's
`f2xm1`, `fyl2x`, `fpatan`, `fsin` and `fscale` with about 11 spare bits, then
rounds once. `sin`, `cos` and `tan` reduce their argument themselves with a
three-piece π/2 (Cody–Waite) below 2^30: the FPU's own 66-bit π costs up to
10 ulp near its multiples. Rounding, `fmod` and `sqrt` are exact.

The renderer's image grows to about 820 KB of code, and the page's heap and
stack take 7 MiB of its address space. Together with its frame and layout
buffers that is 14.6 MB, inside the 16 MiB user window.

## Tests

- `tools/js_test262.py`: Test262 at the revision QuickJS 2026-06-04 was
  tested against (downloaded once, checked against its SHA-256). It runs the
  engine as the renderer links it, in a static i386 Linux program with no C
  library (`tools/tests/js_test262_host.c`), with the page's 6 MiB heap and
  1 MiB stack.
  - Declared subset: the scripts of `test/built-ins`, `test/language` and
    `test/annexB`, in sloppy and in strict mode.
  - Left out: modules and `import()`, Intl, staging, multi-agent tests,
    and the features QuickJS does not implement.
  - Test262's `regExpUtils.js` builds arrays of every code point. Its
    Unicode property and class-escape tests run with a 64 MiB heap.
  - Result: 78,795 of 78,816 runs pass. The 21 failures are QuickJS's own,
    listed in its `test262_errors.txt` and in
    [js_test262_known.txt](../../tools/js_test262_known.txt).
- `tools/js_math_test.py`: every Math function on random arguments against a
  60-digit reference, within 1 ulp; 665 results that must be exact (cubes,
  powers, square roots).
- `tools/tests/webrender_js_scan_test.c` (host): which `<script>` elements run, and the address of an external one.
- `tools/js_dom_test.py` (host): the renderer's script code and the engine
  in a static i386 program (`tools/tests/js_dom_host.c`). Pages, their
  scripts, clicks, keys and timers, checking the DOM the renderer gets back:
  queries, changes, `innerHTML` and `style`, bubbling and capture,
  `preventDefault`, a throwing listener, the order of microtasks and timers,
  a timer past its second, a form typed into and submitted, focus and
  navigation, budgets and depth, a page that replaces the built-ins, and an
  old page's timers. With a stand-in browser (#172): external scripts in
  order, and `fetch` ([fetch](browser-fetch.md#tests)).
- `ring3-browser-offline-test` (QEMU, 1 and 4 vCPU): one boot opens the
  JavaScript pages.
  - kos:/javascript reports `1 script ran`.
  - The loop and the memory bomb stop at their limits while the page stays.
  - Back during a running script stops its renderer: the script never
    reports.
  - The thrown error is shown with its line.
  - The terminal still answers.
- The same test's DOM boot (#167): kos:/javascript-dom.
  - `DOMContentLoaded` rewrote its text; the order is script, microtask,
    `DOMContentLoaded`, timer; the interval timer counts.
  - Clicks rewrite a button's text; another toggles the page's classes
    (new colours).
  - A key reaches the page's listener.
  - A name typed into the form's field is greeted on submit.
  - Its link opens kos:/javascript, where the old page's timer never
    reaches.
  - On kos:/javascript-loop, whose script stopped, the link still works.

To run them from the repository:

    python3 tools/js_test262.py
    python3 tools/js_math_test.py
    python3 tools/js_dom_test.py
