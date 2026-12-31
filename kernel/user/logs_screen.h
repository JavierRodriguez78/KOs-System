/* Where logs shows the system log (kernel/docs/logs.md): its own window on
 * the graphical desktop, or a kcurses panel in a text console. Both show the
 * same thing: the entries that pass the filters (level, type, boot, text),
 * the one chosen in full, and a summary of the types and levels. */
#ifndef KOS_LOGS_SCREEN_H
#define KOS_LOGS_SCREEN_H

#include "logs_view.h"

enum logs_screen_mode { LOGS_SCREEN_PLAIN, LOGS_SCREEN_PANEL, LOGS_SCREEN_WINDOW };

/* Reads the log again into the book given to logs_screen_run (old_file: the
   rotated system.old). Returns 0, or a KOS_SC_E_* status with the book as
   it was. */
typedef int32_t (*logs_reload_fn)(int old_file);

/* The window when the desktop is graphical, else the panel when this console
   lends one, else plain (the caller prints lines). */
enum logs_screen_mode logs_screen_open(void);

/* Shows the book until Q, Esc or the close button. `selection` holds up to
   `capacity` entry indices. */
void logs_screen_run(logs_book* book, uint32_t* selection, uint32_t capacity,
                     const logs_filter* initial, int old_file, logs_reload_fn reload);

void logs_screen_close(void);

#endif
