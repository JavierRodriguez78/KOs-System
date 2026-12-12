#ifndef KOS_LIBC_KEYS_H
#define KOS_LIBC_KEYS_H

/* Codes of non-character keys, as delivered by kos_key_poll() and to the
   shell (one byte each). Printable keys arrive as ASCII, Ctrl+letter as 1..26,
   Esc as 27. */
#define KOS_KEY_ESC       0x1B
#define KOS_KEY_F1        ((int8_t)0xE1)
#define KOS_KEY_F2        ((int8_t)0xE2)
#define KOS_KEY_F3        ((int8_t)0xE3)
#define KOS_KEY_F4        ((int8_t)0xE4)
#define KOS_KEY_F5        ((int8_t)0xE5)
#define KOS_KEY_F6        ((int8_t)0xE6)
#define KOS_KEY_F7        ((int8_t)0xE7)
#define KOS_KEY_F8        ((int8_t)0xE8)
#define KOS_KEY_F9        ((int8_t)0xE9)
#define KOS_KEY_F10       ((int8_t)0xEA)
#define KOS_KEY_F11       ((int8_t)0xEB)
#define KOS_KEY_F12       ((int8_t)0xEC)
#define KOS_KEY_PAGEUP    ((int8_t)0xF1)
#define KOS_KEY_PAGEDOWN  ((int8_t)0xF2)
#define KOS_KEY_UP        ((int8_t)0xF3)
#define KOS_KEY_DOWN      ((int8_t)0xF4)
#define KOS_KEY_LEFT      ((int8_t)0xF5)
#define KOS_KEY_RIGHT     ((int8_t)0xF6)
#define KOS_KEY_HOME      ((int8_t)0xF7)
#define KOS_KEY_END       ((int8_t)0xF8)
#define KOS_KEY_DELETE    ((int8_t)0xF9)
#define KOS_KEY_INSERT    ((int8_t)0xFA)

#endif
