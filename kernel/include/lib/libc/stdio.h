#ifndef KOS_LIBC_STDIO_H
#define KOS_LIBC_STDIO_H

#include <lib/libc/stdint.h>
#include <stdarg.h>
#include <lib/libc/stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ApiTableC {
    void (*putc)(int8_t c);
    void (*puts)(const int8_t* s);
    void (*hex)(uint8_t v);
    void (*listroot)();
    void (*listdir)(const int8_t* path);
    // Extended listdir with flags (bitmask). See KOS_LS_FLAG_* below.
    void (*listdir_ex)(const int8_t* path, uint32_t flags);
    // Clear text screen
    void (*clear)();
    // Set raw text attribute (VGA attr byte: (bg<<4)|fg)
    void (*set_attr)(uint8_t attr);
    // Set foreground/background color using 0..15 VGA palette indices
    void (*set_color)(uint8_t fg, uint8_t bg);
    int32_t (*get_argc)();
    const int8_t* (*get_arg)(int32_t index);
    const int8_t* cmdline;
    int32_t (*mkdir)(const int8_t* path, int32_t parents);
    // Change current working directory. Returns 0 on success, negative on failure.
    int32_t (*chdir)(const int8_t* path);
    const int8_t* cwd;
    // Memory information functions
    uint32_t (*get_total_frames)();
    uint32_t (*get_free_frames)();
    uint32_t (*get_heap_size)();
    uint32_t (*get_heap_used)();
    // PCI config space read helper (kernel mediates privileged I/O)
    uint32_t (*pci_cfg_read)(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset);
    // Read file into buffer. Returns bytes read or -1 on error.
    int32_t (*readfile)(const int8_t* path, uint8_t* outBuf, uint32_t maxLen);
    // Execute ELF image by path with argv and full cmdline. Returns 0 on success, negative on failure.
    int32_t (*exec)(const int8_t* path, int32_t argc, const int8_t** argv, const int8_t* cmdline);
    // Get process info (for 'top', etc.)
    int32_t (*get_process_info)(char* buffer, int32_t maxlen);
    // Non-blocking key poll: returns 1 and writes to *out if a key is available, 0 otherwise
    int32_t (*key_poll)(int8_t* out);
    // Get current date/time from RTC (local), fills out fields
    void (*get_datetime)(uint16_t* year, uint8_t* month, uint8_t* day,
                         uint8_t* hour, uint8_t* minute, uint8_t* second);
    // Battery percentage (0..100), or -1 when unavailable.
    int32_t (*get_battery_percent)();
    // Rename/move a file or directory: src -> dst. Returns 0 on success, negative on failure.
    int32_t (*rename)(const int8_t* src, const int8_t* dst);
    // Enumerate sockets (future TCP/UDP stack). Returns count or <0 on error.
    // Signature: out points to an array of kos_sockinfo_t; fields are const char* and integers.
    int32_t (*net_list_sockets)(void* out, int32_t max, int32_t want_tcp, int32_t want_udp, int32_t listening_only);
    // Enumerate directory entries. Calls callback for each entry. Returns count or <0 on error.
    int32_t (*enumdir)(const int8_t* path, int32_t (*callback)(const void* entry, void* userdata), void* userdata);
    // Write a file: replaces it, or appends when append != 0. Paths under
    // /bin are refused (-2). Returns bytes written or a negative error.
    int32_t (*writefile)(const int8_t* path, const uint8_t* data, uint32_t len, int32_t append);
    // Delete a file (not under /bin). 0 on success, negative on error.
    int32_t (*remove)(const int8_t* path);
    // Run a command line like the shell and come back (output to out if given).
    // 0 = ran (exit code in *exit_code), -1 = not found, -2 = could not load.
    int32_t (*run)(const int8_t* cmdline, int8_t* out, uint32_t out_size, int32_t* exit_code);
    // Read up to len bytes of a file from byte `offset`, without reading what
    // comes before it (for big files: read them in blocks). Returns the bytes
    // read, 0 at or past the end, -1 if missing or unreadable. *size (if not
    // null) gets the file's size. Relative paths start at the cwd.
    int32_t (*readfile_at)(const int8_t* path, uint32_t offset, uint8_t* buf, uint32_t len, uint32_t* size);
} ApiTableC;

static inline ApiTableC* kos_sys_table(void) {
    return (ApiTableC*)0x0007F000; // fixed address set by kernel
}

static inline void kos_putc(int8_t c) { if (kos_sys_table()->putc) kos_sys_table()->putc(c); }
static inline void kos_puts(const int8_t* s) { if (kos_sys_table()->puts) kos_sys_table()->puts(s); }
static inline void kos_hex(uint8_t v) { if (kos_sys_table()->hex) kos_sys_table()->hex(v); }
static inline void kos_listroot(void) { if (kos_sys_table()->listroot) kos_sys_table()->listroot(); }
static inline void kos_listdir(const int8_t* path) { if (kos_sys_table()->listdir) kos_sys_table()->listdir(path); }
static inline void kos_listdir_ex(const int8_t* path, uint32_t flags) { if (kos_sys_table()->listdir_ex) kos_sys_table()->listdir_ex(path, flags); else if (kos_sys_table()->listdir) kos_sys_table()->listdir(path); }
static inline void kos_clear(void) { if (kos_sys_table()->clear) kos_sys_table()->clear(); }
static inline void kos_set_attr(uint8_t a) { if (kos_sys_table()->set_attr) kos_sys_table()->set_attr(a); }
static inline void kos_set_color(uint8_t fg, uint8_t bg) { if (kos_sys_table()->set_color) kos_sys_table()->set_color(fg, bg); }

static inline int32_t kos_mkdir(const int8_t* path, int32_t parents) {
    if (kos_sys_table()->mkdir) return kos_sys_table()->mkdir(path, parents);
    return -1;
}

static inline int32_t kos_chdir(const int8_t* path) {
    if (kos_sys_table()->chdir) return kos_sys_table()->chdir(path);
    return -1;
}

static inline int32_t kos_argc(void) { return kos_sys_table()->get_argc ? kos_sys_table()->get_argc() : 0; }
int snprintf(char *str, size_t size, const char *format, ...);
int vsnprintf(char *str, size_t size, const char *format, va_list ap);
static inline const int8_t* kos_argv(int32_t index) { return kos_sys_table()->get_arg ? kos_sys_table()->get_arg(index) : (const int8_t*)0; }
static inline const int8_t* kos_cmdline(void) { return kos_sys_table()->cmdline; }
static inline const int8_t* kos_cwd(void) { return kos_sys_table()->cwd; }

// Memory information functions
static inline uint32_t kos_get_total_frames(void) { return kos_sys_table()->get_total_frames ? kos_sys_table()->get_total_frames() : 0; }
static inline uint32_t kos_get_free_frames(void) { return kos_sys_table()->get_free_frames ? kos_sys_table()->get_free_frames() : 0; }
static inline uint32_t kos_get_heap_size(void) { return kos_sys_table()->get_heap_size ? kos_sys_table()->get_heap_size() : 0; }
static inline uint32_t kos_get_heap_used(void) { return kos_sys_table()->get_heap_used ? kos_sys_table()->get_heap_used() : 0; }

// PCI config read wrapper for apps (prevents GP faults by using kernel service)
static inline uint32_t kos_pci_cfg_read(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset) {
    if (kos_sys_table()->pci_cfg_read) return kos_sys_table()->pci_cfg_read(bus, device, function, offset);
    return 0xFFFFFFFFu;
}

// Part of a file: up to len bytes from byte offset (see ApiTableC.readfile_at)
static inline int32_t kos_readfile_at(const int8_t* path, uint32_t offset, uint8_t* buf, uint32_t len, uint32_t* size) {
    if (kos_sys_table()->readfile_at) return kos_sys_table()->readfile_at(path, offset, buf, len, size);
    return -1;
}

// File read wrapper for apps
static inline int32_t kos_readfile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) {
    if (kos_sys_table()->readfile) return kos_sys_table()->readfile(path, outBuf, maxLen);
    return -1;
}

// Exec wrapper for apps
static inline int32_t kos_exec(const int8_t* path, int32_t argc, const int8_t** argv, const int8_t* cmdline) {
    if (kos_sys_table()->exec) return kos_sys_table()->exec(path, argc, argv, cmdline);
    return -1;
}

// Non-blocking key poll for apps
static inline int32_t kos_key_poll(int8_t* out) {
    if (kos_sys_table()->key_poll) return kos_sys_table()->key_poll(out);
    return 0;
}

// Read current date/time via kernel RTC API
static inline void kos_get_datetime(uint16_t* year, uint8_t* month, uint8_t* day,
                                   uint8_t* hour, uint8_t* minute, uint8_t* second) {
    if (kos_sys_table()->get_datetime) {
        kos_sys_table()->get_datetime(year, month, day, hour, minute, second);
    } else {
        if (year) *year = 1970; if (month) *month = 1; if (day) *day = 1;
        if (hour) *hour = 0; if (minute) *minute = 0; if (second) *second = 0;
    }
}

static inline int32_t kos_get_battery_percent(void) {
    return kos_sys_table()->get_battery_percent ? kos_sys_table()->get_battery_percent() : -1;
}

// Rename/move wrapper
static inline int32_t kos_rename(const int8_t* src, const int8_t* dst) {
    if (kos_sys_table()->rename) return kos_sys_table()->rename(src, dst);
    return -1;
}

// Socket enumeration (future-ready)
typedef struct kos_sockinfo_t {
    const char* proto;   // "tcp"|"udp"
    const char* state;   // e.g., LISTEN, ESTAB
    const char* laddr;   // local address (text)
    uint16_t    lport;   // local port
    const char* raddr;   // remote address (text)
    uint16_t    rport;   // remote port
    int32_t     pid;     // owning pid (optional)
    const char* prog;    // program name (optional)
} kos_sockinfo_t;

static inline int32_t kos_net_list_sockets(kos_sockinfo_t* out, int32_t max,
                                           int32_t want_tcp, int32_t want_udp,
                                           int32_t listening_only) {
    if (kos_sys_table()->net_list_sockets)
        return kos_sys_table()->net_list_sockets((void*)out, max, want_tcp, want_udp, listening_only);
    return -1;
}

// Directory entry structure for enumeration (matches kernel DirEntry)
typedef struct kos_direntry_t {
    int8_t name[13];    // 8.3 name + null terminator
    uint32_t size;      // File size in bytes (0 for directories)
    uint8_t attr;       // FAT attributes (0x10 = directory)
    uint8_t isDir;      // Convenience flag (1 = directory, 0 = file)
} kos_direntry_t;

// Directory entry enumeration callback type
// Returns non-zero to continue, 0 to stop
typedef int32_t (*kos_enumdir_callback_t)(const void* entry, void* userdata);

// Enumerate directory entries
static inline int32_t kos_enumdir(const int8_t* path, kos_enumdir_callback_t callback, void* userdata) {
    if (kos_sys_table()->enumdir)
        return kos_sys_table()->enumdir(path, callback, userdata);
    return -1;
}

static inline int32_t kos_writefile(const int8_t* path, const uint8_t* data, uint32_t len, int32_t append) {
    if (kos_sys_table()->writefile) return kos_sys_table()->writefile(path, data, len, append);
    return -1;
}
static inline int32_t kos_remove(const int8_t* path) {
    if (kos_sys_table()->remove) return kos_sys_table()->remove(path);
    return -1;
}

static inline int32_t kos_run(const int8_t* cmdline, int8_t* out, uint32_t out_size, int32_t* exit_code) {
    if (kos_sys_table()->run) return kos_sys_table()->run(cmdline, out, out_size, exit_code);
    return -1;
}

#define KOS_PATH_TOO_LONG (-4)

// Flags for kos_listdir_ex
#define KOS_LS_FLAG_LONG  (1u << 0)  // Show long listing: attrs, size, date
#define KOS_LS_FLAG_ALL   (1u << 1)  // Include hidden and dot entries

static inline void kos__print_uint32(size_t v, size_t base, int upper, int width, int padZero) {
    char buf[32];
    const char* digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int i = 0;
    if (v == 0) { buf[i++] = '0'; }
    else {
        while (v && i < (int)sizeof(buf)) { buf[i++] = digs[v % base]; v /= base; }
    }
    int total = i;
    for (; total < width; ++total) kos_putc(padZero ? '0' : ' ');
    while (i--) kos_putc(buf[i]);
}

static inline void kos_vprintf(const int8_t* fmt, va_list ap) {
    for (int i = 0; fmt && fmt[i]; ++i) {
        if (fmt[i] != '%') { kos_putc(fmt[i]); continue; }
        int padZero = 0, width = 0; ++i;
        if (fmt[i] == '0') { padZero = 1; ++i; }
        while (fmt[i] >= '0' && fmt[i] <= '9') { width = width*10 + (fmt[i]-'0'); ++i; }
        char spec = fmt[i];
        switch (spec) {
            case '%': kos_putc('%'); break;
            case 'c': kos_putc((int8_t)va_arg(ap, int)); break;
            case 's': {
                const int8_t* s = (const int8_t*)va_arg(ap, const char*);
                kos_puts(s ? s : (const int8_t*)"(null)");
                break;
            }
            case 'd': case 'i': {
                int v = va_arg(ap, int);
                if (v < 0) { kos_putc('-'); kos__print_uint32((size_t)(-v), 10, 0, width, padZero); }
                else kos__print_uint32((size_t)v, 10, 0, width, padZero);
                break;
            }
            case 'u': {
                size_t v = va_arg(ap, size_t);
                kos__print_uint32(v, 10, 0, width, padZero);
                break;
            }
            case 'x': {
                size_t v = va_arg(ap, size_t);
                kos__print_uint32(v, 16, 0, width, padZero);
                break;
            }
            case 'X': {
                size_t v = va_arg(ap, size_t);
                kos__print_uint32(v, 16, 1, width, padZero);
                break;
            }
            default:
                kos_putc('%'); kos_putc(spec);
                break;
        }
    }
}

static inline void kos_printf(const int8_t* fmt, ...) {
    va_list ap; va_start(ap, fmt); kos_vprintf(fmt, ap); va_end(ap);
}

#ifdef __cplusplus
}
#endif

#endif