#ifndef KOS_HELP_STATUS_H
#define KOS_HELP_STATUS_H
/* Launch-time metadata only, never a capability. One ASCII code per catalog row.
   No syscall, writable manifest or path supplied by the program. */
#define KOS_HELP_SNAPSHOT_PREFIX "H1:"
#define KOS_HELP_INSTALLED 'I'
#define KOS_HELP_ALIAS 'A'
#define KOS_HELP_MISSING 'M'
#define KOS_HELP_INVALID 'V'
#define KOS_HELP_DISABLED 'D'
#define KOS_HELP_EMBEDDED 'E'
#define KOS_HELP_SHELL 'S'
#define KOS_HELP_SHELL_ALIAS 'B'
#define KOS_HELP_OTHER_CONSOLE 'C'
#define KOS_HELP_LEGACY 'L'
#define KOS_HELP_STUB 'N'
#define KOS_HELP_PRIVATE 'P'
#define KOS_HELP_ROOT 'R'
#define KOS_HELP_UNKNOWN 'U'
#endif
