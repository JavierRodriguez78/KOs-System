# KOs Browser: offline prototype

In the protected graphical desktop open **A → KOs Browser**, or type
**browser** in a graphical terminal. Both launch the same embedded Ring 3
ELF32 program. There is no legacy executable. Since #171 it also opens
public web pages over HTTPS: see [read-only HTTPS navigation](browser-https.md).
Every page, the bundled ones too, is drawn by its own
[isolated renderer process](browser-renderer-ipc.md).

The window opens maximized: it fills the desktop's work area (the screen
less the taskbar, its title bar kept) and the page, address bar and status
line follow its size, up to 1280 × 800 ([maximized windows](gfx_api.md#maximized-windows)).
On a desktop without maximized windows it opens at 320 × 240, as before.

The address bar accepts the bundled pages: **kos:/home**, **kos:/guide**,
**kos:/about**, **kos:/media** and **kos:/javascript** (with a page its
script changes, kos:/javascript-dom, and three demos of a script's limits). The media page contains [Spanish text
and synthetic PNG/JPEG assets](browser-media.md). The app resolves relative links using the
[URL policy](browser-url-policy.md) but resolves pages from its own fixed
table, not by opening files. Its built-in HTML and CSS are drawn by the
[2D fixture layout](browser-layout.md). HTTP(S) addresses are fetched over
the network ([browser-https.md](browser-https.md)). Filesystem URLs and unknown
pages are rejected. The bundled pages' scripts run in the page's renderer,
with the language and the page's DOM, events and timers, in bounded time
and memory: see [JavaScript](browser-js.md). Web pages run theirs too,
and load scripts and data from their own origin only ([fetch](browser-fetch.md));
the built-in pages fetch nothing.

Click links and toolbar buttons or use **Tab / Shift+Tab** and **Enter**.
**Ctrl+L** clears and focuses the address; **Alt+Left / Alt+Right** walks
the existing history. **F5** reloads and **Esc** stops pending navigation
(on a loaded web page, its scripts' requests).
Scroll with **Page Up / Page Down**, the arrow keys outside the address bar,
or the side arrows. **F6** changes the internal viewport width and
reflows the text. The graphics ABI does not expose a mouse wheel or a
client-size event.
The title-bar close button releases the window, and a new process starts
at the home page. History holds at most 16 pages in memory and is never
stored to disk.

From a host with QEMU and mtools installed:

    cmake -S . -B /tmp/kos-browser
    cmake --build /tmp/kos-browser --target ring3-browser-offline-test

The test starts a disposable protected VM with the network card disabled,
at one and four vCPUs. It uses real input and the resulting framebuffer.
It also kills the page's renderer from a terminal: the browser must stay
alive and say so, and F5 must draw the page again. A third boot runs the
JavaScript pages: the language check, a loop and a memory bomb that stop at
the page's limits, a page left while its script runs, and a thrown error.
Without trusted entropy, an https:// address reports "HTTPS unavailable".

### Installed executable (#411)

The normal FAT32 seed contains the verified ELF32 /bin/browser.uelf. Start it
from the desktop menu, with browser, or with /bin/browser.uelf from a
graphical terminal. Use browser --help to check actual Ring 3 execution.
All three entry points use the same installed image and protected loader.
The launcher rejects missing, stale and substituted binaries, including a
private lookalike. The bundled pages, images and session history are
the same whichever way it starts. Existing
disks require the matching executable from a trusted new seed; the build
does not overwrite a persistent disk.
