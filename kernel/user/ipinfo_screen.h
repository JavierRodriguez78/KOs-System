/* Where ipinfo shows its report (kernel/docs/networking.md#ipinfo):
 * its own window on the graphical desktop, a kcurses panel in a text
 * console, or plain lines (--text, or output that is captured). The window
 * and the panel draw ipinfo_view.h's lines, as the report grows, and scroll. */
#ifndef KOS_IPINFO_SCREEN_H
#define KOS_IPINFO_SCREEN_H

#ifndef LIBC__STDINT_H
#include <stdint.h>
#endif

enum ipinfo_screen_mode { IPINFO_SCREEN_PLAIN, IPINFO_SCREEN_PANEL, IPINFO_SCREEN_WINDOW };

/* Chooses where to show the report: the window when the desktop is
   graphical, else the panel when this console lends one, else plain. */
enum ipinfo_screen_mode ipinfo_screen_open(int text_only);

/* Draws the report as it is so far, with what ipinfo is doing now, and
   takes the keys pressed meanwhile (scrolling, Q). */
void ipinfo_screen_show(const char* report, uint32_t length, const char* status);

/* Q, Esc or the window's close button: stop asking, and leave */
int ipinfo_screen_cancelled(void);

/* The finished report, until Q, Esc or the close button */
void ipinfo_screen_wait(const char* report, uint32_t length);

void ipinfo_screen_close(void);

#endif
