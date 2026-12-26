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
- `su <user> <password>` — login as user
- `adduser <user>` — add user (root only)
- `passwd [user]` — change password (root or the target user)
- `reboot`, `shutdown` — guarded; require root

Prompt:
- Displays `user@kos:<path>$` or `root@kos:<path>#` (root uses `#`)

Notes:
- Password hashing is non-cryptographic; replace with stronger hashing when crypto is available.
- Accounts persist in the kernel-owned /etc/users.cfg; no password is supplied as a command argument. The verified Ring 3 frontends use hidden prompts; non-root changes require the current password. Existing salted password hash format is unchanged and is not a modern password KDF.
