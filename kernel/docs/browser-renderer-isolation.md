# Isolated renderer laboratory (#154)

> KOs Browser now uses this role for every page: see
> [the browser's isolated renderer](browser-renderer-ipc.md) (#171). This
> page describes the original fixture lab, which still builds with
> `-DKOS_WEB_RENDERER_LAB=ON`.

The ordinary offline browser remains unchanged. This milestone adds a
separate protected document worker and an opt-in fixture broker, not public
HTTPS or a remote browser. The browser's production UI-to-renderer transport
and bounded frame/asset messages belong to the integration milestone #171.

## Role, lifecycle and policy

- A trusted foreground broker creates a fresh ELF32 address space for each
  document. It assigns a nonzero document generation and origin token in
  the kernel-only context. The laboratory uses two distinct fixture origins.
  Strings supplied to the worker are copied into its initial argument
  stack, limited by the loader (127 bytes per argument). They carry no
  credentials, file or window handles.
- The worker parses HTML and computes CSS in its own bounded buffers using
  the same local parser and cascade as the offline browser. No HTML/CSS
  parsing occurs in the kernel.
- The syscall dispatcher rejects every opcode except ABI discovery/info,
  yield, sleep, uptime, exit and the dedicated reply. File reads/writes,
  console, graphics, raw/managed network, entropy, system inventory and
  process control are denied before dispatch, including future opcodes.
  A normal program cannot acquire this role or call its reply operation.
- Reply ABI v1 carries exactly 28 bytes: version, document, origin, status,
  node count, string-pool bytes and styled-node count. No pointers or
  handles. The kernel checks the exact length and user address, caller's
  actual process and generation/origin, valid status and bounds; only one
  response is accepted. Copy is into the existing per-child completion
  storage. The owning broker receives it only on successful exit, validates
  it again and reports a fixed diagnostic rather than printing child bytes.
- The broker starts two isolated documents, then a worker that touches a
  supervisor page and one that exceeds a finite deadline. Fault, timeout,
  termination and new-document recovery use the existing Ring 3 lifecycle.
  A new worker has fresh private globals and a new response token.

This is a fixed-fixture proof of the document isolation boundary.
It deliberately does not implement a general process-spawn syscall,
cross-origin resource fetching, interactive JS, or a full frame transport.
Public navigation remains disabled; #171 must reuse the isolated role and
supply bounded viewport/frame/asset IPC, with cancellation tied to the
window/document generation. A lab pass is not approval for public HTTPS.

## Reproduce

    gcc -std=c11 -Wall -Wextra -Werror -I kernel/include tools/tests/web_renderer_policy_test.c -o /tmp/web-renderer-policy
    /tmp/web-renderer-policy
    cmake -S . -B /tmp/kos-renderer -DKOS_TCP_LWIP=ON -DKOS_USER_NET_WEB=ON -DKOS_WEB_RENDERER_LAB=ON
    cmake --build /tmp/kos-renderer --parallel 4 --target iso diskimg
    python3 tools/browser_renderer_test.py /tmp/kos-renderer/mykernel.iso /tmp/kos-renderer/images/kos-seed.img

Use the disposable QEMU image with no NIC. The opt-in foreground command
is `web-render-lab`; no ordinary user file can assign its kernel role.
The automated tests run both consoles on 1 and 4 vCPU, test an ordinary
ELF trying to forge a reply, and verify recovery to the interactive shell.
