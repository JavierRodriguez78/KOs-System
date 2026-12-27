# KOs Browser's isolated renderer (#171, phase 2)

KOs Browser runs in two kinds of process. Only the browser process holds
the network, and it never parses HTML or CSS. Every document is drawn by a
renderer process that cannot open files, sockets, windows or a console.
This implements the process split of the [browser ADR](browser-architecture.md)
and reuses the renderer role from the [#154 lab](browser-renderer-isolation.md).

| Process | Has | Does |
| --- | --- | --- |
| Browser (`/bin/browser.uelf`, verified) | its window, the address bar, history, DNS and TCP to ports 80/443 ([HTTPS](browser-https.md)), TLS and the Mozilla roots | fetches, checks URLs and redirects, shows the frames it is given, sends input |
| Renderer (`webrender`, embedded in the kernel) | its private memory and its channel | parses HTML, computes CSS, lays out, decodes the images of `kos:/media`, paints the page, handles focus, scrolling and link hits, runs the page's scripts ([JavaScript](browser-js.md)) and asks the browser for their requests ([fetch](browser-fetch.md)) |
| Kernel | the channel, the one pending frame | starts and stops renderers, copies messages, checks sizes, directions and generations; never reads a page or a pixel |

## Lifecycle

1. For each document the browser calls `KOS_SC_WEB_IPC_OPEN`. The kernel
   gives the document a new generation, empties the channel, stops the
   previous document's renderer within that call
   (`Scheduler::StopWebRenderer`) and flags the request in the browser's
   completion record.
2. The browser's launcher is a kernel thread waiting for the browser in
   `Scheduler::WaitUser`. It sees the flag and runs `web_ipc::Pump`. That
   collects the previous renderer and starts a new one from the embedded
   image. The launcher shares CPU 0 with the desktop, which can hold it for
   a frame (up to about 200 ms under TCG), so nothing that must stop
   promptly waits for it. The new process gets the generation, the channel and the
   browser's user, and nothing else: no terminal, files, graphics or
   network. The serial line logs `web: renderer 0x… for document N`.
3. Before reading anything, the renderer checks that the kernel refuses it
   files, the window, the console, DNS, TCP, entropy, process control and
   `WEB_IPC_OPEN`. If any of these calls got through, it draws nothing.
4. The browser sends `LOAD` (kind, charset, URL, the time for the page's
   `Date`), `VIEW` (viewport size,
   whether the focus is on the page), the document bytes in `DATA` chunks
   of up to 16 KiB, and `END`. Built-in `kos:/` pages travel by name: the
   renderer carries them. Then come `INPUT` messages: scroll, Tab, a click,
   and the keys pressed while the page has the focus (`KOS_WEB_INPUT_KEY`,
   #167): the page's scripts and form fields see them first, then the
   renderer follows the focused link or scrolls. Page Up/Down, Tab, Esc,
   F5, F6 and the Ctrl/Alt chords stay the browser's.
5. The renderer answers each `END`, `VIEW` and `INPUT` with a frame
   (`KOS_SC_WEB_IPC_FRAME`) and then a `STATE`: status, title, scroll,
   focused link, frame number, and how the page's scripts ended. A page
   with scripts sends one more frame and state once they have run, after
   its first frame. After that, each of its timers or events that changes
   the page sends a frame and a state too ([JavaScript](browser-js.md)).
   An activated link, or a script setting `location.href`, comes back as `NAVIGATE`
   with its href. The browser resolves and checks the href itself
   ([URL policy](browser-url-policy.md)), as if the user had clicked it.
   An external script or a `fetch()` comes as `FETCH` (and `CANCEL` when
   aborted). The browser checks the origin and answers with a `REPLY`, then
   the body in `BODY` messages ([fetch](browser-fetch.md#protocol)).
6. The page on screen stays until the new document's first frame arrives.

When the browser ends, however it ends (exit, fault, kill or cancel), the
scheduler stops its renderers at that moment (`Scheduler::NoteEndLocked`).
The launcher then collects them and frees the channel (`web_ipc::Close`). A renderer from an older document gets
`E_CANCELLED` on its next call and ends. While a killed renderer can still
run on another CPU, its completion record keeps it confined. The record is
freed only after the task is gone.

## Limits

- Messages: a 16-byte header plus up to 16 KiB, two in flight each way.
  The kernel checks the version, the exact length and the type for the
  direction (`kos_web_ipc_valid`). It stamps the generation itself.
- Frames: one pending, at most 1280 × 800 XRGB8888. The renderer gets
  `E_AGAIN` until the browser has taken the previous frame.
- Documents: at most 256 KiB reach the renderer. The status line says
  "page cut short" when more was dropped, or when the page had to be cut
  to fit the DOM, CSS or layout budgets.
- Two browsers at once (two channels). The kernel keeps each channel's
  buffers (about 4 MiB, mostly the frame) for the next browser.

## Failure

If the renderer faults, hangs or is killed, the browser shows "The page
stopped: its renderer ended (F5 reloads it)" and keeps working. The
renderer runs with the browser's user, so that user (or root) can see it
in `ps` and stop it with `kill`. The user grants it nothing more: every
other system call is refused before dispatch.

## Tests

- `tools/tests/web_renderer_policy_test.c` (host): the renderer's syscall
  whitelist, and message checks for both directions, lengths, unknown
  types and frame sizes.
- `ring3-browser-offline-test` (QEMU, 1 and 4 vCPU): every built-in page,
  images, history, scrolling, Tab and clicks, all drawn by renderers. One
  more boot kills the page's renderer with `kill` from a terminal. The
  browser must stay alive and report it, and F5 must start a new renderer.
- `tools/browser_https_test.py` (real Internet, manual): public pages
  drawn the same way.
