#include <kos/user_net.h>
#include <kos/user_process_monitor.h>
#include <kos/user_system.h>
#include <kos/user_syscall.h>

static volatile uint32_t demo_revision = 1; // keep a separate writable PT_LOAD

static int print(const char* line) {
    uint32_t len = 0;
    while (line[len]) ++len;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uint32_t)line, len) == (int32_t)len;
}

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (uint32_t attempt = 0; attempt < 120000; ++attempt) {
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
        if (status != KOS_SC_E_AGAIN) return status;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return KOS_SC_E_AGAIN;
}

/* Each Ring 3 process has its own surface. The trusted foreground shell
   restores the previous terminal when the process exits or is cancelled. */
#include <kos/kcurses.h>
#include <lib/libc/keys.h>
static kos_kcurses_t console_surface;

static int kcurses_demo(void) {
    kos_top_panel_info_t panel;
    if (kcurses_query(&panel) != KOS_SC_OK)
        return print("kcurses: requires a foreground Ring 3 terminal.\n") ? 1 : 2;
    kcurses_begin(&console_surface, panel.cols, panel.rows, 0x07);
    kcurses_fill(&console_surface, 0, 0x2f);
    kcurses_text(&console_surface, 1, 0, "KOs kcurses | Ring 3", 0x2f);
    kcurses_text(&console_surface, 1, 2, "Pulsa Q o Intro.", 0x07);
    kcurses_text(&console_surface, 1, 3, "Solo controla esta consola.", 0x07);
    if (kcurses_present(&console_surface) != KOS_SC_OK) return 1;
    for (;;) {
        const int32_t k = kcurses_key();
        if (k == 'q' || k == 'Q' || k == '\n' || k == (uint8_t)KOS_KEY_F10)
            return print("kcursers: fin\n") ? 0 : 1;
        if (k < 0 && k != KOS_SC_E_AGAIN) return 1;
        if (call(KOS_SC_SLEEP_TICKS, 1, 0, 0) != KOS_SC_OK) return 1;
    }
}

static int eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static uint32_t length(const char* text) {
    uint32_t count = 0;
    while (text[count]) ++count;
    return count;
}
static int show_ip(const char* label, uint32_t address) {
    char text[17]; uint32_t n = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const uint32_t v = (address >> shift) & 255u;
        if (v >= 100) text[n++] = (char)('0' + v / 100u);
        if (v >= 10) text[n++] = (char)('0' + (v / 10u) % 10u);
        text[n++] = (char)('0' + v % 10u);
        text[n++] = shift ? '.' : '\n';
    }
    text[n] = 0;
    return print(label) && print(text);
}
static int ifconfig(void) {
    kos_user_net_info_t info;
    if (kos_user_net_info(&info) != 0 || info.size != sizeof(info)) {
        print("ifconfig: network information unavailable\n");
        return 1;
    }
    if (!(info.flags & KOS_USER_NET_ADAPTER))
        return print("eth0 (Ring 3): no Ethernet adapter\n") ? 0 : 1;
    const char* hex = "0123456789abcdef";
    char mac[19]; uint32_t n = 0;
    for (uint32_t i = 0; i < 6; ++i) {
        mac[n++] = hex[info.mac[i] >> 4];
        mac[n++] = hex[info.mac[i] & 15u];
        mac[n++] = i == 5 ? '\n' : ':';
    }
    mac[n] = 0;
    if (!print("eth0 (Ring 3) MAC: ") || !print(mac)) return 1;
    if (!(info.flags & KOS_USER_NET_IPV4)) return print("IPv4: not configured\n") ? 0 : 1;
    return show_ip("IPv4: ", info.ip) && show_ip("Mask: ", info.mask) &&
           show_ip("Gateway: ", info.gateway) && show_ip("DNS: ", info.dns) ? 0 : 1;
}

static int failure(int32_t status) {
    if (status == KOS_SC_E_ACCESS) print("runuser: access denied\n");
    else if (status == KOS_SC_E_NOT_FOUND) print("runuser: not found\n");
    else if (status == KOS_SC_E_CAPACITY) print("runuser: limit reached\n");
    else if (status == KOS_SC_E_UNSUPPORTED) print("runuser: filesystem unsupported\n");
    else print("runuser: I/O failed\n");
    return 1;
}
static int files(const char* path, uint32_t mode, const char* payload) {
    const int32_t handle = call(KOS_SC_FILE_OPEN, (uint32_t)path, mode, 0);
    if (handle < 0) return failure(handle);
    int32_t r = 0;
    if (mode == KOS_SC_OPEN_READ) {
        char bytes[KOS_SC_MAX_WRITE];
        for (uint32_t remaining = 880; remaining; remaining -= (uint32_t)r) {
            uint32_t count = remaining < sizeof(bytes) ? remaining : sizeof(bytes);
            r = call(KOS_SC_FILE_READ, handle, (uint32_t)bytes, count);
            if (r <= 0) break;
            if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)bytes, (uint32_t)r) != r) {
                r = KOS_SC_E_CAPACITY;
                break;
            }
        }
        if (r > 0) {
            r = call(KOS_SC_FILE_READ, handle, (uint32_t)bytes, 1);
            if (r > 0) print("\n[output limited]\n");
        }
    } else if (mode == KOS_SC_OPEN_DIRECTORY) {
        uint32_t remaining = 880;
        kos_user_dirent_t e;
        while ((r = call(KOS_SC_FILE_LIST, handle, (uint32_t)&e, sizeof(e))) > 0) {
            uint32_t n = length(e.name);
            if (n + 2 > remaining) { print("[output limited]\n"); break; }
            for (uint32_t i = 0; i < n;) {
                uint32_t count = n - i > KOS_SC_MAX_WRITE ? KOS_SC_MAX_WRITE : n - i;
                if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(e.name+i), count) != (int32_t)count)
                    return failure(KOS_SC_E_CAPACITY);
                i += count;
            }
            print(e.flags & KOS_SC_DIRENT_DIR ? "/\n" : "\n");
            remaining -= n + 2;
        }
    } else {
        r = call(KOS_SC_FILE_WRITE, handle, (uint32_t)payload, length(payload));
    }
    call(KOS_SC_FILE_CLOSE, handle, 0, 0);
    return r < 0 ? failure(r) : 0;
}

#ifdef KOS_RING3_PROCESS_TEST
static int proc_probe(const char* hex, int allowed) {
    uint32_t pid = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const char c = hex[i];
        if (c >= '0' && c <= '9') pid = (pid << 4) | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') pid = (pid << 4) | (uint32_t)(c - 'a' + 10);
        else return 70;
    }
    kos_user_process_info_t me;
    if (call(KOS_SC_PROCESS_INFO, (uint32_t)&me, sizeof(me), 0) != KOS_SC_OK ||
        kos_user_proc_cancel(me.pid) != KOS_SC_E_ACCESS ||
        kos_user_proc_cancel(1) != KOS_SC_E_ACCESS ||
        kos_user_proc_cancel(pid ^ 0x10000u) != KOS_SC_E_ACCESS)
        return 71;
    int32_t result = kos_user_proc_cancel(pid);
    if (!allowed) return result == KOS_SC_E_ACCESS ? 0 : 72;
    if (result != KOS_SC_OK) return 73;
    return kos_user_proc_cancel(pid) == KOS_SC_E_NOT_FOUND ? 0 : 74;
}

static int file_probe(const char* token) {
    const char* path = "faro.c";
    if (!token) {
        const int32_t h = call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0);
        return (h > KOS_SC_STDIN && h < 64) ? h : 90;  // leave open on normal exit
    }
    uint32_t previous = 0;
    for (; *token; ++token) previous = previous * 10u + (uint32_t)(*token - '0');
    uint32_t handles[KOS_SC_HANDLE_LIMIT];
    char c, expected;
    for (uint32_t i = 0; i < KOS_SC_HANDLE_LIMIT; ++i) {
        const int32_t h = call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0);
        if (h <= KOS_SC_STDIN) return 91;
        handles[i] = (uint32_t)h;
    }
    if (call(KOS_SC_FILE_READ, previous, (uint32_t)&c, 1) != KOS_SC_E_HANDLE ||
        call(KOS_SC_FILE_CLOSE, previous, 0, 0) != KOS_SC_E_HANDLE) return 92;
    if (call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0) != KOS_SC_E_CAPACITY) return 93;
    if (call(KOS_SC_FILE_READ, handles[0], (uint32_t)&c, KOS_SC_IO_BYTES + 1) != KOS_SC_E_ARGUMENT ||
        call(KOS_SC_FILE_READ, handles[0], (uint32_t)&c, 1) != 1) return 94;
    expected = c;
    if (call(KOS_SC_FILE_READ, handles[1], (uint32_t)&c, 1) != 1 || c != expected) return 95;
    if (call(KOS_SC_FILE_CLOSE, handles[0], 0, 0) != 0 ||
        call(KOS_SC_FILE_READ, handles[0], (uint32_t)&c, 1) != KOS_SC_E_HANDLE) return 96;
    const int32_t replacement = call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0);
    if (replacement <= KOS_SC_STDIN || (uint32_t)replacement == handles[0] ||
        call(KOS_SC_FILE_READ, handles[0], (uint32_t)&c, 1) != KOS_SC_E_HANDLE) return 97;
    if (call(KOS_SC_FILE_OPEN, (uint32_t)"../../eTc", KOS_SC_OPEN_DIRECTORY, 0) != KOS_SC_E_ACCESS ||
        call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_APPEND, 0) != KOS_SC_E_ACCESS ||
        call(KOS_SC_CONSOLE_READ, KOS_SC_STDIN, 0, 0) != KOS_SC_E_HANDLE) return 98;
    return 0;  // Reaper must release all remaining slots.
}
#endif

// Stream each argument in syscall-sized pieces without using kernel pointers.
static int emit(const char* text) {
    for (uint32_t left = length(text); left;) {
        const uint32_t n = left < KOS_SC_MAX_WRITE ? left : KOS_SC_MAX_WRITE;
        if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)text, n) != (int32_t)n)
            return 0;
        text += n;
        left -= n;
    }
    return 1;
}

static int echo(int argc, char** argv) {
    int i = 1, newline = 1;
    for (; i < argc; ++i) {
        if (eq(argv[i], "--")) { ++i; break; }
        if (eq(argv[i], "-n")) { newline = 0; continue; }
        if (eq(argv[i], "-h") || eq(argv[i], "--help"))
            return emit("Usage: echo [-n] [--] [strings...]\n") ? 0 : 1;
        break;
    }
    for (int first = i; i < argc; ++i)
        if ((i != first && !emit(" ")) || !emit(argv[i])) return 1;
    return !newline || emit("\n") ? 0 : 1;
}

static int pwd(int argc, char** argv) {
    if (argc > 1 && (eq(argv[1], "-h") || eq(argv[1], "--help")))
        return emit("Usage: pwd\n") ? 0 : 1;
    kos_user_process_info_t info;
    if (call(KOS_SC_PROCESS_INFO, (uint32_t)&info, sizeof(info), 0) != KOS_SC_OK ||
        info.size != sizeof(info)) return 1;
    return emit(info.cwd) && emit("\n") ? 0 : 1;
}

static const char* file_error(int32_t status) {
    return status == KOS_SC_E_ACCESS ? "access denied: " :
           status == KOS_SC_E_NOT_FOUND ? "not found: " :
           status == KOS_SC_E_EXISTS ? "already exists: " :
           status == KOS_SC_E_IS_DIR ? "is a directory: " :
           status == KOS_SC_E_TOO_LONG ? "path too long: " :
           status == KOS_SC_E_ARGUMENT ? "invalid path or request: " :
           status == KOS_SC_E_UNSUPPORTED ? "filesystem unsupported: " : "I/O failed: ";
}

static int file_problem(const char* tool, const char* path, int32_t status) {
    emit(tool); emit(": "); emit(file_error(status)); emit(path); emit("\n");
    return 1;
}

static int cat(int argc, char** argv) {
    static const char usage[] = "Usage: cat [-h] [--] <file> [file...]\n";
    int i = 1, failed = 0;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) return emit(usage) ? 0 : 1;
        if (eq(argv[i], "--")) { ++i; break; }
        emit(usage); return 1;
    }
    if (i == argc) { emit(usage); return 1; }
    for (; i < argc; ++i) {
        const int32_t h = call(KOS_SC_FILE_OPEN, (uint32_t)argv[i], KOS_SC_OPEN_READ, 0);
        if (h < 0) { failed |= file_problem("cat", argv[i], h); continue; }
        unsigned char bytes[KOS_SC_MAX_WRITE], last = 0;
        int32_t n;
        while ((n = call(KOS_SC_FILE_READ, h, (uint32_t)bytes, sizeof(bytes))) > 0) {
            uint32_t len = 0;
            for (int32_t j = 0; j < n; ++j) {
                if (bytes[j] != '\r') bytes[len++] = bytes[j]; // Text console: CRLF becomes LF.
            }
            if (!len) continue;
            last = bytes[len - 1];
            if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)bytes, len) != (int32_t)len) {
                n = KOS_SC_E_CAPACITY;
                break;
            }
        }
        const int32_t closed = call(KOS_SC_FILE_CLOSE, h, 0, 0);
        if (n < 0 || closed < 0) failed |= file_problem("cat", argv[i], n < 0 ? n : closed);
        else if (i + 1 < argc && last != '\n' && !emit("\n")) return 1;
    }
    return failed;
}

static int emit_size(uint32_t size) {
    char text[11];
    char* pos = text + sizeof(text) - 1;
    *pos = 0;
    do { *--pos = '0' + size % 10u; size /= 10u; } while (size);
    return emit(pos);
}

static int ls(int argc, char** argv) {
    static const char usage[] = "Usage: ls [-l] [-a] [--] [directory]\n";
    int i = 1, all = 0, detailed = 0;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) return emit(usage) ? 0 : 1;
        if (eq(argv[i], "--")) { ++i; break; }
        const char* opt = argv[i] + 1;
        if (!*opt) { emit(usage); return 1; }
        for (; *opt; ++opt) {
            if (*opt == 'a') all = 1;
            else if (*opt == 'l') detailed = 1;
            else { emit(usage); return 1; }
        }
    }
    if (argc - i > 1) { emit(usage); return 1; }
    const char* path = i < argc ? argv[i] : ".";
    const int32_t h = call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_DIRECTORY, 0);
    if (h < 0) return file_problem("ls", path, h);
    kos_user_dirent_t e;
    int32_t n;
    while ((n = call(KOS_SC_FILE_LIST, h, (uint32_t)&e, sizeof(e))) > 0) {
        if (!all && ((e.flags & KOS_SC_DIRENT_HIDDEN) || e.name[0] == '.')) continue;
        const int directory = (e.flags & KOS_SC_DIRENT_DIR) != 0;
        if ((detailed && (!emit(directory ? "dir  " : "file ") ||
                           !emit_size(e.size) || !emit(" "))) ||
            !emit(e.name) || !emit(directory ? "/\n" : "\n")) {
            n = KOS_SC_E_CAPACITY;
            break;
        }
    }
    const int32_t closed = call(KOS_SC_FILE_CLOSE, h, 0, 0);
    return n < 0 || closed < 0 ? file_problem("ls", path, n < 0 ? n : closed) : 0;
}

static int32_t snapshot(uint32_t selector, void* dst, uint32_t size) {
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, selector),
                                                 (uint32_t)dst, size, 0);
        if (status != KOS_SC_E_AGAIN) return status;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return KOS_SC_E_AGAIN;
}

static int emit_padded(uint32_t value, uint32_t digits) {
    char text[5];
    text[digits] = 0;
    for (uint32_t i = digits; i > 0; value /= 10u) text[--i] = '0' + value % 10u;
    return emit(text);
}

static int date_token(char token, const kos_user_rtc_info_t* t) {
    switch (token) {
        case 'Y': return emit_padded(t->year, 4);
        case 'm': return emit_padded(t->month, 2);
        case 'd': return emit_padded(t->day, 2);
        case 'H': return emit_padded(t->hour, 2);
        case 'M': return emit_padded(t->minute, 2);
        case 'S': return emit_padded(t->second, 2);
        case 'F': return date_token('Y', t) && emit("-") && date_token('m', t) &&
                         emit("-") && date_token('d', t);
        case 'T': return date_token('H', t) && emit(":") && date_token('M', t) &&
                         emit(":") && date_token('S', t);
        case '%': return emit("%");
        default: {
            const char literal[] = {'%', token, 0};
            return emit(literal);
        }
    }
}

static int date_command(int argc, char** argv) {
    const char* format = "%F %T";
    for (int i = 1; i < argc; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help"))
            return emit("Usage: date [-u] [+FORMAT]\n"
                        "Formats: %Y %m %d %H %M %S %F %T %%\n"
                        "-u is accepted; KOs displays RTC time without timezone conversion.\n") ? 0 : 1;
        if (eq(argv[i], "-u")) continue;
        if (argv[i][0] == '+' && i + 1 == argc) { format = argv[i] + 1; break; }
        emit("date: unsupported option; try date --help\n");
        return 1;
    }
    kos_user_rtc_info_t time;
    if (snapshot(KOS_SC_RTC_INFO, &time, sizeof(time)) != KOS_SC_OK ||
        time.size != sizeof(time)) { emit("date: clock unavailable\n"); return 1; }
    for (uint32_t i = 0; format[i]; ++i) {
        if (format[i] == '%' && format[i+1]) {
            if (!date_token(format[++i], &time)) return 1;
        } else {
            const char literal[] = {format[i], 0};
            if (!emit(literal)) return 1;
        }
    }
    return emit("\n") ? 0 : 1;
}

struct cpu_regs { uint32_t a, b, c, d; };

static int has_cpuid(void) {
    uint32_t saved, changed;
    __asm__ volatile ("pushfl; popl %0; movl %0, %1; xorl $0x200000, %1;"
                      "pushl %1; popfl; pushfl; popl %1; pushl %0; popfl"
                      : "=&r"(saved), "=&r"(changed) :: "cc", "memory");
    return ((saved ^ changed) & 0x200000u) != 0;
}

static struct cpu_regs cpuid(uint32_t leaf, uint32_t subleaf) {
    struct cpu_regs r;
    __asm__ volatile ("cpuid" : "=a"(r.a), "=b"(r.b), "=c"(r.c), "=d"(r.d)
                      : "a"(leaf), "c"(subleaf));
    return r;
}

static void word_text(char* dest, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) dest[i] = (char)(word >> (8u*i));
}

static int print_cpu(const kos_user_hardware_info_t* hw) {
    if (!emit("Execution ABI: i386\nCPUs online: ") || !emit_size(hw->online_cpus) ||
        !emit("\n")) return 0;
    if (!has_cpuid()) return emit("CPU identification unavailable\n");
    const struct cpu_regs base = cpuid(0, 0);
    char vendor[13];
    word_text(vendor, base.b); word_text(vendor+4, base.d); word_text(vendor+8, base.c);
    vendor[12] = 0;
    if (!emit("CPU vendor: ") || !emit(vendor) || !emit("\n")) return 0;
    const struct cpu_regs extended = cpuid(0x80000000u, 0);
    if (extended.a >= 0x80000004u) {
        char brand[49];
        for (unsigned i = 0; i < 3; ++i) {
            const struct cpu_regs row = cpuid(0x80000002u + i, 0);
            char* p = brand + 16*i;
            word_text(p, row.a); word_text(p+4, row.b);
            word_text(p+8, row.c); word_text(p+12, row.d);
        }
        brand[48] = 0;
        const char* text = brand;
        while (*text == ' ') ++text;
        if (*text && (!emit("CPU model name: ") || !emit(text) || !emit("\n"))) return 0;
    }
    if (base.a < 1u) return 1;
    const struct cpu_regs r = cpuid(1, 0);
    const uint32_t base_family = (r.a >> 8) & 15u;
    const uint32_t family = base_family + (base_family == 15u ? (r.a >> 20) & 255u : 0u);
    const uint32_t model = ((r.a >> 4) & 15u) +
                           ((base_family == 6u || base_family == 15u) ? ((r.a >> 12) & 240u) : 0u);
    if (!emit("CPU family: ") || !emit_size(family) || !emit(" model: ") ||
        !emit_size(model) || !emit(" stepping: ") || !emit_size(r.a & 15u) || !emit("\n"))
        return 0;
    if (!emit("CPUID features:")) return 0;
    if ((r.d & (1u << 25)) && !emit(" sse")) return 0;
    if ((r.d & (1u << 26)) && !emit(" sse2")) return 0;
    if ((r.c & (1u << 0)) && !emit(" sse3")) return 0;
    if ((r.c & (1u << 9)) && !emit(" ssse3")) return 0;
    if ((r.c & (1u << 19)) && !emit(" sse4.1")) return 0;
    if ((r.c & (1u << 20)) && !emit(" sse4.2")) return 0;
    return emit("\n");
}

static int out_hex(uint32_t value, uint32_t digits) {
    const char* hex = "0123456789abcdef";
    char text[5];
    text[digits] = 0;
    while (digits > 0) { text[--digits] = hex[value & 15u]; value >>= 4; }
    return emit(text);
}

static const char* pci_category(uint8_t cls) {
    switch (cls) {
        case 0x01: return "storage";
        case 0x02: return "network";
        case 0x03: return "display";
        case 0x04: return "multimedia";
        case 0x06: return "bridge";
        case 0x0C: return "serial/USB";
        default:   return "other";
    }
}

static int hardware_command(int argc, char** argv, int list_devices) {
    if (argc != 1) {
        const int help = argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"));
        const char* usage = eq(argv[0], "hardware_info_app") ? "Usage: hardware_info_app [-h]\n" :
                            list_devices ? "Usage: lshw [-h]\n" : "Usage: lscpu [-h]\n";
        return emit(usage) && help ? 0 : 1;
    }
    kos_user_hardware_info_t hw;
    if (snapshot(KOS_SC_HARDWARE_INFO, &hw, sizeof(hw)) != KOS_SC_OK ||
        hw.size != sizeof(hw) || !hw.online_cpus || hw.pci_count > KOS_USER_PCI_LIMIT) {
        emit("hardware information unavailable\n");
        return 1;
    }
    if (!print_cpu(&hw)) return 1;
    if (!list_devices) return 0;

    kos_user_memory_info_t mem;
    if (snapshot(KOS_SC_MEMORY_INFO, &mem, sizeof(mem)) != KOS_SC_OK ||
        mem.size != sizeof(mem) || mem.page_bytes != 4096) {
        if (!emit("Physical memory: unavailable\n")) return 1;
    } else if (!emit("Physical memory: ") || !emit_size(mem.total_frames * 4u) || !emit(" KiB\n")) {
        return 1;
    }
    if (!emit("PCI boot inventory: ") || !emit_size(hw.pci_count) || !emit("\n")) return 1;
    for (uint32_t i = 0; i < hw.pci_count; ++i) {
        kos_user_pci_entry_t e;
        const int32_t code = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PCI_ENTRY),
                                              (uint32_t)&e, sizeof(e), i);
        if (code != KOS_SC_OK || e.size != sizeof(e)) {
            emit("PCI inventory entry unavailable\n");
            return 1;
        }
        if (!out_hex(e.bus, 2) || !emit(":") || !out_hex(e.slot, 2) || !emit(".") ||
            !out_hex(e.function, 1) || !emit(" ") || !out_hex(e.vendor, 4) || !emit(":") ||
            !out_hex(e.device, 4) || !emit(" class ") || !out_hex(e.class_id, 2) ||
            !emit("/") || !out_hex(e.subclass, 2) || !emit(" ") ||
            !emit(pci_category(e.class_id)) || !emit("\n")) return 1;
    }
    if ((hw.flags & KOS_USER_PCI_TRUNCATED) && !emit("[PCI inventory limit reached]\n")) return 1;
    return 0;
}

static int free_command(int argc, char** argv) {
    if (argc != 1) {
        if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help")))
            return emit("Usage: free\n"
                        "Shows physical memory and kernel heap totals without addresses.\n") ? 0 : 1;
        emit("free: unsupported option; try free --help\n");
        return 1;
    }
    kos_user_memory_info_t mem;
    if (snapshot(KOS_SC_MEMORY_INFO, &mem, sizeof(mem)) != KOS_SC_OK ||
        mem.size != sizeof(mem) || mem.page_bytes != 4096 ||
        mem.free_frames > mem.total_frames || mem.heap_used > mem.heap_bytes) {
        emit("free: memory information unavailable\n");
        return 1;
    }
    const uint32_t used = mem.total_frames - mem.free_frames;
    // Convert page counts at KiB granularity (fits uint32_t on i386,
    // including the 4 GiB limit). No 32-bit multiplication by 4096.
    return emit("Physical memory (KiB):\nMem: ") && emit_size(mem.total_frames * 4u) &&
           emit(" total, ") && emit_size(used * 4u) && emit(" used, ") &&
           emit_size(mem.free_frames * 4u) && emit(" free\n") &&
           emit("Physical frames: ") && emit_size(mem.total_frames) &&
           emit(" total, ") && emit_size(used) && emit(" used, ") &&
           emit_size(mem.free_frames) && emit(" free (4 KiB each)\n") &&
           emit("Kernel heap (bytes):\nHeap: ") && emit_size(mem.heap_bytes) &&
           emit(" mapped, ") && emit_size(mem.heap_used) && emit(" used\n") ? 0 : 1;
}

static const char* monitor_state(uint8_t state) {
    switch (state) {
        case KOS_USER_PROC_READY: return "ready";
        case KOS_USER_PROC_RUNNING: return "running";
        case KOS_USER_PROC_STOPPED: return "stopped";
        default: return "waiting";
    }
}

static uint32_t bounded_number(const char* text, uint32_t max) {
    uint32_t value = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') return 0;
        value = value * 10u + (uint32_t)(*text - '0');
        if (value > max) return 0;
    }
    return value;
}

static uint32_t monitor_cpu(const kos_user_monitor_info_t* old,
                            const kos_user_monitor_info_t* next, uint32_t i) {
    const uint32_t elapsed = next->tick - old->tick;
    if (!elapsed) return 101; // no comparable sample
    for (uint32_t j = 0; j < old->count; ++j) {
        if (old->rows[j].pid != next->rows[i].pid) continue;
        const uint32_t used = next->rows[i].runtime_ticks - old->rows[j].runtime_ticks;
        if (used >= elapsed) return 100;
        // The print loop requests intervals of at most a second. Avoid a
        // 32-bit overflow even if the terminal was held up much longer.
        if (elapsed > 0x00FFFFFFu) return used / (elapsed / 100u);
        return (used * 100u) / elapsed;
    }
    return 101;
}

static int monitor_sample(uint32_t n, const kos_user_monitor_info_t* previous,
                          const kos_user_monitor_info_t* info) {
    uint8_t order[KOS_USER_MONITOR_ROWS];
    uint32_t cpu[KOS_USER_MONITOR_ROWS];
    for (uint32_t i = 0; i < info->count; ++i) {
        cpu[i] = monitor_cpu(previous, info, i);
        uint32_t j = i;
        const uint32_t rank = cpu[i] <= 100 ? 1 + cpu[i] : 0;
        for (; j > 0; --j) {
            const uint32_t prior = cpu[order[j-1]];
            if (rank <= (prior <= 100 ? 1 + prior : 0)) break;
            order[j] = order[j-1];
        }
        order[j] = (uint8_t)i;
    }
    if (!emit("Own Ring 3 processes | sample ") || !emit_size(n) ||
        !emit("\nPID          CPU%   CPU  STATE    COMMAND\n")) return 0;
    for (uint32_t j = 0; j < info->count; ++j) {
        const uint32_t i = order[j];
        const kos_user_monitor_row_t* row = &info->rows[i];
        if (!emit_size(row->pid) || !emit("   ") ||
            !(cpu[i] == 101 ? emit("--") : emit_size(cpu[i])) ||
            !emit("      ") || !emit_size(row->cpu) || !emit("    ") ||
            !emit(monitor_state(row->state)) || !emit("    ") ||
            !emit(row->name) || !emit("\n")) return 0;
    }
    return 1;
}

#include "top_panel.inc"
#include "help_browser.inc"

// Captured output and explicit sample counts stay as bounded plain text.
static int top_command(int argc, char** argv) {
    static const char help[] = "Usage: top [-n samples] [-d tenths]\n"
                               "Up to 30 samples, interval 1-10 tenths; q quits.\n"
                               "Without -n: interactive panel in a terminal; F1 Help, F10 quit.\n"
                               "Read-only view of your Ring 3 processes.\n";
    uint32_t repeats = 10, tenths = 10;
    int batch = 0;
    for (int i = 1; i < argc; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) return emit(help) ? 0 : 1;
        if (i + 1 < argc && eq(argv[i], "-n")) {
            batch = 1;
            repeats = bounded_number(argv[++i], 30);
            if (repeats) continue;
        } else if (i + 1 < argc && eq(argv[i], "-d")) {
            tenths = bounded_number(argv[++i], 10);
            if (tenths) continue;
        }
        emit(help); return 1;
    }
    kos_top_panel_info_t panel;
    if (!batch && kcurses_query(&panel) == KOS_SC_OK) return top_panel_run(tenths);
    kos_user_monitor_info_t buffers[2];
    buffers[0].count = buffers[0].tick = 0;
    kos_user_monitor_info_t* previous = &buffers[0];
    kos_user_monitor_info_t* next = &buffers[1];
    if (repeats > 1 && !emit("Read-only monitor; press q to stop.\n")) return 1;
    for (uint32_t n = 1; n <= repeats; ++n) {
        if (snapshot(KOS_SC_PROCESS_LIST, next, sizeof(*next)) != KOS_SC_OK ||
            next->size != sizeof(*next) || next->count > KOS_USER_MONITOR_ROWS) {
            emit("top: process snapshot unavailable\n"); return 1;
        }
        if (!monitor_sample(n, previous, next)) return 1;
        kos_user_monitor_info_t* swap = previous; previous = next; next = swap;
        if (n == repeats) break;
        for (uint32_t chunk = 0; chunk < tenths; ++chunk) {
            const int32_t key = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_READ),
                                                  KOS_SC_STDIN, 0, 0);
            if (key == 'q' || key == 'Q') return emit("top: stopped\n") ? 0 : 1;
            const int32_t sleep = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS),
                                                    KOS_USER_MONITOR_HZ / 10u, 0, 0);
            if (sleep != KOS_SC_OK) {
                emit("top: monitor sleep unavailable\n");
                return 1;
            }
        }
    }
    return 0;
}

static int mkdir_command(int argc, char** argv) {
    static const char usage[] = "Usage: mkdir [-p] [--] <directory> [directory...]\n";
    int i = 1, failed = 0;
    uint32_t flags = 0;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) return emit(usage) ? 0 : 1;
        if (eq(argv[i], "--")) { ++i; break; }
        if (eq(argv[i], "-p")) flags = KOS_SC_MKDIR_PARENTS;
        else { emit(usage); return 1; }
    }
    if (i == argc) { emit(usage); return 1; }
    for (; i < argc; ++i) {
        const int32_t n = call(KOS_SC_FILE_MKDIR, (uint32_t)argv[i], flags, 0);
        if (n != KOS_SC_OK) failed |= file_problem("mkdir", argv[i], n);
    }
    return failed;
}

// Each recursive level uses a directory handle, so reserve at most the
// number of slots the ABI guarantees. Also cap file-system work per command.
enum { TREE_DEPTH_MAX = KOS_SC_HANDLE_LIMIT, TREE_ENTRIES_MAX = 512 };
struct tree_stats {
    uint32_t dirs, files, visited, depth_limit;
    int all, truncated, failed;
};

static void tree_walk(const char* path, uint32_t depth, struct tree_stats* stats) {
    const int32_t h = call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_DIRECTORY, 0);
    if (h < 0) { stats->failed |= file_problem("tree", path, h); return; }
    int32_t n = 0;
    kos_user_dirent_t e;
    if (depth == 0 && (!emit(path) || !emit("\n"))) n = KOS_SC_E_CAPACITY;
    while (n >= 0 && stats->visited < TREE_ENTRIES_MAX &&
           (n = call(KOS_SC_FILE_LIST, h, (uint32_t)&e, sizeof(e))) > 0) {
        ++stats->visited;
        if (!stats->all && ((e.flags & KOS_SC_DIRENT_HIDDEN) || e.name[0] == '.')) continue;
        int printed = 1;
        for (uint32_t i = 0; i < depth && printed; ++i) printed = emit("|   ");
        const int directory = (e.flags & KOS_SC_DIRENT_DIR) != 0;
        if (!printed || !emit("|-- ") || !emit(e.name) || !emit(directory ? "/\n" : "\n")) {
            n = KOS_SC_E_CAPACITY; break;
        }
        if (!directory) { ++stats->files; continue; }
        ++stats->dirs;
        if (depth + 1 >= stats->depth_limit) {
            stats->truncated = 1;
            continue;
        }
        char child[KOS_SC_PATH_CAPACITY];
        const uint32_t parent = length(path), base = length(e.name);
        const uint32_t sep = path[parent - 1] != '/';
        if (parent + sep + base >= sizeof(child)) {
            stats->failed |= file_problem("tree", e.name, KOS_SC_E_TOO_LONG);
            continue;
        }
        for (uint32_t k = 0; k < parent; ++k) child[k] = path[k];
        if (sep) child[parent] = '/';
        for (uint32_t k = 0; k <= base; ++k) child[parent + sep + k] = e.name[k];
        tree_walk(child, depth + 1, stats);
        if (stats->failed) break;
    }
    if (stats->visited >= TREE_ENTRIES_MAX) stats->truncated = 1;
    const int32_t closed = call(KOS_SC_FILE_CLOSE, h, 0, 0);
    if (n < 0 || closed < 0) stats->failed |= file_problem("tree", path, n < 0 ? n : closed);
}

static int tree_command(int argc, char** argv) {
    static const char usage[] = "Usage: tree [-a] [-L depth] [--] [directory]\n";
    struct tree_stats stats = {.depth_limit = TREE_DEPTH_MAX};
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) return emit(usage) ? 0 : 1;
        if (eq(argv[i], "--")) { ++i; break; }
        if (eq(argv[i], "-a")) { stats.all = 1; continue; }
        if ((eq(argv[i], "-L") || eq(argv[i], "-d")) && i + 1 < argc) {
            const char* number = argv[++i];
            if (number[0] >= '1' && number[0] <= '0' + TREE_DEPTH_MAX && !number[1]) {
                stats.depth_limit = (uint32_t)(number[0] - '0'); continue;
            }
        }
        emit(usage); return 1;
    }
    if (argc - i > 1 || (i < argc && !*argv[i])) { emit(usage); return 1; }
    tree_walk(i < argc ? argv[i] : ".", 0, &stats);
    if (stats.failed) return 1;
    if (stats.truncated && !emit("[tree: depth or entry limit reached]\n")) return 1;
    return emit_size(stats.dirs) && emit(" directories, ") &&
           emit_size(stats.files) && emit(" files\n") ? 0 : 1;
}

static int mv_command(int argc, char** argv) {
    static const char usage[] = "Usage: mv [--] <source> <destination>\n";
    int i = 1;
    if (i < argc && (eq(argv[i], "-h") || eq(argv[i], "--help")))
        return emit(usage) ? 0 : 1;
    if (i < argc && eq(argv[i], "--")) ++i;
    else if (i < argc && argv[i][0] == '-') { emit(usage); return 1; }
    if (argc - i != 2) { emit(usage); return 1; }
    const int32_t result = call(KOS_SC_FILE_RENAME, (uint32_t)argv[i], (uint32_t)argv[i+1], 0);
    if (result != KOS_SC_OK) {
        emit("mv: "); emit(file_error(result));
        emit(argv[i]); emit(" -> "); emit(argv[i+1]); emit("\n");
        return 1;
    }
    return 0;
}

static int rm_command(int argc, char** argv) {
    static const char usage[] = "Usage: rm [--] <file> [file...]; no recursive deletion\n";
    int i = 1, failed = 0;
    if (i < argc && (eq(argv[i], "-h") || eq(argv[i], "--help")))
        return emit(usage) ? 0 : 1;
    if (i < argc && eq(argv[i], "--")) ++i;
    else if (i < argc && argv[i][0] == '-') { emit(usage); return 1; }
    if (argc == i) { emit(usage); return 1; }
    for (; i < argc; ++i) {
        const int32_t result = call(KOS_SC_FILE_REMOVE, (uint32_t)argv[i], 0, 0);
        if (result != KOS_SC_OK) failed |= file_problem("rm", argv[i], result);
    }
    return failed;
}

static int parse_ipv4(const char* s, uint32_t* ip) {
    uint32_t addr = 0;
    for (unsigned part = 0; part < 4; ++part) {
        uint32_t n = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            n = n * 10u + (uint32_t)(*s++ - '0');
            if (++digits > 3 || n > 255) return 0;
        }
        if (!digits || *s != (part == 3 ? '\0' : '.')) return 0;
        addr = (addr << 8) | n;
        if (part != 3) ++s;
    }
    *ip = addr;
    return 1;
}

static int ping_stopped(void) {
    for (unsigned i = 0; i < 8; ++i) {
        const int32_t key = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_READ),
                                               KOS_SC_STDIN, 0, 0);
        if (key < 0) break;
        if (key == 'q' || key == 'Q' || key == 3) return 1;
    }
    return 0;
}

static int ping_sleep(uint32_t ticks) {
    for (unsigned i = 0; i < 8; ++i) {
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS),
                                                 ticks, 0, 0);
        if (status != KOS_SC_E_AGAIN) return status == KOS_SC_OK;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return 0;
}

#include "portcheck.inc"

static int ping_command(int argc, char** argv) {
    const char* usage = "Usage: ping [-c 1..4] HOST\nIPv4 address or DNS hostname; q stops.\n";
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"))) return emit(usage) ? 0 : 1;
    unsigned count;
    const char* host = kos_ping_target(argc, (const char* const*)argv, &count);
    uint32_t dst = 0;
    if (!host || !parse_ipv4(host, &dst)) { emit(usage); return 1; }
    if (!show_ip("PING (Ring 3) ", dst)) return 1;

    unsigned sent = 0, received = 0;
    while (sent < count && !ping_stopped()) {
        const int32_t begin = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PING_START),
                                               dst, 0, 0);
        if (begin != KOS_SC_OK) {
            if (begin == KOS_SC_E_AGAIN) emit("ping: busy; retry shortly\n");
            else if (begin == KOS_SC_E_ARGUMENT) emit("ping: invalid unicast destination\n");
            else if (begin == KOS_SC_E_UNAVAILABLE) emit("ping: network unavailable\n");
            else emit("ping: echo unavailable\n");
            return 1;
        }
        ++sent;
        kos_ping_result_t result;
        int32_t status = KOS_SC_E_AGAIN;
        for (unsigned poll = 0; poll < 110 && status == KOS_SC_E_AGAIN; ++poll) {
            if (ping_stopped()) goto done;
            status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PING_POLL),
                                       (uint32_t)&result, KOS_USER_PING_BYTES, 0);
            if (status == KOS_SC_E_AGAIN && !ping_sleep(1)) break;
        }
        if (status != KOS_SC_OK) { emit("ping: echo unavailable\n"); return 1; }
        if (result.status == KOS_PING_REPLY) {
            ++received;
            if (!show_ip("Reply from ", result.from_ip) || !emit("RTT: ") ||
                !emit_size(result.rtt_us) || !emit(" us\n")) return 1;
        } else if (result.status == KOS_PING_TIMEOUT) {
            if (!emit("Request timed out\n")) return 1;
        } else if (result.status == KOS_PING_TTL_EXCEEDED || result.status == KOS_PING_UNREACHABLE) {
            if (!emit("Destination unreachable\n")) return 1;
        } else { emit("ping: could not send echo\n"); return 1; }

        if (sent < count && !ping_sleep(32)) return 1;
    }
done:
    if (!emit_size(sent) || !emit(" probes, ") || !emit_size(received) ||
        !emit(" replies\n")) return 1;
    return received ? 0 : 1;
}

static int32_t trace_probe(uint32_t dst, unsigned method, kos_ping_result_t* reply) {
    if (ping_stopped()) return KOS_SC_E_CANCELLED;
    const int32_t begin = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TRACE_START),
                                           dst, method, 0);
    if (begin != KOS_SC_OK) return begin;
    for (unsigned poll = 0; poll < 110; ++poll) {
        if (ping_stopped()) return KOS_SC_E_CANCELLED;
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PING_POLL),
                                                (uint32_t)reply, KOS_USER_PING_BYTES, 0);
        if (status != KOS_SC_E_AGAIN) return status;
        if (!ping_sleep(1)) break;
    }
    return KOS_SC_E_TIMEOUT;
}

static int trace_error(int32_t error) {
    if (error == KOS_SC_E_CANCELLED) emit("traceroute: stopped\n");
    else if (error == KOS_SC_E_AGAIN) emit("traceroute: busy; retry shortly\n");
    else if (error == KOS_SC_E_ARGUMENT) emit("traceroute: invalid unicast destination\n");
    else if (error == KOS_SC_E_UNAVAILABLE) emit("traceroute: network unavailable\n");
    else emit("traceroute: probe unavailable\n");
    return 1;
}

static int traceroute_command(int argc, char** argv) {
    const char* usage = "Usage: traceroute [-I|-U] [-m 1..30] [--geo|--no-geo] HOST\n"
                        "ICMP by default; retry with UDP if the destination replies at hop 1.\n"
                        "Graphical map: public hop countries via Team Cymru DNS by default; --no-geo disables it. q stops.\n";
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"))) return emit(usage) ? 0 : 1;
    kos_trace_options_t options;
    uint32_t dst = 0;
    if (!kos_trace_parse(argc, (const char* const*)argv, &options) || !parse_ipv4(options.host, &dst)) {
        emit(usage);
        return 1;
    }
    if (!show_ip("traceroute (Ring 3) to ", dst)) return 1;

    const int automatic = options.transport == 0;
    unsigned method = options.transport == 2 ? KOS_USER_TRACE_UDP : KOS_USER_TRACE_ICMP;
    int early_echo = 0;
    kos_user_net_info_t network;
    const int on_link = (dst >> 24) == 127u ||
        (kos_user_net_info(&network) == KOS_SC_OK && network.ip && network.mask &&
         (dst & network.mask) == (network.ip & network.mask));

    for (unsigned hop = 1; hop <= options.hops; ++hop) {
        kos_ping_result_t reply;
        int32_t status = trace_probe(dst, method, &reply);
        if (status != KOS_SC_OK) return trace_error(status);
        if (automatic && !on_link && hop == 1 && reply.status == KOS_PING_REPLY) {
            early_echo = 1;
            if (!emit("ICMP replied at hop 1; retrying with UDP.\n") || !ping_sleep(26)) return 1;
            status = trace_probe(dst, KOS_USER_TRACE_RETRY, &reply);
            if (status != KOS_SC_OK) return trace_error(status);
            method = KOS_USER_TRACE_UDP;
        }
        if (!emit_size(hop) || !emit("  ")) return 1;
        if (reply.status == KOS_PING_TIMEOUT) {
            if (!emit("* (timeout)\n")) return 1;
        } else if (reply.status == KOS_PING_UNREACHABLE) {
            if (reply.from_ip && !show_ip("Unreachable from ", reply.from_ip)) return 1;
            emit("Destination unreachable by this probe\n");
            if (early_echo) emit("Destination replied to ICMP; UDP route incomplete.\n");
            return 1;
        } else if (reply.status == KOS_PING_REPLY || reply.status == KOS_PING_TTL_EXCEEDED) {
            if (!show_ip(reply.status == KOS_PING_REPLY ? "Reached " : "Hop ", reply.from_ip) ||
                !emit("RTT: ") || !emit_size(reply.rtt_us) || !emit(" us\n")) return 1;
            if (reply.status == KOS_PING_REPLY) return 0;
        } else { emit("traceroute: could not send probe\n"); return 1; }
        if (hop < options.hops && !ping_sleep(32)) return 1;
    }
    emit(early_echo ? "Destination replied to ICMP; UDP route incomplete.\n"
                    : "traceroute: destination not reached\n");
    return 1;
}

static int power_command(int argc, char** argv) {
    if (argc == 2 && eq(argv[1], "--confirm")) return 0;
    if (argc == 2 && eq(argv[1], "--cancel")) return emit("power: cancelled\n") ? 0 : 1;
    return emit(eq(argv[0], "reboot")
        ? "Usage: reboot --confirm\n" : "Usage: shutdown --confirm\n") ? 0 : 1;
}

static int show_mac(const char* label, const uint8_t mac[6]) {
    const char* hex = "0123456789abcdef";
    char text[19];
    for (unsigned i = 0; i < 6; ++i) {
        text[3*i] = hex[mac[i] >> 4];
        text[3*i+1] = hex[mac[i] & 15u];
        text[3*i+2] = i == 5 ? '\n' : ':';
    }
    text[18] = 0;
    return print(label) && print(text);
}

static int mac_command(int argc, char** argv) {
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help")))
        return print("Usage: mac [status|random|restore]\n") &&
               print("Ring 3: status only; changes require the root console command.\n") ? 0 : 1;
    if (argc != 1 && (argc != 2 || !eq(argv[1], "status"))) {
        print("mac: Ring 3 supports only status; use mac --help.\n");
        return 2;
    }
    kos_user_mac_status_t info;
    const int32_t result = kos_user_mac_status(&info);
    if (result == KOS_SC_E_UNAVAILABLE) {
        print("mac: no supported Ethernet adapter (Ring 3).\n");
        return 1;
    }
    if (result != KOS_SC_OK || info.size != sizeof(info)) {
        print("mac: could not read MAC status (Ring 3).\n");
        return 1;
    }
    return print("Ethernet MAC (Ring 3)\n") &&
           show_mac("Active:   ", info.active) &&
           show_mac("Original: ", info.original) ? 0 : 1;
}

#include <kos/user_ipinfo.h>

/* ipinfo HOST|IP: the report the launcher made with DNS questions only
   (kernel/docs/networking.md#ipinfo). This process asks nothing itself. */
static kos_ipinfo_t ipinfo_report;

static int ipinfo_ip(uint32_t address) {
    char text[16]; uint32_t n = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const uint32_t v = (address >> shift) & 255u;
        if (v >= 100) text[n++] = (char)('0' + v / 100u);
        if (v >= 10) text[n++] = (char)('0' + (v / 10u) % 10u);
        text[n++] = (char)('0' + v % 10u);
        if (shift) text[n++] = '.';
    }
    text[n] = 0;
    return emit(text);
}

static int ipinfo_line(const char* label, const char* value) {
    return emit("  ") && emit(label) && emit(value) && emit("\n");
}

static int ipinfo_seconds(const char* label, uint32_t value) {
    return emit(label) && emit_size(value) && emit(" s");
}

static int ipinfo_command(int argc, char** argv) {
    static const char usage[] =
        "Usage: ipinfo HOST|IPv4\n"
        "Where a name or an address is hosted and who holds it, from DNS:\n"
        "addresses, reverse name, AS, prefix, country, registry, zone (SOA),\n"
        "name servers, mail, TXT and the CAs allowed to issue certificates (CAA).\n";
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"))) return emit(usage) ? 0 : 1;
    if (argc != 2) { emit(usage); return 2; }
    kos_ipinfo_t* r = &ipinfo_report;
    const int32_t status = kos_user_ipinfo(r);
    if (status == KOS_SC_E_ACCESS) {
        emit("ipinfo: not a valid host name or IPv4 address\n");
        emit(usage);
        return 2;
    }
    if (status != KOS_SC_OK || r->size != sizeof(*r)) { emit("ipinfo: no report (Ring 3)\n"); return 1; }
    if (!emit("ipinfo: ") || !emit(r->target) || !emit("\n")) return 1;
    if (r->have & KOS_IPINFO_NO_NETWORK) {
        emit("ipinfo: network unavailable (no interface or DNS server)\n");
        if (!(r->have & KOS_IPINFO_PRIVATE)) return 1;
    }
    if (r->have & KOS_IPINFO_NXDOMAIN) { emit("ipinfo: the name does not exist (NXDOMAIN)\n"); return 1; }

    /* The name and its addresses */
    if (r->have & KOS_IPINFO_HAVE_CNAME) ipinfo_line("Canonical:  ", r->cname);
    if (r->address_count) {
        emit(r->is_address ? "  Address:    " : "  Addresses:  ");
        for (uint32_t i = 0; i < r->address_count; ++i) {
            if (i) emit(", ");
            ipinfo_ip(r->addresses[i]);
        }
        emit("\n");
    } else if (!r->is_address) {
        emit("  Addresses:  none (no A record answered)\n");
    }
    if (r->have & KOS_IPINFO_PRIVATE) {
        emit("  A private, loopback or reserved address: not on the public Internet,\n"
             "  so it has no public owner to show.\n");
        return 0;
    }
    if (r->have & KOS_IPINFO_HAVE_PTR) {
        emit("  Reverse:    "); emit(r->ptr);
        if (r->address_count > 1) { emit(" ("); ipinfo_ip(r->addresses[0]); emit(")"); }
        emit("\n");
    } else if (r->address_count) {
        emit("  Reverse:    none\n");
    }

    /* Who holds the address */
    if (r->have & KOS_IPINFO_HAVE_ORIGIN) {
        emit("Network of "); ipinfo_ip(r->addresses[0]); emit(" (Team Cymru)\n");
        emit("  AS:         AS"); emit_size(r->asn);
        if (r->have & KOS_IPINFO_HAVE_AS_NAME) { emit("  "); emit(r->as_name); }
        emit("\n");
        if (r->prefix[0]) ipinfo_line("Prefix:     ", r->prefix);
        if (r->cc[0]) {
            emit("  Country:    "); emit(r->cc);
            if (r->country[0]) { emit(" ("); emit(r->country); emit(")"); }
            emit("\n              where the block is registered, not where the server is\n");
        }
        if (r->registry[0]) {
            emit("  Registry:   "); emit(r->registry);
            if (r->allocated[0]) { emit(", allocated "); emit(r->allocated); }
            emit("\n");
        }
    } else if (r->address_count) {
        emit("Network:      no AS data answered\n");
    }

    /* The zone that holds the name */
    if (r->have & KOS_IPINFO_HAVE_ZONE) {
        emit("Zone "); emit(r->zone); emit(" (SOA)\n");
        ipinfo_line("Primary NS: ", r->soa_primary);
        ipinfo_line("Contact:    ", r->soa_contact);
        emit("  Serial:     "); emit_size(r->soa_serial); emit("\n");
        emit("  Timers:    ");
        ipinfo_seconds(" refresh ", r->soa_refresh); ipinfo_seconds(", retry ", r->soa_retry);
        ipinfo_seconds(", expire ", r->soa_expire); ipinfo_seconds(", min ", r->soa_minimum);
        emit("\n");
    }
    for (uint32_t i = 0; i < r->server_count; ++i) ipinfo_line(i ? "            " : "NS:         ", r->servers[i]);
    if (r->mail_count) emit(r->have & KOS_IPINFO_MX_OF_ZONE ? "  Mail (MX) of the zone:\n" : "  Mail (MX):\n");
    for (uint32_t i = 0; i < r->mail_count; ++i) {
        emit("    "); emit_size(r->mail_preference[i]); emit(" ");
        /* RFC 7505: "0 ." says the domain accepts no mail */
        emit(r->mail[i][0] ? r->mail[i] : ". (null MX: accepts no mail)"); emit("\n");
    }
    if (r->have & KOS_IPINFO_HAVE_TXT) {
        emit(r->have & KOS_IPINFO_TXT_OF_ZONE ? "  TXT of the zone:\n" : "  TXT:\n");
        const char* t = r->txt;
        while (*t) {
            char line[KOS_SC_MAX_WRITE];
            uint32_t n = 0;
            while (*t && *t != '\n' && n + 1 < sizeof(line)) line[n++] = *t++;
            line[n] = 0;
            if (*t == '\n') ++t;
            emit("    "); emit(line); emit("\n");
        }
    }
    if (r->caa_count) {
        emit("  Certificates may be issued by (CAA):\n");
        for (uint32_t i = 0; i < r->caa_count; ++i) {
            emit("    "); emit(r->caa[i].tag); emit(" "); emit(r->caa[i].value[0] ? r->caa[i].value : "(none)");
            if (r->caa[i].flags & 128) emit("  (critical)");
            emit("\n");
        }
    } else if (!r->is_address && (r->have & KOS_IPINFO_HAVE_ZONE)) {
        emit("  Certificates (CAA): no restriction published: any CA may issue\n");
    }
    if (r->have & KOS_IPINFO_TRUNCATED) emit("  (an answer did not fit in 512 bytes: some records are missing)\n");
    emit("Not shown: the registrant (WHOIS/RDAP) and the TLS certificate, which need\n"
         "TCP and TLS access that KOs does not grant yet.\n");
    emit_size(r->queries); emit(" DNS questions, "); emit_size(r->elapsed_ms); emit(" ms\n");
    return r->address_count || (r->have & KOS_IPINFO_HAVE_ZONE) ? 0 : 1;
}

#ifdef KOS_TCP_SS_TEST
#include <kos/user_tcp_inventory.h>

static int ss_decimal(uint32_t value) {
    char text[11];
    unsigned cursor = sizeof(text) - 1;
    text[cursor] = 0;
    do {
        text[--cursor] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    return emit(text + cursor);
}

static int ss_address(uint32_t ip, uint16_t port) {
    if (!ip) return emit("*:*");
    for (unsigned shift = 24;; shift -= 8) {
        if (!ss_decimal((ip >> shift) & 255u)) return 0;
        if (!shift) break;
        if (!emit(".")) return 0;
    }
    return emit(":") && ss_decimal(port);
}

static int ss_tcp_list(int listeners_only) {
    kos_user_tcp_inventory_t view;
    if (snapshot(KOS_SC_TEST_TCP_INVENTORY, &view, sizeof(view)) != KOS_SC_OK ||
        view.size != sizeof(view) || view.count > KOS_TCP_INVENTORY_CAPACITY)
        return emit("ss: TCP snapshot unavailable.\n") ? 1 : 2;
    if (!emit("State       Local                 Peer                  RxQ TxQ\n")) return 1;
    unsigned shown = 0;
    for (unsigned i = 0; i < view.count; ++i) {
        const kos_user_tcp_row_t* row = &view.rows[i];
        if (listeners_only && row->state != KOS_TCP_LISTENING) continue;
        const char* state = row->state == KOS_TCP_LISTENING ? "LISTEN " :
            row->state == KOS_TCP_ESTABLISHED ? "ESTAB " :
            row->state == KOS_TCP_CLOSE_WAIT ? "CLOSE-WAIT " : 0;
        if (!state || !emit(state) || !ss_address(row->local_ipv4, row->local_port) || !emit(" ") ||
            !ss_address(row->remote_ipv4, row->remote_port) || !emit(" ") ||
            !ss_decimal(row->receive_bytes) || !emit(" ") || !ss_decimal(row->send_bytes) ||
            !emit("\n")) return 1;
        ++shown;
    }
    return shown || emit("ss: no visible TCP sockets.\n") ? 0 : 1;
}
#endif

static int ss_command(int argc, char** argv) {
    const char* usage = "Usage: ss [-tulnp]\n";
#ifdef KOS_TCP_SS_TEST
    int tcp = 0, udp = 0, listeners = 0;
#endif
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (eq(arg, "--help") || eq(arg, "-h"))
            return print(usage) &&
#ifdef KOS_TCP_SS_TEST
                   print("Read-only TCP snapshot; UDP and process names are unavailable.\n")
#else
                   print("Read-only TCP/UDP diagnostics; socket listing is not available yet.\n")
#endif
                ? 0 : 1;
        if (arg[0] != '-' || !arg[1]) {
            print(usage);
            return 2;
        }
        for (const char* flag = arg + 1; *flag; ++flag) {
            if (*flag != 't' && *flag != 'u' && *flag != 'l' && *flag != 'n' && *flag != 'p') {
                print(usage);
                return 2;
            }
#ifdef KOS_TCP_SS_TEST
            tcp |= *flag == 't';
            udp |= *flag == 'u';
            listeners |= *flag == 'l';
#endif
        }
    }

#ifdef KOS_TCP_SS_TEST
    if (udp && !emit("ss: UDP inventory unavailable.\n")) return 1;
    if (!tcp && udp) return 1;
    return ss_tcp_list(listeners);
#else
    // The legacy socket registry includes simulated listeners and kernel
    // pointers. It is not a table of Ring 3 TCP/UDP endpoints.
    print("ss: TCP/UDP socket listing unavailable in Ring 3.\n");
    return 1;
#endif
}

int kos_user_memtest(int argc, char** argv);
int kos_user_fputest(int argc, char** argv);
int kos_user_smpbench_worker(int argc, char** argv);

#ifdef KOS_RING3_DNS_TEST
#include <kos/user_dns.h>
/* The shared call() retries E_AGAIN; the asynchronous probe must observe it. */
static int32_t dns_call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static int dns_gui_probe(void) {
    static const char route[] = "route.test", slow[] = "slow.test";
    const int32_t h = kos_user_dns_start(route, sizeof(route) - 1, 5000);
    kos_user_dns_result_t answer = {77, 0x12345678u};
    if (h <= 0 || kos_user_dns_take(h, &answer) != KOS_SC_E_AGAIN ||
        answer.status != 77 || answer.ipv4 != 0x12345678u)
        return 151;
    int32_t status = KOS_SC_E_AGAIN;
    for (unsigned n = 0; n < 650 && status == KOS_SC_E_AGAIN; ++n) {
        call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
        status = kos_user_dns_take(h, &answer);
    }
    if (status != KOS_SC_OK || answer.status != KOS_SC_OK || answer.ipv4 != 0xc0000209u ||
        kos_user_dns_take(h, &answer) != KOS_SC_E_HANDLE ||
        kos_user_dns_cancel(h) != KOS_SC_E_HANDLE)
        return 152;
    const int32_t pending = kos_user_dns_start(slow, sizeof(slow) - 1, 5000);
    if (pending <= 0 || pending == h || kos_user_dns_take(pending, &answer) != KOS_SC_E_AGAIN ||
        kos_user_dns_cancel(pending) != KOS_SC_OK ||
        kos_user_dns_take(pending, &answer) != KOS_SC_E_HANDLE)
        return 153;
    return emit("DNS GUI wait PASS\n") ? 0 : 154;
}
static int dns_pair_child(int cancel) {
    static const char slow[] = "slow.test", route[] = "route.test", missing[] = "missing.test";
    const int32_t pending = cancel ? kos_user_dns_start(slow, sizeof(slow) - 1, 5000) : 0;
    const int32_t handle = cancel ? kos_user_dns_start(missing, sizeof(missing) - 1, 5000) :
                                   kos_user_dns_start(route, sizeof(route) - 1, 5000);
    if (handle <= 0 || (cancel && (pending <= 0 || pending == handle))) return 205;
    kos_user_dns_result_t response = {77, 0x12345678u};
    int32_t status = KOS_SC_E_AGAIN;
    for (unsigned tick = 0; tick < 500 && status == KOS_SC_E_AGAIN; ++tick) {
        if (cancel && kos_user_dns_take(pending, &response) != KOS_SC_E_AGAIN) return 206;
        status = kos_user_dns_take(handle, &response);
        if (status == KOS_SC_E_AGAIN) (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    if (status != KOS_SC_OK ||
        response.status != (cancel ? KOS_SC_E_NOT_FOUND : KOS_SC_OK) ||
        response.ipv4 != (cancel ? 0u : 0xc0000209u) ||
        kos_user_dns_take(handle, &response) != KOS_SC_E_HANDLE) return 207;
    if (cancel && (kos_user_dns_cancel(pending) != KOS_SC_OK ||
                   kos_user_dns_take(pending, &response) != KOS_SC_E_HANDLE)) return 208;
    return emit(cancel ? "DNS pair cancellation PASS\n" : "DNS pair resolution PASS\n") ? 0 : 209;
}

static int dns_deadline_probe(void) {
    static const char slow[] = "slow.test", route[] = "route.test";
    int32_t retired[2] = {};
    for (unsigned phase = 0; phase < 2; ++phase) {
        const char* name = phase ? route : slow;
        const unsigned length = phase ? sizeof(route) - 1 : sizeof(slow) - 1;
        kos_user_dns_result_t answers[2] = {{77, 0x12345678u}, {77, 0x12345678u}};
        int32_t handles[2], status[2] = {KOS_SC_E_AGAIN, KOS_SC_E_AGAIN};
        for (unsigned i = 0; i < 2; ++i) {
            handles[i] = kos_user_dns_start(name, length, phase ? 1500 : 900);
            if (handles[i] <= 0 || handles[i] == retired[0] || handles[i] == retired[1]) return 180;
        }
        if (handles[0] == handles[1]) return 181;
        for (unsigned n = 0; n < 250; ++n) {
            unsigned pending = 0;
            for (unsigned i = 0; i < 2; ++i) {
                if (status[i] == KOS_SC_E_AGAIN)
                    status[i] = kos_user_dns_take(handles[i], &answers[i]);
                if (status[i] == KOS_SC_E_AGAIN) {
                    if (answers[i].status != 77 || answers[i].ipv4 != 0x12345678u) return 182;
                    ++pending;
                }
            }
            if (!pending) break;
            (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
        }
        const int32_t expected = phase ? KOS_SC_OK : KOS_SC_E_TIMEOUT;
        for (unsigned i = 0; i < 2; ++i) {
            if (status[i] != KOS_SC_OK || answers[i].status != expected ||
                answers[i].ipv4 != (phase ? 0xc0000209u : 0)) return 183;
            if (kos_user_dns_cancel(handles[i]) != KOS_SC_E_HANDLE ||
                kos_user_dns_take(handles[i], &answers[i]) != KOS_SC_E_HANDLE)
                return 184;
            if (!phase) retired[i] = handles[i];
        }
    }
    return emit("dns deadline and reuse PASS\n") ? 0 : 185;
}

static int dns_standalone_probe(int cleanup_only) {
    if (!cleanup_only) {
        const int deadline = dns_deadline_probe();
        if (deadline) return deadline;
    }
    static const char slow[] = "slow.test", alias[] = "ALIAS.Test.", missing[] = "missing.test";
    static const char truncated[] = "truncated.test", disallowed[] = "outside.invalid";
    uint32_t first = 0, second = 0;
    int32_t h1 = dns_call(KOS_SC_DNS_START, (uint32_t)slow, sizeof(slow)-1, 1500);
    if (h1 < 1) return 101;
    if (cleanup_only) {
        if (h1 < 5 || dns_call(KOS_SC_DNS_CLOSE, h1 - 1, 0, 0) != KOS_SC_E_HANDLE) return 102;
        if (dns_call(KOS_SC_DNS_POLL, h1, (uint32_t)&first, 0) != KOS_SC_E_AGAIN ||
            call(KOS_SC_SLEEP_TICKS, 1, 0, 0) != KOS_SC_OK) return 103;
        return emit("dns cleanup PASS\n") ? 0 : 104; // reaper closes the unfinished handle.
    }
    const int32_t h2 = dns_call(KOS_SC_DNS_START, (uint32_t)alias, sizeof(alias)-1, 1500);
    if (h2 < 1 || h1 == h2 ||
        dns_call(KOS_SC_DNS_START, (uint32_t)missing, sizeof(missing)-1, 1500) != KOS_SC_E_CAPACITY ||
        dns_call(KOS_SC_DNS_POLL, h2, 1, 0) != KOS_SC_E_ADDRESS ||
        dns_call(KOS_SC_DNS_START, (uint32_t)disallowed, sizeof(disallowed)-1, 1500) != KOS_SC_E_ACCESS)
        return 105;
    int32_t status = KOS_SC_E_AGAIN;
    for (unsigned i = 0; i < 250 && status == KOS_SC_E_AGAIN; ++i) {
        if (dns_call(KOS_SC_DNS_POLL, h1, (uint32_t)&first, 0) != KOS_SC_E_AGAIN) return 106;
        status = dns_call(KOS_SC_DNS_POLL, h2, (uint32_t)&second, 0);
        if (status == KOS_SC_E_AGAIN) call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    kos_user_dns_result_t alias_answer = {};
    if (status != KOS_SC_OK || second != 0xc0000209u ||
        dns_call(KOS_SC_DNS_CLOSE, h1, 0, 0) != KOS_SC_OK ||
        dns_call(KOS_SC_DNS_POLL, h1, (uint32_t)&first, 0) != KOS_SC_E_HANDLE ||
        dns_call(KOS_SC_DNS_TAKE, h2, (uint32_t)&alias_answer, sizeof(alias_answer) - 1) != KOS_SC_E_ARGUMENT ||
        kos_user_dns_take(h2, (kos_user_dns_result_t*)1) != KOS_SC_E_ADDRESS ||
        kos_user_dns_take(h2, &alias_answer) != KOS_SC_OK || alias_answer.status != KOS_SC_OK ||
        alias_answer.ipv4 != second || kos_user_dns_take(h2, &alias_answer) != KOS_SC_E_HANDLE) return 107;
    static const char blocked[] = "blocked.test";
    const int32_t denied = dns_call(KOS_SC_DNS_START, (uint32_t)blocked, sizeof(blocked)-1, 1500);
    uint32_t untouched = 0x12345678u;
    if (denied <= 0) return 186;
    status = KOS_SC_E_AGAIN;
    for (unsigned i = 0; i < 250 && status == KOS_SC_E_AGAIN; ++i) {
        status = dns_call(KOS_SC_DNS_POLL, denied, (uint32_t)&untouched, 0);
        if (status == KOS_SC_E_AGAIN) call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    if (status != KOS_SC_E_ACCESS || untouched != 0x12345678u ||
        dns_call(KOS_SC_DNS_CLOSE, denied, 0, 0) != KOS_SC_OK) return 187;
    const int32_t h3 = dns_call(KOS_SC_DNS_START, (uint32_t)missing, sizeof(missing)-1, 1500);
    const int32_t h4 = dns_call(KOS_SC_DNS_START, (uint32_t)truncated, sizeof(truncated)-1, 1500);
    if (h3 < 1 || h4 < 1 || h3 == h1 || h4 == h2) return 108;
    int32_t a = KOS_SC_E_AGAIN, b = KOS_SC_E_AGAIN;
    kos_user_dns_result_t missing_answer = {77, 0x12345678u};
    for (unsigned i = 0; i < 250 && (a == KOS_SC_E_AGAIN || b == KOS_SC_E_AGAIN); ++i) {
        if (a == KOS_SC_E_AGAIN) a = kos_user_dns_take(h3, &missing_answer);
        if (b == KOS_SC_E_AGAIN) b = dns_call(KOS_SC_DNS_POLL, h4, (uint32_t)&second, 0);
        if (a == KOS_SC_E_AGAIN || b == KOS_SC_E_AGAIN) call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    kos_user_dns_result_t truncated_answer = {77, 0x12345678u};
    if (a != KOS_SC_OK || missing_answer.status != KOS_SC_E_NOT_FOUND || missing_answer.ipv4 != 0 ||
        kos_user_dns_take(h3, &missing_answer) != KOS_SC_E_HANDLE ||
        b != KOS_SC_E_TOO_LONG || kos_user_dns_take(h4, &truncated_answer) != KOS_SC_OK ||
        truncated_answer.status != KOS_SC_E_TOO_LONG || truncated_answer.ipv4 != 0 ||
        kos_user_dns_cancel(h4) != KOS_SC_E_HANDLE) return 109;
    return emit("dns nonblocking PASS\n") ? 0 : 110;
}
#endif

#ifdef KOS_RING3_TCP_TEST
#include <kos/user_tcp_test.h>
static int32_t tcp_test_call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static int32_t tcp_poll_with(uint32_t op, uint32_t handle, kos_user_tcp_result_t* reply) {
    for (unsigned i = 0; i < 600; ++i) {
        int32_t status = tcp_test_call(op, handle, (uint32_t)reply, sizeof(*reply));
        if (status != KOS_SC_E_AGAIN) return status;
        (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    return KOS_SC_E_TIMEOUT;
}
static int32_t tcp_test_poll(uint32_t handle, kos_test_tcp_result_t* reply) {
    return tcp_poll_with(KOS_SC_TEST_TCP_POLL, handle, reply);
}


#ifdef KOS_RING3_PASSIVE_TEST
static int32_t tcp_passive_poll(uint32_t handle, kos_user_tcp_result_t* reply) {
    return tcp_poll_with(KOS_SC_TCP_POLL, handle, reply);
}

static int tcp_passive_read_byte(uint32_t socket, uint8_t expected) {
    for (unsigned n = 0; n < 250; ++n) {
        kos_test_tcp_result_t reply;
        if (tcp_test_call(KOS_SC_TCP_READ, socket, 0, 1) != KOS_SC_OK ||
            tcp_passive_poll(socket, &reply))
            return 0;
        if (reply.result != KOS_SC_E_AGAIN)
            return reply.result == 1 && reply.count == 1 && reply.bytes[0] == expected;
        call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    return 0;
}

#ifndef KOS_RING3_LOOPBACK_TEST
// Host-forwarded e1000 only: the NIC-less fixtures retain their byte protocol.
// Each round completes before the next, so traffic spans multiple ring wraps.
static int tcp_passive_sustained(uint32_t socket) {
    uint8_t bytes[KOS_TEST_TCP_MAX_BYTES];
    kos_test_tcp_result_t reply;
    for (unsigned round = 0; round < 16; ++round) {
        for (unsigned got = 0; got < sizeof(bytes);) {
            if (tcp_test_call(KOS_SC_TEST_TCP_READ, socket, 1500, sizeof(bytes) - got) ||
                tcp_test_poll(socket, &reply) || reply.result <= 0 ||
                reply.count != (uint32_t)reply.result || reply.count > sizeof(bytes) - got) return 0;
            for (unsigned i = 0; i < reply.count; ++i) {
                unsigned pos = got + i;
                uint8_t expected = (uint8_t)(round * 19u + pos * 13u + (pos >> 8));
                if (reply.bytes[i] != expected) return 0;
                bytes[pos] = expected ^ 0xa5u;
            }
            got += reply.count;
        }
        for (unsigned attempt = 0, sent = 0; sent < sizeof(bytes); ++attempt) {
            if (attempt == 32 ||
                tcp_test_call(KOS_SC_TEST_TCP_WRITE, socket, (uint32_t)(bytes + sent), sizeof(bytes) - sent) ||
                tcp_test_poll(socket, &reply) || reply.count) return 0;
            if (reply.result == KOS_SC_E_AGAIN) {
                (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
                continue;
            }
            if (reply.result <= 0 || (uint32_t)reply.result > sizeof(bytes) - sent) return 0;
            sent += (uint32_t)reply.result;
        }
    }
    return 1;
}
#endif

#ifdef KOS_TCP_SS_TEST
static int tcp_passive_listener_row(const kos_user_tcp_row_t* row) {
    return row->state == KOS_TCP_LISTENING && row->local_ipv4 &&
        row->local_port == 19010 && !row->remote_ipv4 && !row->remote_port &&
        !row->receive_bytes && !row->send_bytes;
}
#endif

static int32_t tcp_passive_open(void) {
    for (unsigned n = 0; n < 100; ++n) {
        const int32_t listener = tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 19010, 0, 0);
        if (listener != KOS_SC_E_AGAIN) return listener;
        (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    return KOS_SC_E_TIMEOUT;
}

static int tcp_passive_cancel_probe(void) {
    kos_test_tcp_result_t reply;
    const int32_t listener = tcp_passive_open();
    if (listener <= 0 || tcp_passive_poll(listener, &reply) || reply.result || reply.count)
        return 174;
    // The host connects no peer during this probe. A timeout must leave the listener usable.
    if (tcp_test_call(KOS_SC_TCP_ACCEPT, listener, 200, 0) != KOS_SC_OK ||
        tcp_passive_poll(listener, &reply) || reply.result != KOS_SC_E_TIMEOUT || reply.count)
        return 175;
    if (tcp_test_call(KOS_SC_TCP_ACCEPT, listener, 5000, 0) != KOS_SC_OK ||
        call(KOS_SC_SLEEP_TICKS, 20, 0, 0) != KOS_SC_OK ||
        tcp_test_call(KOS_SC_TCP_POLL, listener, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_AGAIN ||
        tcp_test_call(KOS_SC_TCP_CANCEL, listener, 0, 0) != KOS_SC_OK ||
        tcp_test_call(KOS_SC_TCP_POLL, listener, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE ||
        tcp_test_call(KOS_SC_TCP_CANCEL, listener, 0, 0) != KOS_SC_E_HANDLE)
        return 176;
    // Rebind before this process exits, to verify release by cancel rather than by the reaper.
    const int32_t rebound = tcp_passive_open();
    if (rebound <= 0 || rebound == listener || tcp_passive_poll(rebound, &reply) || reply.result || reply.count ||
        tcp_test_call(KOS_SC_TCP_CLOSE, rebound, 0, 0) != KOS_SC_OK ||
        tcp_passive_poll(rebound, &reply) || reply.result || reply.count)
        return 177;
    return emit("TCP passive cancel and rebind PASS\n") ? 0 : 178;
}

static int tcp_passive_probe(int orderly_close) {
    if (tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 0, 0, 0) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 65536u + 19010u, 0, 0) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 19010, 1, 0) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 19011, 0, 0) != KOS_SC_E_ACCESS)
        return 201;
    if (tcp_test_call(KOS_SC_TEST_TCP_OPEN, 5000, 0, 0) != KOS_SC_E_ACCESS)
        return 160;
    const int32_t listener = tcp_passive_open();
    kos_test_tcp_result_t reply;
    if (listener <= 0 || tcp_passive_poll(listener, &reply) || reply.result || reply.count)
        return 161;
#ifdef KOS_TCP_SS_TEST
    kos_user_tcp_inventory_t view;
    for (unsigned n = 0; n < 100; ++n) {
        if (snapshot(KOS_SC_TEST_TCP_INVENTORY, &view, sizeof(view)) != KOS_SC_OK ||
            view.size != sizeof(view) || view.count > 1)
            return 172;
        if (view.count) break;
        call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    if (!view.count || !tcp_passive_listener_row(&view.rows[0])) return 173;
#endif
    if (tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 19010, 0, 0) != KOS_SC_E_EXISTS ||
        tcp_test_call(KOS_SC_TEST_TCP_LISTEN, 0, 0, 0) != KOS_SC_E_EXISTS ||
        tcp_test_call(KOS_SC_TCP_ACCEPT, listener, 5001, 0) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_ACCEPT, listener, 5000, 0) != KOS_SC_OK)
        return 162;
    int32_t status = KOS_SC_E_AGAIN;
    for (unsigned i = 0; i < 600 && status == KOS_SC_E_AGAIN; ++i) {
        status = tcp_test_call(KOS_SC_TCP_POLL, listener, 0, sizeof(reply));
        if (status == KOS_SC_E_AGAIN) call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    // A failed copyout must not consume the accept result.
    if (status != KOS_SC_E_ADDRESS) return 163;
#ifdef KOS_TCP_SS_TEST
    if (snapshot(KOS_SC_TEST_TCP_INVENTORY, &view, sizeof(view)) != KOS_SC_OK ||
        view.size != sizeof(view) || view.count != 1 || !tcp_passive_listener_row(&view.rows[0]))
        return 169;
#endif
    if (tcp_passive_poll(listener, &reply) || reply.result <= 0 ||
        reply.result == listener || reply.count)
        return 163;
    const uint32_t socket = (uint32_t)reply.result;
#ifdef KOS_TCP_SS_TEST
    for (unsigned n = 0; n < 100; ++n) {
        if (snapshot(KOS_SC_TEST_TCP_INVENTORY, &view, sizeof(view)) != KOS_SC_OK ||
            view.size != sizeof(view) || view.count > 2)
            return 170;
        if (view.count == 2) break;
        call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    if (view.count != 2 || !tcp_passive_listener_row(&view.rows[1]) ||
        view.rows[0].local_ipv4 != view.rows[1].local_ipv4 ||
        view.rows[0].state != KOS_TCP_ESTABLISHED ||
        view.rows[0].local_port != 19010 || view.rows[0].remote_ipv4 != 0x0a000202u ||
        !view.rows[0].local_ipv4 || !view.rows[0].remote_port || ss_tcp_list(0))
        return 171;
#endif
    if (orderly_close) {
        // The accepted stream must outlive the socket that was listening.
        if (tcp_test_call(KOS_SC_TCP_CLOSE, listener, 0, 0) != KOS_SC_OK ||
            tcp_passive_poll(listener, &reply) || reply.result || reply.count ||
            tcp_test_call(KOS_SC_TCP_CANCEL, listener, 0, 0) != KOS_SC_E_HANDLE)
            return 180;
#ifdef KOS_TCP_SS_TEST
        const kos_user_tcp_row_t accepted = view.rows[0];
        if (snapshot(KOS_SC_TEST_TCP_INVENTORY, &view, sizeof(view)) != KOS_SC_OK ||
            view.size != sizeof(view) || view.count != 1 ||
            view.rows[0].state != KOS_TCP_ESTABLISHED ||
            view.rows[0].local_ipv4 != accepted.local_ipv4 ||
            view.rows[0].local_port != accepted.local_port ||
            view.rows[0].remote_ipv4 != accepted.remote_ipv4 ||
            view.rows[0].remote_port != accepted.remote_port)
            return 188;
#endif
    }
    if (!tcp_passive_read_byte(socket, 81)) return 164;
    const uint8_t bytes[1] = {82};
    if (tcp_test_call(KOS_SC_TCP_WRITE, socket, (uint32_t)bytes, sizeof(bytes)) != KOS_SC_OK ||
        tcp_passive_poll(socket, &reply) || reply.result != 1 || reply.count)
        return 165;
#ifndef KOS_RING3_LOOPBACK_TEST
    if (!tcp_passive_sustained(socket)) return 203;
#endif
    // Wait for the peer to receive the reply before exiting with live handles.
    if (!tcp_passive_read_byte(socket, 83)) return 168;
    if (orderly_close) {
        if (tcp_test_call(KOS_SC_TCP_CLOSE, socket, 0, 0) != KOS_SC_OK ||
            tcp_passive_poll(socket, &reply) || reply.result || reply.count ||
            tcp_test_call(KOS_SC_TCP_CANCEL, socket, 0, 0) != KOS_SC_E_HANDLE)
            return 179;
        return emit("TCP passive listener independence PASS\n") ? 0 : 181;
    }
    // Keep both handles live: the host confirms closure and starts a second owner.
    return emit("TCP Ring 3 passive PASS\n") ? 0 : 166;
}
#endif

static int tcp_stream_probe(unsigned peer, int ss_probe) {
    const int32_t h = tcp_test_call(KOS_SC_TEST_TCP_OPEN, 5000, 0, 0);
    if (h <= 0) return 111;
    kos_test_tcp_result_t reply;
    if (tcp_test_poll(h, &reply) || reply.result || reply.count) return 112;
    uint8_t data[8], response[8];
    for (unsigned i = 0; i < 4; ++i) {
        data[i] = (uint8_t)((uint32_t)h >> (i * 8));
        data[4 + i] = (uint8_t)(1u + 16u*peer + i);
    }
    if (tcp_test_call(KOS_SC_TEST_TCP_WRITE, h, 0, sizeof(data)) != KOS_SC_E_ADDRESS ||
        tcp_test_call(KOS_SC_TEST_TCP_READ, h, 0, KOS_TEST_TCP_MAX_BYTES + 1u) != KOS_SC_E_ARGUMENT)
        return 114;
    // The local peer cannot send anything before receiving both requests.
    // Prove expiry with no bytes and then exercise both handles normally.
    if (tcp_test_call(KOS_SC_TEST_TCP_READ, h, 125, 1) != KOS_SC_OK ||
        tcp_test_poll(h, &reply) || reply.result != KOS_SC_E_TIMEOUT || reply.count)
        return 157;
    for (unsigned round = 0, sent = 0; sent < sizeof(data); ++round) {
        if (round == 300 || tcp_test_call(KOS_SC_TEST_TCP_WRITE, h, (uint32_t)(data + sent),
                                         sizeof(data) - sent) ||
            tcp_test_poll(h, &reply)) return 115;
        if (reply.result == KOS_SC_E_AGAIN) continue;
        if (reply.result <= 0 || (uint32_t)reply.result > sizeof(data) - sent) return 116;
        sent += (uint32_t)reply.result;
    }
    for (unsigned round = 0, received = 0; received < sizeof(data); ++round) {
        if (round == 300) return ss_probe ? 134 : 117;
        if (tcp_test_call(KOS_SC_TEST_TCP_READ, h, 5000, sizeof(data) - received))
            return 117;
        // A bad destination must not consume the ready result.
        int32_t bad = KOS_SC_E_AGAIN;
        for (unsigned attempt = 0; attempt < 300 && bad == KOS_SC_E_AGAIN; ++attempt) {
            bad = tcp_test_call(KOS_SC_TEST_TCP_POLL, h, 0, sizeof(reply));
            if (bad == KOS_SC_E_AGAIN) (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
        }
        if (bad != KOS_SC_E_ADDRESS || tcp_test_poll(h, &reply)) return 118;
        if (reply.result <= 0 || reply.count != (uint32_t)reply.result ||
            reply.count > sizeof(data) - received) return 119;
        for (unsigned i = 0; i < reply.count; ++i) response[received + i] = reply.bytes[i];
        received += reply.count;
    }
    uint32_t other = 0;
    for (unsigned i = 0; i < 4; ++i) {
        other |= (uint32_t)response[i] << (i * 8);
        if (response[4 + i] != (uint8_t)(121u + 16u*peer + i)) return 120;
    }
    if (!other || other == (uint32_t)h ||
        tcp_test_call(KOS_SC_TEST_TCP_POLL, other, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE ||
        tcp_test_call(KOS_SC_TEST_TCP_CANCEL, other, 0, 0) != KOS_SC_E_HANDLE) return 113;
#ifdef KOS_TCP_SS_TEST
    if (ss_probe) {
        kos_user_tcp_inventory_t view;
        if (snapshot(KOS_SC_TEST_TCP_INVENTORY, &view, sizeof(view)) != KOS_SC_OK ||
            view.size != sizeof(view) || view.count != 1 ||
            view.rows[0].state != KOS_TCP_ESTABLISHED ||
            view.rows[0].remote_ipv4 != 0x0a000264u ||
            view.rows[0].remote_port != 19000u + peer ||
            ss_tcp_list(0) != 0) return 133;
    }
#else
    (void)ss_probe;
#endif
    // Keep both handles live until both owners complete the negative checks.
    uint8_t ack = 42;
    if (tcp_test_call(KOS_SC_TEST_TCP_WRITE, h, (uint32_t)&ack, 1) ||
        tcp_test_poll(h, &reply) || reply.result != 1) return 130;
    for (unsigned i = 0;; ++i) {
        if (i == 300 || tcp_test_call(KOS_SC_TEST_TCP_READ, h, 0, 1) ||
            tcp_test_poll(h, &reply)) return 131;
        if (reply.result != KOS_SC_E_AGAIN) break;
        (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    if (reply.result != 1 || reply.count != 1 || reply.bytes[0] != 43) return 132;
    if (tcp_test_call(KOS_SC_TEST_TCP_CLOSE, h, 0, 0) || tcp_test_poll(h, &reply) || reply.result ||
        tcp_test_call(KOS_SC_TEST_TCP_CANCEL, h, 0, 0) != KOS_SC_E_HANDLE) return 121;
    return emit(peer ? "TCP stream 1 PASS\n" : "TCP stream 0 PASS\n") ? 0 : 122;
}

// Exit with an established socket, deliberately without CLOSE or CANCEL.
static int tcp_live_exit_probe(void) {
    const int32_t h = tcp_test_call(KOS_SC_TEST_TCP_OPEN, 5000, 0, 0);
    if (h <= 0) return 135;
    kos_test_tcp_result_t reply;
    if (tcp_test_poll(h, &reply) || reply.result || reply.count) return 136;
    uint8_t message[4], previous[4];
    for (unsigned i = 0; i < sizeof(message); ++i)
        message[i] = (uint8_t)((uint32_t)h >> (i * 8));
    for (unsigned sent = 0, tries = 0; sent < sizeof(message); ++tries) {
        if (tries == 300 || tcp_test_call(KOS_SC_TEST_TCP_WRITE, h, (uint32_t)(message + sent),
                                         sizeof(message) - sent) ||
            tcp_test_poll(h, &reply)) return 137;
        if (reply.result == KOS_SC_E_AGAIN) {
            (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
            continue;
        }
        if (reply.result <= 0 || (uint32_t)reply.result > sizeof(message) - sent) return 138;
        sent += (uint32_t)reply.result;
    }
    for (unsigned got = 0, tries = 0; got < sizeof(previous); ++tries) {
        if (tries == 300 || tcp_test_call(KOS_SC_TEST_TCP_READ, h, 0, sizeof(previous) - got) ||
            tcp_test_poll(h, &reply)) return 139;
        if (reply.result == KOS_SC_E_AGAIN) {
            (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
            continue;
        }
        if (reply.result <= 0 || reply.count != (uint32_t)reply.result ||
            reply.count > sizeof(previous) - got) return 140;
        for (unsigned i = 0; i < reply.count; ++i) previous[got++] = reply.bytes[i];
    }
    uint32_t stale = 0;
    for (unsigned i = 0; i < sizeof(previous); ++i) stale |= (uint32_t)previous[i] << (8 * i);
    if (stale && (stale == (uint32_t)h ||
        tcp_test_call(KOS_SC_TEST_TCP_POLL, stale, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE ||
        tcp_test_call(KOS_SC_TEST_TCP_CANCEL, stale, 0, 0) != KOS_SC_E_HANDLE)) return 141;
    return emit("TCP live owner exit PASS\n") ? 0 : 142;
}

static int tcp_gui_probe(void) {
    const int32_t h = tcp_test_call(KOS_SC_TEST_TCP_OPEN, 5000, 0, 0);
    kos_test_tcp_result_t reply;
    if (h <= 0 || tcp_test_poll(h, &reply) || reply.result || reply.count)
        return 143;
    if (tcp_test_call(KOS_SC_TEST_TCP_READ, h, 0, 1) != KOS_SC_OK ||
        tcp_test_poll(h, &reply) || reply.result != KOS_SC_E_AGAIN || reply.count)
        return 144;
    if (tcp_test_call(KOS_SC_TEST_TCP_READ, h, 99, 1) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TEST_TCP_READ, h, 65536, 1) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TEST_TCP_READ, h, 200, 1) != KOS_SC_OK ||
        tcp_test_poll(h, &reply) || reply.result != KOS_SC_E_TIMEOUT || reply.count)
        return 145;
    // The host sends nothing until it sees W; the same stream must survive
    // expiry and deliver a partial read when the peer sends a single byte.
    const uint8_t ready = 'W';
    if (tcp_test_call(KOS_SC_TEST_TCP_WRITE, h, (uint32_t)&ready, 1) != KOS_SC_OK ||
        tcp_test_poll(h, &reply) || reply.result != 1 || reply.count ||
        tcp_test_call(KOS_SC_TEST_TCP_READ, h, 5000, 2) != KOS_SC_OK ||
        tcp_test_poll(h, &reply))
        return 146;
    if (reply.result != 1 || reply.count != 1 || reply.bytes[0] != 'R' ||
        tcp_test_call(KOS_SC_TEST_TCP_READ, h, 5000, 1) != KOS_SC_OK ||
        tcp_test_call(KOS_SC_TEST_TCP_CANCEL, h, 0, 0) != KOS_SC_OK ||
        tcp_test_call(KOS_SC_TEST_TCP_POLL, h, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE)
        return 147;
    return emit("TCP GUI wait PASS\n") ? 0 : 148;
}

#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
static int tcp_local_write(uint32_t h, const uint8_t* bytes, unsigned count) {
    kos_test_tcp_result_t reply;
    for (unsigned sent = 0, attempt = 0; sent < count && attempt < 100; ++attempt) {
        if (tcp_test_call(KOS_SC_TCP_WRITE, h, (uint32_t)(bytes + sent), count - sent) ||
            tcp_poll_with(KOS_SC_TCP_POLL, h, &reply)) return 0;
        if (reply.result == KOS_SC_E_AGAIN) {
            (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
            continue;
        }
        if (reply.result <= 0 || reply.count || (uint32_t)reply.result > count - sent) return 0;
        sent += (unsigned)reply.result;
        if (sent == count) return 1;
    }
    return 0;
}

static int tcp_local_read(uint32_t h, uint8_t* bytes, unsigned count) {
    kos_test_tcp_result_t reply;
    for (unsigned got = 0; got < count;) {
        if (tcp_test_call(KOS_SC_TCP_READ, h, 1800, count - got) ||
            tcp_poll_with(KOS_SC_TCP_POLL, h, &reply) || reply.result <= 0 ||
            reply.count != (uint32_t)reply.result || reply.count > count - got) return 0;
        for (unsigned i = 0; i < reply.count; ++i) bytes[got++] = reply.bytes[i];
    }
    return 1;
}

static int tcp_local_foreign_denied(uint32_t own, uint32_t other) {
    kos_test_tcp_result_t reply;
    return other && own != other &&
        tcp_test_call(KOS_SC_TCP_READ, other, 0, 1) == KOS_SC_E_HANDLE &&
        tcp_test_call(KOS_SC_TCP_POLL, other, (uint32_t)&reply, sizeof(reply)) == KOS_SC_E_HANDLE &&
        tcp_test_call(KOS_SC_TCP_WRITE, other, (uint32_t)&own, 1) == KOS_SC_E_HANDLE &&
        tcp_test_call(KOS_SC_TCP_CLOSE, other, 0, 0) == KOS_SC_E_HANDLE &&
        tcp_test_call(KOS_SC_TCP_CANCEL, other, 0, 0) == KOS_SC_E_HANDLE;
}

// Exercise the shared ABI with exact byte patterns, not just the handle handshake.
#define TCP_LOCAL_ROUNDS 16u
#define TCP_LOCAL_BLOCK_BYTES 512u
_Static_assert(TCP_LOCAL_BLOCK_BYTES <= KOS_USER_TCP_MAX_BYTES, "local stream block");

static uint8_t tcp_local_pattern(unsigned round, unsigned pos) {
    return (uint8_t)(round * 19u + pos * 13u + (pos >> 8));
}

static int tcp_local_sustained(uint32_t h, int server) {
    uint8_t bytes[TCP_LOCAL_BLOCK_BYTES];
    for (unsigned round = 0; round < TCP_LOCAL_ROUNDS; ++round) {
        if (!server) {
            for (unsigned pos = 0; pos < sizeof(bytes); ++pos)
                bytes[pos] = tcp_local_pattern(round, pos);
            if (!tcp_local_write(h, bytes, sizeof(bytes))) return 0;
        }
        if (!tcp_local_read(h, bytes, sizeof(bytes))) return 0;
        for (unsigned pos = 0; pos < sizeof(bytes); ++pos) {
            const uint8_t expected = tcp_local_pattern(round, pos);
            if (bytes[pos] != (uint8_t)(expected ^ (server ? 0u : 0xa5u))) return 0;
            if (server) bytes[pos] ^= 0xa5u;
        }
        if (server && !tcp_local_write(h, bytes, sizeof(bytes))) return 0;
    }
    return 1;
}

static int tcp_local_role(int server, int cancel) {
    kos_test_tcp_result_t reply;
    uint32_t h = 0, other = 0;
    if (server) {
        if (tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 19010, 300) != KOS_SC_E_ACCESS ||
            tcp_test_call(KOS_SC_TCP_POLL, 1, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE)
            return 190;
        const int32_t listener = tcp_passive_open();
        if (listener <= 0 || tcp_passive_poll(listener, &reply) || reply.result ||
            tcp_test_call(KOS_SC_TCP_ACCEPT, listener, 5000, 0) ||
            tcp_passive_poll(listener, &reply) || reply.result <= 0) return 191;
        h = (uint32_t)reply.result;
        if (!tcp_local_read(h, (uint8_t*)&other, sizeof(other)) ||
            !tcp_local_foreign_denied(h, other) ||
            !tcp_local_write(h, (const uint8_t*)&h, sizeof(h))) return 192;
        if (!tcp_local_sustained(h, 1)) return 200;
        if (!emit("TCP local server 8192 each way PASS\n")) return 200;
        if (tcp_test_call(KOS_SC_TCP_READ, h, 1800, 1) || tcp_passive_poll(h, &reply) ||
            reply.result != (cancel ? KOS_SC_E_IO : 0) || reply.count) return 192;
        // The listener and accepted handle are reclaimed on process exit.
        return emit("TCP local server PASS\n") ? 0 : 193;
    }
    if (tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 19010, 0, 0) != KOS_SC_E_ACCESS ||
        tcp_test_call(KOS_SC_TCP_ACCEPT, 1, 300, 0) != KOS_SC_E_ACCESS ||
        tcp_test_call(KOS_SC_TEST_TCP_OPEN, 300, 0, 0) != KOS_SC_E_ACCESS ||
        tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0xc0000201u, 19010, 300) != KOS_SC_E_ACCESS ||
        tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 19011, 300) != KOS_SC_E_ACCESS ||
        tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 65536u + 19010u, 300) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 19010, 99) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 19010, 65536u + 300) != KOS_SC_E_ARGUMENT)
        return 194;
    // The pair is started together on independently scheduled CPUs. A
    // refused connection is retried while the local listener starts.
    for (unsigned attempt = 0; attempt < 50 && !h; ++attempt) {
        const int32_t next = tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 19010, 100);
        if (next > 0) {
            if (tcp_poll_with(KOS_SC_TCP_POLL, next, &reply)) return 195;
            if (!reply.result) h = (uint32_t)next;
            else if (reply.result != KOS_SC_E_IO && reply.result != KOS_SC_E_TIMEOUT) return 195;
        } else if (next != KOS_SC_E_CAPACITY) return 195;
        if (!h) (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 2, 0, 0);
    }
    if (!h ||
        tcp_test_call(KOS_SC_TEST_TCP_READ, h, 0, 1) != KOS_SC_E_ACCESS ||
        tcp_test_call(KOS_SC_TCP_READ, h, 0, KOS_USER_TCP_MAX_BYTES + 1u) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_WRITE, h, 0, 1) != KOS_SC_E_ADDRESS ||
        tcp_test_call(KOS_SC_TCP_POLL, h, (uint32_t)&reply, sizeof(reply) - 1) != KOS_SC_E_ARGUMENT ||
        tcp_test_call(KOS_SC_TCP_READ, h, 125, 1) ||
        tcp_poll_with(KOS_SC_TCP_POLL, h, &reply) ||
        reply.result != KOS_SC_E_TIMEOUT || reply.count ||
        !tcp_local_write(h, (const uint8_t*)&h, sizeof(h)) ||
        !tcp_local_read(h, (uint8_t*)&other, sizeof(other)) ||
        !tcp_local_foreign_denied(h, other)) return 196;
    if (!tcp_local_sustained(h, 0)) return 201;
    if (!emit("TCP local client 8192 each way PASS\n")) return 201;
    if (cancel) {
        if (tcp_test_call(KOS_SC_TCP_READ, h, 1800, 1) ||
            tcp_test_call(KOS_SC_TCP_CANCEL, h, 0, 0)) return 197;
    } else if (tcp_test_call(KOS_SC_TCP_CLOSE, h, 0, 0) ||
               tcp_poll_with(KOS_SC_TCP_POLL, h, &reply) || reply.result || reply.count) {
        return 197;
    }
    if (tcp_test_call(KOS_SC_TCP_POLL, h, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE ||
        tcp_test_call(KOS_SC_TCP_CANCEL, h, 0, 0) != KOS_SC_E_HANDLE) return 199;
    return emit("TCP local client PASS\n") ? 0 : 198;
}
#endif

static int tcp_cleanup_probe(const char* mode) {
    const int32_t h = tcp_test_call(KOS_SC_TEST_TCP_OPEN, 300, 0, 0);
    if (h <= 0) return 123;
    if (eq(mode, "probe-tcp-abandon")) {
        (void)tcp_test_call(KOS_SC_SLEEP_TICKS, 10, 0, 0);
        return emit("TCP exit cleanup queued\n") ? 0 : 124;
    }
    if (eq(mode, "probe-tcp-cancel")) {
        kos_test_tcp_result_t reply;
        if (tcp_test_call(KOS_SC_TEST_TCP_CANCEL, h, 0, 0) ||
            tcp_test_call(KOS_SC_TEST_TCP_POLL, h, (uint32_t)&reply, sizeof(reply)) != KOS_SC_E_HANDLE)
            return 125;
        return emit("TCP cancel PASS\n") ? 0 : 126;
    }
    kos_test_tcp_result_t reply;
    if (tcp_test_poll(h, &reply) || reply.result != KOS_SC_E_TIMEOUT || reply.count) return 127;
    return emit("TCP timeout PASS\n") ? 0 : 128;
}
#endif

int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || demo_revision != 1) return 1;
    if (argc > 0 && eq(argv[0], "help")) return help_command(argc, argv);
#ifdef KOS_RING3_TCP_TEST
    if (argc == 3 && (eq(argv[2], "0") || eq(argv[2], "1"))) {
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
        if (eq(argv[1], "tcp-local-role")) return tcp_local_role(eq(argv[2], "0"), 0);
#endif
        if (eq(argv[1], "tcp-stream"))
            return tcp_stream_probe((unsigned)(argv[2][0] - '0'), 0);
#ifdef KOS_TCP_SS_TEST
        if (eq(argv[1], "tcp-ss-stream"))
            return tcp_stream_probe((unsigned)(argv[2][0] - '0'), 1);
#endif
    }
    if (argc == 2 && (eq(argv[1], "probe-tcp-abandon") || eq(argv[1], "probe-tcp-cancel") ||
                      eq(argv[1], "probe-tcp-timeout"))) return tcp_cleanup_probe(argv[1]);
    if (argc == 2 && eq(argv[1], "probe-tcp-gui")) return tcp_gui_probe();
    if (argc == 2 && eq(argv[1], "probe-tcp-live-exit")) return tcp_live_exit_probe();
#ifdef KOS_RING3_PASSIVE_TEST
    if (argc == 2 && eq(argv[1], "probe-tcp-passive")) return tcp_passive_probe(0);
#ifndef KOS_RING3_LOOPBACK_TEST
    if (argc == 2 && eq(argv[1], "probe-tcp-passive-close")) return tcp_passive_probe(1);
#endif
    if (argc == 2 && eq(argv[1], "probe-tcp-passive-cancel")) return tcp_passive_cancel_probe();
    if (argc == 2 && eq(argv[1], "probe-tcp-passive-denied"))
        return tcp_test_call(KOS_SC_TCP_LISTEN_IPV4, 19010, 0, 0) == KOS_SC_E_ACCESS &&
            tcp_test_call(KOS_SC_TCP_CANCEL, 1, 0, 0) == KOS_SC_E_ACCESS &&
            emit("TCP passive capability denial PASS\n") ? 0 : 167;
#endif
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
    if (argc == 4 && eq(argv[1], "tcp-local-role") && eq(argv[3], "cancel"))
        return tcp_local_role(eq(argv[2], "0"), 1);
#endif
    if (argc == 2 && eq(argv[1], "tcp-ungranted"))
        return tcp_test_call(KOS_SC_TEST_TCP_OPEN, 300, 0, 0) == KOS_SC_E_ACCESS &&
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
            tcp_test_call(KOS_SC_TCP_CONNECT_IPV4, 0x7f000001u, 19010, 300) == KOS_SC_E_ACCESS &&
            tcp_test_call(KOS_SC_TCP_CANCEL, 1, 0, 0) == KOS_SC_E_ACCESS &&
#endif
            emit("TCP capability denial PASS\n") ? 0 : 129;
#endif
#ifndef KOS_RING3_LOOPBACK_PAIR_TEST
    if (argc == 2 && eq(argv[1], "tcp-abi-disabled"))
        return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_CONNECT_IPV4),
                                 0x7f000001u, 19010, 300) == KOS_SC_E_OPERATION &&
            kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_CANCEL),
                              1, 0, 0) == KOS_SC_E_OPERATION &&
#ifndef KOS_RING3_PASSIVE_TEST
            kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_LISTEN_IPV4),
                              19010, 0, 0) == KOS_SC_E_OPERATION &&
            kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_ACCEPT),
                              1, 300, 0) == KOS_SC_E_OPERATION &&
#endif
            emit("TCP connect disabled PASS\n") ? 0 : 199;
#endif
#ifndef KOS_RING3_DNS_TEST
    if (argc == 2 && eq(argv[1], "dns-abi-disabled")) {
        uint32_t answer[2];
        return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_DNS_TAKE),
                                 1, (uint32_t)answer, sizeof(answer)) == KOS_SC_E_OPERATION &&
            emit("DNS take disabled PASS\n") ? 0 : 200;
    }
#endif
    if (argc > 0 && (eq(argv[0], "top") || eq(argv[0], "process_monitor_app")))
        return top_command(argc, argv);
    if (argc > 0 && eq(argv[0], "lscpu")) return hardware_command(argc, argv, 0);
    if (argc > 0 && (eq(argv[0], "lshw") || eq(argv[0], "hardware_info_app")))
        return hardware_command(argc, argv, 1);
    if (argc > 0 && eq(argv[0], "ping")) return ping_command(argc, argv);
    if (argc > 0 && eq(argv[0], "traceroute")) return traceroute_command(argc, argv);
    if (argc > 0 && eq(argv[0], "portcheck")) return portcheck_command(argc, argv);
    if (argc > 0 && eq(argv[0], "ss")) return ss_command(argc, argv);
    if (argc > 0 && (eq(argv[0], "reboot") || eq(argv[0], "shutdown")))
        return power_command(argc, argv);
    if (argc > 0 && (eq(argv[0], "kcurses") || eq(argv[0], "kcurses_demo") ||
                     eq(argv[0], "kcursers_demo"))) {
        if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help")))
            return print("Usage: kcurses (Ring 3 console demo)\n") ? 0 : 1;
        return argc == 1 ? kcurses_demo() : 1;
    }
    if (argc > 0 && eq(argv[0], "mac")) return mac_command(argc, argv);
    if (argc > 0 && eq(argv[0], "ipinfo")) return ipinfo_command(argc, argv);
    if (argc > 0 && eq(argv[0], "date")) return date_command(argc, argv);
    if (argc > 0 && eq(argv[0], "smpbench-worker")) return kos_user_smpbench_worker(argc, argv);
    if (argc > 0 && eq(argv[0], "fputest")) return kos_user_fputest(argc, argv);
    if (argc > 0 && eq(argv[0], "memtest")) return kos_user_memtest(argc, argv);
    if (argc > 0 && eq(argv[0], "free")) return free_command(argc, argv);
    if (argc > 0 && eq(argv[0], "echo")) return echo(argc, argv);
    if (argc > 0 && eq(argv[0], "pwd")) return pwd(argc, argv);
    if (argc > 0 && eq(argv[0], "cat")) return cat(argc, argv);
    if (argc > 0 && eq(argv[0], "tree")) return tree_command(argc, argv);
    if (argc > 0 && eq(argv[0], "mkdir")) return mkdir_command(argc, argv);
    if (argc > 0 && eq(argv[0], "mv")) return mv_command(argc, argv);
    if (argc > 0 && eq(argv[0], "rm")) return rm_command(argc, argv);
    if (argc > 0 && (eq(argv[0], "ls") || eq(argv[0], "dir"))) return ls(argc, argv);
    if (argc > 0 && eq(argv[0], "ifconfig")) {
        if (argc == 1) return ifconfig();
        emit("ifconfig: Ring 3 supports read-only diagnostics\n");
        return 1;
    }
    if (argc > 1) {
#ifdef KOS_RING3_DNS_TEST
        if (eq(argv[1], "probe-dns-no-seed")) {
            static const char name[] = "route.test";
            for (unsigned n = 0; n < 6; ++n)
                if (dns_call(KOS_SC_DNS_START, (uint32_t)name, sizeof(name)-1, 1500)
                    != KOS_SC_E_UNAVAILABLE) return 202;
            return emit("DNS no seed denied PASS\n") ? 0 : 202;
        }
        if (eq(argv[1], "probe-dns")) return dns_standalone_probe(0);
        if (eq(argv[1], "probe-dns-cleanup")) return dns_standalone_probe(1);
        if (eq(argv[1], "probe-dns-gui")) return dns_gui_probe();
        if (argc == 3 && eq(argv[1], "dns-pair-child")) {
            if (eq(argv[2], "cancel")) return dns_pair_child(1);
            if (eq(argv[2], "resolve")) return dns_pair_child(0);
        }
#endif
        if (eq(argv[1], "ifconfig")) {
            if (argc == 2) return ifconfig();
            print("ifconfig: Ring 3 supports read-only diagnostics\n");
            return 1;
        }
#ifdef KOS_RING3_PROCESS_TEST
        if (eq(argv[1], "probe-monitor") && argc == 4 && length(argv[2]) == 8) {
            uint32_t target = 0;
            for (unsigned i = 0; i < 8; ++i) {
                const char ch = argv[2][i];
                target = (target << 4) | (uint32_t)(ch <= '9' ? ch-'0' : ch-'a'+10);
            }
            kos_user_monitor_info_t info;
            kos_user_process_info_t me;
            if (snapshot(KOS_SC_PROCESS_INFO, &me, sizeof(me)) != KOS_SC_OK ||
                snapshot(KOS_SC_PROCESS_LIST, &info, sizeof(info)) != KOS_SC_OK ||
                info.count > KOS_USER_MONITOR_ROWS || info.size != sizeof(info)) return 101;
            int self = 0, peer = 0;
            for (uint32_t i = 0; i < info.count; ++i) {
                if (!(info.rows[i].pid & 0x80000000u)) return 102;
                self |= info.rows[i].pid == me.pid;
                peer |= info.rows[i].pid == target;
            }
            if (!self || peer != eq(argv[3], "own")) return 103;
            const uint32_t before = info.tick;
            if (call(KOS_SC_SLEEP_TICKS, 0, 0, 0) != KOS_SC_E_ARGUMENT ||
                call(KOS_SC_SLEEP_TICKS, KOS_USER_SLEEP_MAX + 1, 0, 0) != KOS_SC_E_ARGUMENT ||
                call(KOS_SC_SLEEP_TICKS, 4, 0, 0) != KOS_SC_OK ||
                snapshot(KOS_SC_PROCESS_LIST, &info, sizeof(info)) != KOS_SC_OK ||
                info.tick - before < 4u) return 104;
            return 0;
        }
        if (eq(argv[1], "probe-cancel") && argc == 4 && length(argv[2]) == 8)
            return proc_probe(argv[2], eq(argv[3], "allow"));
        if (eq(argv[1], "probe-hold")) {
            if (file_probe(0) >= 64) return 89;
            for (;;) call(KOS_SC_YIELD, 0, 0, 0);
        }
        if (eq(argv[1], "probe-file") && (argc == 2 || argc == 3))
            return file_probe(argc == 3 ? argv[2] : 0);
#endif
        if (eq(argv[1], "cat") && argc == 3) return files(argv[2], KOS_SC_OPEN_READ, 0);
        if (eq(argv[1], "ls") && (argc == 2 || argc == 3))
            return files(argc == 3 ? argv[2] : ".", KOS_SC_OPEN_DIRECTORY, 0);
        if (eq(argv[1], "append") && argc == 4) return files(argv[2], KOS_SC_OPEN_APPEND, argv[3]);
        if (eq(argv[1], "read") && argc == 2) {
            const int32_t c = call(KOS_SC_CONSOLE_READ, KOS_SC_STDIN, 0, 0);
            if (c < 0) return failure(c);
            const char line[] = {'k', 'e', 'y', ':', ' ', c >= 32 ? (char)c : '?', '\n', 0};
            return print(line) ? 0 : 1;
        }
    }
    if (!print("Hello from KOs Ring 3 (CPL3)\n")) return 2;
    kos_user_process_info_t info;
    if (kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PROCESS_INFO),
                          (uint32_t)&info, sizeof(info), 0) != KOS_SC_OK) return 3;
    if (info.size != sizeof(info) || !print("cwd: ") || !print(info.cwd) || !print("\n")) return 3;
    for (int i = 0; i < argc; ++i) {
        if (!print("argv: ") || !print(argv[i]) || !print("\n")) return 2;
    }
    return 42;
}
