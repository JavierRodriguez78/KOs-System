# The protected KOs help catalog

On the text shell or graphical terminal, run `help` or `/bin/help.uelf`. Use Up and Down,
Page Up and Page Down, Home and End to navigate. Press Enter to open a
command sheet and Escape to return. Press `/` to filter by command name
or category, Enter to keep the filter, and Escape to clear it. Q or F10
returns you to your terminal with the existing history intact.

Every sheet contains purpose, supported usage, an example, requirements
(such as root, graphical terminal and hardware) and actual launch state.
The state describes the registered execution route, not a promise that the
hardware, arguments or other runtime preconditions will succeed. Long sheets can scroll on a smaller viewport. Selecting an
entry or reading an example does not execute it.

Use `help top` for one sheet in plain text, or `help --list` for the
catalog with the state of each command, without a panel. A captured or background `help` uses that same
plain-text list. The legacy shell retains its previous help; the protected
app does not run with a legacy fallback.

The catalog is maintained in `kernel/user/help_catalog.inc`. It covers
built-in shell commands, registered diagnostics, bundled applets and
known aliases. At each invocation the kernel snapshots the manifest and
verifies each registered file once, including all of its aliases. The
verified help ELF receives a bounded versioned argv snapshot, not a new
syscall or authority. Missing, mismatched and disabled binaries are shown
explicitly; built-in, embedded Ring 3, other-console, root-only and legacy
routes are distinguished. The SSH server stub is always marked unimplemented.
The catalog only reads known system paths and never executes the examples.
You can run your own isolated executables, but KOs does
not infer usage or examples for files installed by the user. Some
entries describe intentionally unavailable legacy/experimental features
and say so explicitly.

Run `cmake --build build --target ring3-help-test` to check catalog
coverage and the real interactive and text paths on both consoles.
