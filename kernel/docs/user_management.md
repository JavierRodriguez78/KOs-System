# User Management Service

Overview:
- Provides in-memory user accounts and a superuser (`root`, UID 0)
- Minimal authentication using FNV-1a hashing (development only)
- Shell integrates user context in prompt and commands

Service:
- Name: `USER`
- Starts at boot and bootstraps `root` (password: `root`) and `user` (password: `user`)
- APIs: add/delete user, set password, authenticate, login/logout, query current user

Shell Commands:
- `whoami` — verified Ring 3 executable in /bin; shows its own authenticated account
- `su <user>` — authenticate with a hidden password prompt (text console)
- `adduser <user>` — add user (root only)
- `passwd [user]` — change password (root or the target user)
- `reboot`, `shutdown` — guarded; require root

Prompt:
- Displays `user@kos:<path>$` or `root@kos:<path>#` (root uses `#`)

Notes:
- Password hashing is non-cryptographic; replace with stronger hashing when crypto is available.
- Accounts persist in the kernel-owned /etc/users.cfg; no password is supplied as a command argument. The verified Ring 3 frontends use hidden prompts; non-root changes require the current password. Existing salted password hash format is unchanged and is not a modern password KDF.

### Session frontends (BIN #436)

The installed, verified ELF32 frontends `/bin/su.uelf NAME` and
`/bin/logout.uelf` run at Ring 3 in the authenticated **text shell**.
The password is read through the foreground console, is not echoed, and is
never accepted as an argument. Escape or incorrect credentials leave the
current identity unchanged. The account mailbox accepts exactly one matching
request from the granted child; the launching shell checks the live UID/GID,
name and session epoch after successful exit before calling the existing
authentication/session service. Logout clears session IPC and mouse state
through that service, retires live children matching the shell owner, UID and
session epoch, and shows the login screen. Secret request buffers are
wiped on consumption/cancellation.

Desktop login is presently global. Graphical terminal tabs cannot safely
change that identity independently: both commands are refused there, including
explicit paths, rather than logging out the desktop or changing another tab.
Use the desktop's existing login/logout UI. Independent graphical terminal
identities require a separate session-model change.
