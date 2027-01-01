// sh: the x86-64 session's shell (#389). Started by the kernel from
// /bin/sh.elf on the data partition, in the desktop's terminal.
//
//   ls -l /bin          a program: /bin/<name>.elf (or a path with a '/')
//   cd DIR, pwd         the working directory (CHDIR, PROCESS_INFO)
//   echo TEXT [> FILE | >> FILE]   to the terminal, or a file (replaced / appended)
//   help, exit [CODE]
//
// Words are split at spaces; "double quotes" keep spaces. A program runs as
// a child (EXEC with argv) and the shell waits for it; how it ended is
// shown when it is not a plain exit 0.
#include "../../../../user/file_diagnostic.h"
#include <kos/user_syscall64.h>

#define LINE_MAX 200
#define MAX_ARGS 15

static char g_line[LINE_MAX + 1];

static int read_line(void) {
    unsigned n = 0;
    for (;;) {
        const int32_t c = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_READ), KOS_SC_STDIN, 0, 0);
        if (c == KOS_SC_E_AGAIN) {           // nothing typed yet: a tick later
            kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS), 2, 0, 0);
            continue;
        }
        if (c < 0) return -1;
        if (c == '\n') break;
        if (n < LINE_MAX) g_line[n++] = (char)c;
    }
    g_line[n] = 0;
    return (int)n;
}

static int split(char* s, char** argv) {
    int argc = 0;
    while (*s) {
        while (*s == ' ') ++s;
        if (!*s) break;
        if (argc == MAX_ARGS) return -1;
        char* out = s;
        argv[argc++] = out;
        int quoted = 0;
        while (*s && (quoted || *s != ' ')) {
            if (*s == '"') { quoted = !quoted; ++s; continue; }
            *out++ = *s++;
        }
        if (*s) ++s;
        *out = 0;
        if (quoted) return -2;
    }
    return argc;
}

static void cwd(char* out, unsigned cap) {
    kos_user_process_info_t info;
    out[0] = 0;
    if (call(KOS_SC_PROCESS_INFO, (uintptr_t)&info, sizeof info, 0) != KOS_SC_OK) return;
    unsigned i = 0;
    for (; i + 1 < cap && info.cwd[i]; ++i) out[i] = info.cwd[i];
    out[i] = 0;
}

static int copy(char* dst, unsigned cap, const char* a, const char* b) {
    unsigned n = 0;
    for (; *a; ++a) { if (n + 1 >= cap) return 0; dst[n++] = *a; }
    for (; b && *b; ++b) { if (n + 1 >= cap) return 0; dst[n++] = *b; }
    dst[n] = 0;
    return 1;
}

// echo, to the terminal or into a file
static int echo(int argc, char** argv) {
    int end = argc, append = -1;
    const char* file = 0;
    for (int i = 1; i < argc; ++i)
        if (eq(argv[i], ">") || eq(argv[i], ">>")) {
            if (i + 2 != argc) { emit("echo: one file after > or >>\n"); return 1; }
            append = eq(argv[i], ">>");
            file = argv[i + 1];
            end = i;
            break;
        }
    char text[LINE_MAX + 2];
    unsigned n = 0;
    for (int i = 1; i < end; ++i) {
        for (const char* p = argv[i]; *p && n < LINE_MAX; ++p) text[n++] = *p;
        if (i + 1 < end && n < LINE_MAX) text[n++] = ' ';
    }
    text[n++] = '\n';
    text[n] = 0;
    if (!file) return emit(text) ? 0 : 1;
    if (!append) {                          // ">": the old file goes first
        const int32_t r = call(KOS_SC_FILE_REMOVE, (uintptr_t)file, 0, 0);
        if (r < 0 && r != KOS_SC_E_NOT_FOUND) return file_problem("echo", file, r);
    }
    const int32_t h = call(KOS_SC_FILE_OPEN, (uintptr_t)file, KOS_SC_OPEN_APPEND, 0);
    if (h < 0) return file_problem("echo", file, h);
    const int32_t w = call(KOS_SC_FILE_WRITE, (uintptr_t)h, (uintptr_t)text, n);
    call(KOS_SC_FILE_CLOSE, (uintptr_t)h, 0, 0);
    return w == (int32_t)n ? 0 : file_problem("echo", file, w < 0 ? w : KOS_SC_E_IO);
}

static int run(int argc, char** argv) {
    char path[KOS_SC_EXEC_ARGS];
    int slash = 0;
    for (const char* p = argv[0]; *p; ++p) slash |= *p == '/';
    if (!(slash ? copy(path, sizeof path, argv[0], 0) : copy(path, sizeof path, "/bin/", argv[0])) ||
        (!slash && !copy(path, sizeof path, path, ".elf"))) {
        emit("sh: name too long\n");
        return 1;
    }
    kos_user_exec_request_t req;
    req.argc = (uint32_t)argc;
    req.bytes = 0;
    for (int i = 0; i < argc; ++i) {
        const char* a = i ? argv[i] : path;
        do {
            if (req.bytes >= sizeof req.argv) { emit("sh: arguments too long\n"); return 1; }
            req.argv[req.bytes++] = *a;
        } while (*a++);
    }
    const int32_t pid = call(KOS_SC_EXEC, (uintptr_t)&req, sizeof req, 0);
    if (pid == KOS_SC_E_NOT_FOUND) {
        emit("sh: ");
        emit(argv[0]);
        emit(": command not found\n");
        return 127;
    }
    if (pid < 0) return file_problem("sh", path, pid);
    kos64_wait_t w;
    const int32_t r = call(KOS_SC_WAIT, (uintptr_t)pid, (uintptr_t)&w, sizeof w);
    if (r != pid) { emit("sh: wait failed\n"); return 1; }
    if (w.how == KOS64_END_FAULTED) {
        emit("sh: ");
        emit(argv[0]);
        emit(": ended by a fault, vector ");
        emit_size(w.code);
        emit("\n");
        return 128 + (int)w.code;
    }
    if (w.code) {
        emit("[exit ");
        emit_size(w.code);
        emit("]\n");
    }
    return (int)w.code;
}

int main(void) {
    emit("KOs x86-64 shell. Programs in /bin; type 'help'.\n");
    for (;;) {
        char dir[KOS_SC_CWD_CAPACITY];
        cwd(dir, sizeof dir);
        emit("kos:");
        emit(dir);
        emit("$ ");
        if (read_line() < 0) return 1;
        char* argv[MAX_ARGS + 1];
        const int argc = split(g_line, argv);
        if (argc == -1) { emit("sh: too many words\n"); continue; }
        if (argc == -2) { emit("sh: a quote is not closed\n"); continue; }
        if (argc == 0) continue;
        argv[argc] = 0;
        if (eq(argv[0], "exit")) {
            int code = 0;
            for (const char* p = argc > 1 ? argv[1] : ""; *p >= '0' && *p <= '9'; ++p) code = code * 10 + (*p - '0');
            return code & 255;
        } else if (eq(argv[0], "cd")) {
            const char* to = argc > 1 ? argv[1] : "/home";
            const int32_t r = call(KOS_SC_CHDIR, (uintptr_t)to, 0, 0);
            if (r < 0) file_problem("cd", to, r);
        } else if (eq(argv[0], "pwd")) {
            emit(dir);
            emit("\n");
        } else if (eq(argv[0], "echo")) {
            echo(argc, argv);
        } else if (eq(argv[0], "help")) {
            emit("built in: cd [DIR], pwd, echo TEXT [> FILE | >> FILE], help, exit [CODE]\n"
                 "programs: ls [-l] [-a] [DIR], cat FILE..., mkdir [-p] DIR..., rm FILE..., mv FROM TO,\n"
                 "          gfxdemo [2] (a window: arrows move, Esc closes)\n"
                 "writable: /home and /tmp; /bin is read-only\n");
        } else {
            run(argc, argv);
        }
    }
}
