# Protected system executables in /bin (#408)

There are three different execution paths: a registered installed system
utility, a private marked KCC .uelf, and an explicitly legacy executable.
Only the first may receive a system utility capability. Protected mode does not
execute legacy .elf binaries and a bare name never falls back to one if the
registered system executable is unavailable or invalid.

## Manifest

The read-only kernel table is derived from
**kernel/include/lib/system_bin_manifest.inc**. Each row records a canonical
command, exact full VFAT path, up to two optional bare-command aliases, positive contract
version, ELF32/i386 format, capability, trusted embedded image and build
availability. The first entry is portcheck, /bin/portcheck.uelf, no alias,
version 2, root-only TCP diagnostics, matching dedicated embedded portcheck ELF. Traceroute (#410) has its own standalone
ELF32/i386 image and /bin/traceroute.uelf path, no alias, version 1, and the
TraceDiagnostic role. Its immutable reference is distinct from hello-user.
It remains Ring 3 in explicitly selected LEGACY boot mode as before. This
is a migration mechanism; other bundled commands retain their existing
behavior until their respective issues are implemented.

Name and alias lookup is ASCII case-insensitive, and path lookup is matched
against an exact normalized absolute path. An arbitrary basename, FAT short
alias, private lookalike or .elf does not identify a system utility.
Compile-time validation rejects duplicate names, aliases and destinations.
Future migration must remove conflicting shell/bundled command spellings
before registering the same name. Aliases are shell names, not extra copies or file aliases.

The seed builder consumes the same rows via tools/system_bin.py, accepting
--system-bin NAME ELF for an explicitly selected build artifact. Only known
names and regular ELF32/i386 ET_EXEC files are accepted. CMake lists those
selected by the current profile. No writable disk manifest or user-supplied
path controls permissions.

## Launch and update

The launcher reads the selected file once, checks the reported size and every
byte against the matching trusted embedded ELF, then prepares the exact same
buffer with the Ring 3 ELF loader. A matching name is insufficient. Only after
successful preparation may the normal foreground/root policy assign the
diagnostic role, with the original LAN and entropy restrictions unchanged.
Private marked KCC executables retain their separate loader, uid and no system
role. Missing, stale, malformed or tampered binaries fail closed.

The normal image rebuild generates a **new seed**, atomically; initialization
keeps an existing runtime disk untouched. When updating a persistent disk,
install the matching system binary from the trusted new image via an authorized
offline update. An old binary fails integrity verification rather than running
with the new kernel's privileges. There is no automatic overwrite or fallback.
The existing /bin write protection remains in force.

## Tests

- tools/tests/system_bin_manifest_test.cpp validates lookup, ambiguity,
  private/legacy names, byte integrity and architecture.
- tools/tests/system_bin_seed_test.py validates manifest parsing and selection,
  wrong formats and persistent disk preservation.
- Normal portcheck-test exercises text/graphical on-link and routed fixtures, no-grant
  checks, tampered/missing files, real CPL3 (name and absolute path), private
  homonym and legacy refusal with 1 and 4 virtual CPUs, using disposable images.

Traceroute uses the same bounded kernel DNS/ICMP/UDP broker and tracked route
map (including default hop geolocation and --no-geo). The installed image is
verified before DNS resolution, and the trace role only assigned after ELF
preparation. No old traceroute.elf or duplicate tracerouter is accepted.
The ring3-traceroute-test covers name/path, private lookalikes, missing and
foreign ELF, no-grant calls, DNS, timeout, cancellation, and the graphical
world map with UDP retry and geography on a private simulated network.

## Offline browser (#411)

The existing protected browser engine is installed as /bin/browser.uelf
with an independent integrity reference and Capability::None. The exact
desktop entry and legacy builtin:browser alias both call that file via
the same manifest launcher as the terminal. An old, missing or different
ELF is rejected; no embedded execution fallback. The normal per-process
graphics ABI is sufficient and no additional file, network, TLS or script
privilege is assigned. Local pages, HTML/CSS, image bytes and session
history remain in Ring 3. Upgrade existing disks offline from a matching
trusted seed; no automatic replacement of user data.

## KCurses demonstration (#412)

KCurses installs a dedicated /bin/kcurses.uelf on new seeds. The historical
kcurses_demo and kcursers_demo shell spellings resolve the same entry (no
additional executable or legacy build). ForegroundConsole is granted only
after verification and ELF preparation, to the currently attached terminal;
captured or background output gets no console surface. The SDK remains
shared with top, help and portcheck. The KCC educational example remains
independent and does not receive the system panel privilege.

## Dynamic help catalog (#413)

The protected /bin/help.uelf uses the verified foreground console role only
for interactive launches. Name, exact path and list/detail output use a
single executable, no embedded fallback. Its launch-time catalog snapshot
uses the same immutable manifest and image-verification function as the
launcher, and uses the actual bundled routes plus per-sheet shell metadata.
An alias inherits its canonical file's availability. The status of a stub,
missing/foreign binary or disabled profile is not reported as installed.
Requirements remain separate from the route state; no examples are run.

## KCC protected compiler (#414)

The normal and fixture seeds install /bin/kcc-user.uelf from the existing
protected KCC build, carrying its runtime, headers and libgfx3d sources.
Name and exact path share the manifest ProjectCompiler role. The kernel
normalizes the requested .uelf output in the authenticated user's private
directory before loading; only after full byte verification and successful
ELF preparation does it assign that exact publication target. A user ELF
cannot request this grant or change the destination, and the publication
syscall still checks the marker, image layout, UID and existing output.
The original 300-second timeout, captured diagnostics and text/graphical
IDE F5/F8/F9 workflows are unchanged. No fallback to the embedded copy
or the legacy compiler. The explicitly chosen LEGACY shell can still
invoke this protected compiler; this does not change legacy KCC policy.

## Private execution frontends (#415)

Both normal and fixture seeds install /bin/runuser.uelf and
/bin/run-kcc-user.uelf. The former uses the existing Ring 3 demo image
(including the build-specific test probes). It is no longer a shell
builtin and the kernel coordinator verifies the installed bytes before
preparing that exact image; it retains the demo's argv, stdin and exit
display. Diagnostic fixture-only grants remain compile-time opt-ins and
are not available to a captured or background launcher.

The second is a small standalone Ring 3 frontend. It packs the already
parsed arguments into a bounded NUL-separated version-1 execution request
(KOS_SC_EXEC_REQUEST). Only the verified frontend gets a one-shot request
grant. The scheduler copies the request, and the original kernel caller
collects it only after successful exit and reaping; faults, cancellation
and unsuccessful exit discard it. No user pointer or requested identity is
retained. The caller's UID, GID, cwd and terminal/window are snapshotted;
a changed session or terminal is rejected. The broker then applies the
existing private-path and marked-ELF checks and launches the child with
fresh ordinary permissions. The same wait, captured/streamed stdout,
exit status and foreground cancellation semantics are preserved. No
system privilege is inherited from the launcher and arbitrary user ELFs
cannot submit requests. Missing or foreign system images fail closed.

## Process inventory (#416)

Both seeds install ps.uelf and threads.uelf in /bin. Bare names and exact
paths resolve through the same verified manifest without additional grants;
no shell fallback prints kernel task lists. Both ELFs use PROCESS_INFO
(UID) and PROCESS_LIST ABI v1 (1040-byte bounded snapshot shared with top).
The PID is decimal, the scheduler thread ID is hexadecimal, CORE is the CPU
running the task, else the last one (`-` before its first run), AFF is where
it may run (#325: `any`, `mig` for Ring 3 migration, or the one allowed CPU
number), STATE is the monitor state, and TICKS are accumulated
runtime ticks (100 Hz). Each current isolated process owns one scheduler
thread. Even root sees only its own UID in these tools, matching top; kernel
threads and other users are not exposed. The graphical system process manager
is a separate administrative interface. No process control is granted.

## Process control (#417)

kill.uelf, suspend.uelf and resume.uelf are independent Ring 3 programs in
both seeds. Accept a public decimal PID from ps, or the hexadecimal task ID
from threads (optional 0x). Zero, malformed numbers and overflow are rejected.
A verified image launched explicitly in the foreground has one operation
bound to the parsed PID and its authenticated UID. Root may administer other
authenticated Ring 3 processes; standard users only their own. No arbitrary
program, captured launch, stale ID, unauthenticated fixture or kernel thread
can obtain control. The legacy kernel process table also refuses kernel-thread
control in protected mode. IDs never recycle within a boot; exhaustion
fails closed, and IDs are not persistent across reboot.
Suspend requests are asynchronous on an executing CPU; use ps to confirm
stopped. Resume may cancel a pending stop or restore a stopped task's original
sleep deadline; a terminated or incompatible state is rejected. Kill uses
the normal cancellation/reaper path. Exit codes: 0 accepted, 1 usage, 2 output
failure, 3 incompatible state, 4 unavailable target or denied, 5 other error.

## Sleep and yield (#418)

Both seeds install sleep.uelf and yield.uelf. sleep takes exactly one decimal
millisecond value between 0 and 60000 (inclusive). Zero is immediate; positive
intervals round up to 100 Hz scheduler ticks plus one phase-margin tick.
The child uses SLEEP_TICKS in blocking chunks of at most 100 ticks, without
polling or spinning; its parent waits for completion (65 second deadline).
Other terminals remain responsive. Foreground Ctrl+C cancels the sleeper
without giving the program terminal input, and the normal reaper releases it.
A bare yield is deliberately a shell operation: it yields the actual shell
thread once. An explicit /bin/yield.uelf yields its own Ring 3 thread once.
A missing yield.uelf cannot disable the bare shell operation. Both utilities
have no privileged syscall capability, and missing or substituted binaries
are refused by the normal manifest.

## Network diagnostics (#419)

Both seeds install netstats.uelf and rxsnap.uelf, with no privileged
capabilities. E1000_STATS (ABI 1 opcode 93, schema version 1) returns
exactly 100 bytes of cached software counters (size, version, flags,
reserved zero, link/recovery, TX and RX counts). Inactive adapter means
zero flags/counters. No read modifies hardware, reads descriptors or
reclaims packets. The RX summary contains no raw addresses, payloads,
identifiers or register values. Counter snapshots are valid for normal
users and root alike. The bare rxsnap command explicitly in LEGACY mode
retains its old kernel-only maintenance route; /bin/rxsnap.uelf always
selects the safe executable.

## CPU telemetry (#420)

cpustat.uelf is installed in both seeds. CPU_SAMPLE (94, ABI 1, 440-byte
schema 1) returns a single coherent copied sample: size, version, history
count, sequence, aggregate metrics, detected/online/valid masks and up to
16 per-core busy, idle and background tick deltas and percentages. No task
identities, pointers, APIC IDs, private input contents or quota mutation.
The online core counters are read together under the scheduler lock;
offline or unmeasurable windows are marked, never fabricated. A requested
sequence that has expired returns E_NOT_FOUND. Empty initial history
returns E_AGAIN. cpustat N reads history; cpustat stream S uses bounded
sleep syscalls and is cancelable with Ctrl+C in its own foreground
terminal. The historical passive serial recorder is separately requested
as cpustat record S (0 stops, maximum 3600); its one-shot exact grant is
root-only and derived from the verified image, not its name. It changes
only a serial logging deadline, never the scheduler or background quota.

### `cpuload` (#421)

Both the command and `/bin/cpuload.uelf` resolve through the verified manifest.
The terminal broker launches only fixed Ring 3 workers with bounded count and
deadline; no kernel load thread or public process creation syscall is added.
`cpuload stop` cancels only the caller's load. See [CPU telemetry](cpu_telemetry.md).

### CPU model observer (#422)

`cpumodel` and `/bin/cpumodel.uelf` use the same FP32 C++ reference model in a protected process. `test` runs the original fixed and variable-shape reference checks; `file ABSOLUTE_PATH` scores a validated model file without installing it. The model uses a bounded private buffer (up to 1,048,576 parameters plus normalization and scratch), a read-only owned handle and the public telemetry snapshot. Root can read files with the existing root read-only policy; other users retain their normal file scope. No model, quota or scheduler control syscall is added. Unknown or extra arguments fail.

### CPU administration (#423)

`cpuquota` and `cpuadapt` are installed as dedicated ELF32 Ring 3
executables at `/bin/cpuquota.uelf` and `/bin/cpuadapt.uelf` in normal
images. Both bare names and exact paths use the verified manifest. Status
and bounded logs are available to authenticated users; model paths are
redacted outside root. Only a verified foreground root invocation may
change policy. The kernel parses and binds the exact request from the
terminal, not any arguments supplied through the syscall. CPU_ADMIN (98,
ABI 1) submits a one-shot request without arguments. The trusted launcher
acts only after the child has exited successfully and been reaped; fault,
cancellation, replacement images, private ELF programs, renderer and
captured/queued mutation requests cannot apply a change.

The existing quota controller owns all changes: 20–100%, five permitted
percentage-point actions (-10, -5, 0, +5, +10), 5-second cooldown and bounded 1–60 second leases. Off
restores 100% and cancels a sweep even if immediately re-enabled. The
existing rule pilot remains opt-in and cancels an outstanding manual sweep;
observe/off restore its normal quota.
Untrained model activation remains refused. No training or model activation
is performed by default; all changes are transient across reboot.


### GPU inventory and triangle (#424)

`gpuinfo` and `gputri` are dedicated ELF32/i386 executables installed in
normal images. The inventory receives one bounded (3704-byte) snapshot
from the verified launcher through GPU_REPORT (99, ABI 1), including
the existing full virtio-gpu report. It does not expose MMIO, DMA
addresses, raw device control, or another process's buffers. Unknown
or absent host acceleration is reported honestly. `gputri` uses the
existing protected 2D/3D APIs with its own colour buffer, window and
context. Auto selects the available device or CPU; `--hardware`
refuses missing 3D and `--software` forces the CPU. Space toggles the
triangle; Escape/close releases resources. `--seconds 1..60` is a
bounded timed demo. Native AMD/NVIDIA drivers remain separate (#299).


### Scene comparison (#425)

`/bin/gpuscene.uelf` runs the shared boot-test geometry with texture,
depth, culling and modulation via libgfx3d. Its 320×120 owned surface
compares identical 160×120 scenes: selected device/CPU to the left,
CPU reference texture to the right. Both use the same angle and scene
description. It reports CPU reference checksum/pixel count, per-frame
CPU and selected-backend draw, composition and presentation times.
No GPU buffer is directly mapped or read by the program; the existing
driver boot check compares pixels and QEMU screenshot tests verify the
visible halves. CPU fallback additionally verifies the reference copy.
Escape or window close cancels, Space pauses, `--seconds N` provides
a bounded run. Explicit hardware mode requires a usable virtual device;
native physical GPU support remains separate.

### Protected GPU compute benchmark (#426)

`gpucompute` and `/bin/gpucompute.uelf` now run the same verified ELF32
in either terminal. Normal protected mode never calls the old shell
benchmark. The executable parses a fixed recipe, computes a private CPU
matrix reference, requests the GPU operation, polls the result, compares
it and presents the timings. The CPU reference runs in Ring 3; synthetic
model mode uses the existing bounded model CPU/GPU contract in the broker.
Neither changes the active model, quotas, affinity or scheduler policy.

- `gpucompute [memory|posted|model|latency 0|latency 1] [--size N] [--layers N] [--runs N]`
- Matrix side 8–64, multiple of 4; 1–3 layers; 1–4 samples. Model uses
  synthetic 6-N-5 (N ≤32, two layers). No arbitrary files, weights,
  shader programs, MMIO or raw GPU addresses.
- Memory mode checks weights read back intact; posted mode uses the
  asynchronous LayerProduct ticket path. Latency mode samples periodic
  inferences; the reported step time excludes the interval between samples.
- When no usable float-texture VirGL is available, the CPU reference
  executes and reports CPU explicitly. A device operation failure is not
  labelled a successful GPU computation. Host software rendering remains
  labelled as such; physical acceleration cannot be verified in the guest.
- One request per integrity-verified foreground launch, identity-bound
  scheduler mailbox; return only copied scalars and private output values.
  Ctrl+C or closing the terminal cancels the exact child. The broker
  checks the child's lifetime and deadline between bounded driver steps,
  closes its context and discards a result from a terminated child.
  The legacy full-size benchmark remains available only through the
  explicit LEGACY graphical boot entry for the offline research tools.

### Presentation utilities (#427)

The installed `gfxinfo.uelf`, `logo.uelf` and `logo32.uelf` are verified
ELF32/i386 executables without special manifest capabilities. Both shells
resolve bare names and explicit `/bin/…` paths. `gfxinfo` reports only
public display dimensions, bits per pixel and availability; it never
reports physical framebuffer addresses or reads pixel memory.
`logo` writes the existing logo as bounded text art to its own console.
`logo32` presents the original logo's downsampled colors in a private
XRGB8888 window using the ordinary Ring 3 surface API (max 320×240).
Escape, desktop close, cancellation and process cleanup release its
window; in text mode it reports unavailable graphics and prints the
text rendition, never writes the global framebuffer. No arguments are
accepted. The original boot/logo drawing remains a kernel-internal
presentation service; unrelated legacy graphics administration is not
part of this issue.

### Private graphics controls (#428)

gfxinit opens a protected preview of the original logo; it never
reinitializes video hardware. gfxclear [RRGGBB] fills a private
240×160 surface (default black, exact six hexadecimal digits, optional
0x prefix). Both return an error without a graphical desktop and close
with Esc or the window close button. The shell's own clear continues
to clear its console only. No command exposes framebuffer addresses,
draws over other windows, or replaces the desktop.

cursor queries the effective pointer style. The explicit form
cursor crosshair --confirm or cursor triangle --confirm changes
the software pointer only for an integrity-verified foreground root
invocation on the GUI. A hardware cursor does not support crosshair;
the command reports that limitation without modifying the device.
Ordinary users, private executables and unconfirmed mutations cannot
change the global cursor. All three are installed as ELF32/i386
protected binaries, with no legacy framebuffer fallback.

### Protected mouse diagnostics (#429)

`/bin/mousedbg.uelf` reports device presence, absolute/relative mode and wheel support,
without raw bytes, mouse coordinates, button presses, event counters, or other sessions'
input. The former raw packet logging command is intentionally unsupported.

`/bin/mousespace.uelf` reports logical and framebuffer dimensions. `mousespace auto`
only previews the suggested profile. A verified root foreground graphical terminal
may use `mousespace auto --confirm` or `mousespace 1600 1000 --confirm` to change the
current desktop session. Strict dimensions (320–8192 by 200–8192) must also be
between half and four times the framebuffer on each axis. Invalid requests,
unprivileged callers and foreign executables cannot change the pointer.
Calibration remains temporary; each login/logout restores the boot baseline
and invalidates old grants. No write to /etc/mouse.cfg is issued by these commands.

### Audio diagnostics (#430)
`hdainfo` and `hdatone` resolve to verified installed ELF32 images, in both
protected and legacy shells. No new privileged launcher role is assigned.
`hdainfo` reports the service's output device name, formats, rates and channels;
without an available PCM output it says so, never asserts hardware is working.
`hdatone [HZ [MS [--volume 0..25]]]` plays a bounded PCM triangle tone
(20–20000 Hz, 1–60000 ms, default 440 Hz/2000 ms/10% peak amplitude).
The foreground terminal may cancel with Esc/q; completion drains and closes
the stream, cancellation discards queued sound and closes it. A deadline also
bounds stalled playback. The internal raw HDA self-test remains available
through its existing explicit boot fixture, not the shell.

### Session pipe catalog (#431)
`pipes`, `mkpipe NAME [256..8192 bytes]`, and `rmpipe NAME` are verified
installed Ring 3 ELF32 applets in text and graphical terminals. The protected
PipeManager pool holds eight actual reusable Pipe slots per active login,
logically bounded to 64 KiB total. Names are exact, 1..31 ASCII letters,
digits, hyphens or underscores; `shell-input` is reserved for the kernel.
No pointer, legacy pipe ID, payload or raw PipeAPI is exposed. Root has the
same session boundary and quota. Creation persists across short-lived
commands in the current login, removal releases the slot, and successful
login/su/logout clears all eight and invalidates the old epoch. Kernel raw
pipes are separate and unaffected. Subsequent IPC work can add scoped
payload operations; this issue adds only lifecycle and safe catalog metadata.

### Session message queue catalog (#432)
`mqueues`, `mkmq NAME [1..64 messages] [1..1024 bytes]` and
`rmmq NAME` are verified Ring 3 ELF32 applets in both shells. Defaults are
64 messages of 256 bytes. Each queue is limited to 16 KiB logical payload
capacity, with a combined 64 KiB budget and at most eight queues per active
login. A successful removal releases both its slot and reservation.
Names are exact, 1..31 ASCII letters, digits, hyphens or underscores.
The existing MessageQueueManager owns a fixed pool of actual reusable
MessageQueue objects separate from raw kernel queues. No per-command kernel
allocation, pointers, raw IDs or payloads are exported. Root and other UIDs
have the same session-scoped quota; login/su/logout clears the catalog and
invalidates stale contexts. The protected data plane is provided by #433.

### Authenticated message payloads (#433)
`mqsend NAME PID|0 MESSAGE` and `mqrecv NAME [1..1024 bytes] [--wait 1..30000 ms]`
run as verified ELF32 Ring 3 applets in both shells, with no raw fallback.
Zero means the next authorized receiver of the same queue, not a duplicated
broadcast. A nonzero isolated PID must refer to a live process of the same UID
and authenticated session. The kernel supplies the sender identity. Delivery
preserves exact bytes and FIFO among messages matching the recipient; no
partial receive or eviction on a too-small buffer. The terminal escapes
nonprintable bytes. Default receive is nonblocking; optional bounded wait
may cancel with Esc/q, with no pending kernel handle or reservation.
Existing MessageQueue FIFO nodes use a boot-reserved reusable backing
store (8 x 16 KiB plus bounded node metadata); no per-message heap
allocation. Reaping a recipient releases its targeted messages; broadcast
messages persist for an authorized receiver. Session change clears all.

### whoami (#434)

`whoami` and `/bin/whoami.uelf` print the authenticated process account name in both consoles. The verified ELF32 runs in Ring 3 with no additional capability. The kernel captures the account name with UID/GID at launch, not from argv, the global current login at query time or the account file. Arguments, including an alternate user name, are rejected.

### adduser and passwd (#435)

Verified Ring 3 executables, foreground only, no password in argv. Root creates an ordinary account or resets a password; another user can only change their own with the current password. Hidden prompts use the exact foreground console. The kernel accepts one bounded copy-only request and applies it in the parent only after successful exit and renewed session checks. No account-file access, hash or salt in the ABI.

### su and logout (#436)

`su NAME` and `logout` are dedicated manifest-verified ELF32 Ring 3
frontends (also `/bin/su.uelf NAME` and `/bin/logout.uelf`). The
authenticated text shell alone can apply the one-shot session result;
`su` asks for the password without echo and accepts no password argument.
Incorrect credentials, Escape and nonmatching images do not change the
login. Logout releases protected session IPC, mouse state, and live
children owned by this shell's authenticated epoch. GUI terminal tabs
cannot change the desktop-wide login; the desktop login/logout UI remains
the supported route until independently authenticated terminal sessions
exist. See [user management](user_management.md).

## Command aliases (#437)

New seeds contain exactly one verified directory-listing image,
`/bin/ls.uelf` (ELF32/i386). `ls`, `dir`, and the normalized absolute
canonical path launch that same executable with identical arguments and
read policy. Its immutable DirectoryRead role retains the former root-only
read grant; ordinary users obtain only ordinary file permissions. No
additional image or legacy fallback is used. Missing or different bytes
fail closed for all three spellings.

`clear` / `cls` remain shell-owned operations: they clear the current
console's screen and its scrollback, never another terminal's. `hello` /
`neofetch` remain one shell-owned system summary (no new device privilege).
Both pairs are resolved through a shared collision-checked alias table;
help distinguishes these internal aliases from installed Ring 3 aliases.
The new seed no longer builds or installs hello.elf, clear.elf or ls.elf.
Bare retired filenames and exact normalized /bin legacy paths are rejected
even in explicit LEGACY mode. Private files do not become system commands.

## System log viewer

`/bin/logs.uelf` (`logs`, or the desktop's System Logs entry) has the
LogRead role, bound to its own image and name. After verification it gets
the same root-only read grant as `ls` and `cat`, so it can read
`/var/log/system.log` and `system.old`; other users see "access denied".
Without `--text`, `--summary` or `--help`, a foreground launch also gets the
console's keys, the kcurses panel in a text console, and no time limit while
its window or panel is open; captured output keeps the normal limit. See
[logs](logs.md).

## Web server

`/bin/webserver.uelf` (`webserver`) has the TcpServer role, bound to its own
image and name, and is built where the portcheck profile is. After
verification it gets the kernel's TcpWebServer TCP grant, from any user:
127.0.0.1 for everyone, the LAN address, 0.0.0.0 and ports 80/443 for root
only. `serve` publishes a read-only site: .html, .htm and .css from a folder
in the caller's home or /srv, through the kernel's web root calls
([webserver-static](webserver-static.md)). `serve`, `listen` and `selftest`
in the foreground have no time limit and stop with Ctrl+C. See
[tcp-server-listen](tcp-server-listen.md).
