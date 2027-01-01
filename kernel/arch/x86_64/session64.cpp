// The x86-64 session (#389, tracker #378): programs from the disk, a shell
// in the desktop's terminal, Ring 3 windows.
//
// - The volume: the FAT32 data partition ("KOS64DATA", the KOs data type
//   GUID) of a virtio disk, found by drivers64.cpp in its GPT; the common
//   FAT32 driver (kernel/src/fs/fat32.cpp, compat/ headers) mounted over a
//   view of that partition. Writes reach only that partition's sectors (the
//   driver's rule) and, by the file policy, only /home and /tmp.
// - The operations Dispatch() leaves to it (kos/user_syscall64.h): the
//   files (kernel/include/process/x64_files.hpp), CHDIR, PROCESS_INFO,
//   CONSOLE_READ (the terminal's typed lines, a character at a time, E_AGAIN
//   while none), EXEC (a program file with argv) and the gfx windows
//   (kos/gfx.h, the x86-64 layout: the surface is 32 bytes).
// - The shell: /bin/sh.elf, started by the kernel when the volume is
//   mounted, started again a second after it ends.
// - When a process ends: its handles and windows go with it.
//
// Every entry here runs under the kernel lock (syscalls, the BSP's idle loop).
#include <drivers/blockdevice.hpp>
#include <fs/fat32.hpp>
#include <graphics/x64_desktop.hpp>
#include <kos/user_image64.h>
#include <memory/uaccess64.hpp>
#include <memory/vm64.hpp>
#include <process/x64_files.hpp>
#include <process/x64_process.hpp>


namespace vm = kos::vm64;
namespace px = kos::x64proc;
namespace ua = kos::uaccess64;
namespace xf = kos::x64files;
namespace gx = kos::x64gfx;
// COM1 (serial64.h, whose <stdint.h> types clash with filesystem.hpp's
// "using namespace kos::common")
extern "C" {
void kos64_putc(char c);
void kos64_puts(const char* s);
void kos64_put_hex(unsigned long long v);
void kos64_put_dec(unsigned long long v);
}

using u64 = kos::common::uint64_t;
using i64 = kos::common::int64_t;
using u32 = kos::common::uint32_t;
using i32 = kos::common::int32_t;
using u8 = kos::common::uint8_t;

void* operator new(unsigned long, void* p) noexcept;
vm::Phys& kos64_phys();
i64 kos64_proc_exec(u32 parent, const u8* file, u64 size, const char* name, const char* args, u32 bytes, u32 argc);
u32 kos64_proc_live(void);
gx::Desktop* kos64_desktop();
gx::Canvas& kos64_canvas();

extern "C" {
u64 kos64_data_sectors(void);
int kos64_data_io(int write, u64 lba, u32 count, u8* buf);
u64 kos64_now_us(void);
void* kos64_heap_alloc(u64 bytes);
void kos64_heap_free(void* p);
extern int kos64_fs_verbose;
}

namespace {

void puts(const char* s) { kos64_puts(s); }
void dec(u64 v) { kos64_put_dec(v); }

bool HasWord(const char* s, const char* w) {
    for (; s && *s; ++s) {
        const char* a = s;
        const char* b = w;
        while (*b && *a == *b) { ++a; ++b; }
        if (!*b && (*a == 0 || *a == ' ')) return true;
    }
    return false;
}

// ---- the volume

// The data partition as a disk of its own (sector 0 = its first sector)
struct PartitionView final : kos::drivers::BlockDevice {
    bool ReadSectors(u32 lba, u8 n, u8* buf) override { return kos64_data_io(0, lba, n, buf) == 0; }
    bool WriteSectors(u32 lba, u8 n, const u8* buf) override {
        return kos64_data_io(1, lba, n, const_cast<u8*>(buf)) == 0;
    }
};
alignas(16) u8 g_view_mem[sizeof(PartitionView)];
alignas(16) u8 g_fat_mem[sizeof(kos::fs::FAT32)];
alignas(16) u8 g_svc_mem[sizeof(xf::Service)];
xf::Service* g_svc;

// ---- processes

struct Window {
    u32 handle = 0, owner = 0, abi = 0;
    u32* pixels = nullptr;
};
struct Proc {
    bool used = false;
    xf::Process files;
};
Proc g_proc[px::kMaxProcesses];
Window g_win[gx::Desktop::kApps];

Proc* Find(u32 pid, bool create) {
    for (Proc& p : g_proc)
        if (p.used && p.files.pid == pid) return &p;
    if (!create) return nullptr;
    for (Proc& p : g_proc)
        if (!p.used) {
            p = Proc{};
            p.used = true;
            p.files.pid = pid;
            return &p;
        }
    return nullptr;
}

// The caller's memory, through its page tables
struct Memory final : xf::UserMemory {
    const vm::Space* s;
    bool In(void* dst, u64 user, u32 n) override {
        return ua::CopyFromUser(kos64_phys(), *s, dst, n, user, n) == ua::Result::Ok;
    }
    bool Out(u64 user, const void* src, u32 n) override {
        return ua::CopyToUser(kos64_phys(), *s, user, src, n) == ua::Result::Ok;
    }
    i32 String(char* dst, u32 cap, u64 user) override {
        for (u32 i = 0; i < cap; ++i) {
            if (ua::CopyFromUser(kos64_phys(), *s, dst + i, 1, user + i, 1) != ua::Result::Ok) return -1;
            if (!dst[i]) return i32(i);
        }
        return -2;
    }
};

// ---- the shell

u32 g_shell_pid;
u64 g_shell_next_us;        // when it may start (again)
u32 g_shell_starts;
bool g_session;
u8* g_exec_buf;              // a program read for EXEC (heap, KOS64_IMAGE_MAX bytes)

// Line input: the typed line being read, a character at a time
char g_in[gx::Desktop::kLineMax + 1];
u32 g_in_n, g_in_at;

px::Outcome Ret(i64 v) { return px::Outcome{px::Next::Return, v}; }

// ---- EXEC

struct ExecRequest {        // kos_user_exec_request_t
    u32 argc, bytes;
    char argv[KOS_SC_EXEC_ARGS];
};
static_assert(sizeof(ExecRequest) == 264, "the exec request of kos/user_syscall.h");

i64 Exec(Proc& me, u32 pid, const ExecRequest& r) {
    if (r.argc < 1 || r.argc > KOS_SC_EXEC_MAX_ARGS || r.bytes < 2 || r.bytes > KOS_SC_EXEC_ARGS) return KOS_SC_E_ARGUMENT;
    u32 nuls = 0;
    for (u32 i = 0; i < r.bytes; ++i) nuls += r.argv[i] == 0;
    if (nuls != r.argc || r.argv[r.bytes - 1] != 0 || r.argv[0] == 0) return KOS_SC_E_ARGUMENT;
    if (!g_exec_buf) g_exec_buf = static_cast<u8*>(kos64_heap_alloc(KOS64_IMAGE_MAX));
    if (!g_exec_buf) return KOS_SC_E_MEMORY;
    char path[xf::kPath];
    const i64 size = g_svc->Load(me.files, r.argv, g_exec_buf, KOS64_IMAGE_MAX, path);
    if (size < 0) return size;
    // A slot for the child's state first: a full table refuses before anything runs
    Proc* child_state = nullptr;
    for (Proc& p : g_proc)
        if (!p.used) child_state = &p;
    if (!child_state) return KOS_SC_E_CAPACITY;
    const i64 child = kos64_proc_exec(pid, g_exec_buf, u64(size), path, r.argv, r.bytes, r.argc);
    if (child < 0) return child;
    *child_state = Proc{};
    child_state->used = true;
    child_state->files.pid = u32(child);
    xf::Service::Inherit(child_state->files, me.files);
    puts("KOS64: session: process ");
    dec(pid);
    puts(" started ");
    puts(path);
    puts(" as pid ");
    dec(u64(child));
    puts("\n");
    return child;
}

// ---- gfx (kos/gfx.h, x86-64 layout)

struct GfxDesc {            // kos_gfx_window_desc_t
    u32 struct_size, abi_version, width, height, format, flags;
    char title[48];
};
struct GfxSurface {         // kos_gfx_surface_t: 32 bytes with a 64-bit pointer
    u32 struct_size, format, width, height, stride, length;
    u64 pixels;
};
static_assert(sizeof(GfxDesc) == KOS64_SC_GFX_DESC_SIZE, "kos_gfx_window_desc_t");
static_assert(sizeof(GfxSurface) == KOS64_SC_GFX_SURFACE_SIZE, "kos_gfx_surface_t on x86-64");
static_assert(sizeof(gx::Event) == KOS64_SC_GFX_EVENT_SIZE, "kos_gfx_event_t");
constexpr u32 kGfxAbi = 4, kFormatXrgb = 1;

i64 GfxError(i32 e) {
    switch (e) {
    case gx::err::kInvalid: return KOS_SC_E_ARGUMENT;
    case gx::err::kLimit: return KOS_SC_E_CAPACITY;
    case gx::err::kHandle: return KOS_SC_E_HANDLE;
    case gx::err::kNoMemory: return KOS_SC_E_MEMORY;
    }
    return KOS_SC_E_UNAVAILABLE;
}

Window* FindWindow(u32 owner, u64 handle) {
    for (Window& w : g_win)
        if (w.pixels && w.owner == owner && w.handle == handle) return &w;
    return nullptr;
}

u32 NowMs() { return u32(kos64_now_us() / 1000); }

i64 GfxOpen(u32 pid, Memory& m, u64 a, u64 b, u64 c) {
    gx::Desktop* d = kos64_desktop();
    if (!d) return KOS_SC_E_UNAVAILABLE;
    if (b != sizeof(GfxDesc) || c) return KOS_SC_E_ARGUMENT;
    GfxDesc desc;
    if (!m.In(&desc, a, sizeof desc)) return KOS_SC_E_ADDRESS;
    if (desc.struct_size != sizeof desc || desc.abi_version < 1 || desc.abi_version > kGfxAbi) return KOS_SC_E_UNSUPPORTED;
    if (desc.format != kFormatXrgb || desc.flags) return KOS_SC_E_UNSUPPORTED;
    if (!desc.width || !desc.height || desc.width > gx::Desktop::kMaxW || desc.height > gx::Desktop::kMaxH)
        return KOS_SC_E_ARGUMENT;
    desc.title[sizeof desc.title - 1] = 0;
    Window* slot = nullptr;
    for (Window& w : g_win)
        if (!w.pixels && !slot) slot = &w;
    if (!slot) return KOS_SC_E_CAPACITY;
    u32* buf = static_cast<u32*>(kos64_heap_alloc(u64(desc.width) * desc.height * 4));
    if (!buf) return KOS_SC_E_MEMORY;
    const i32 h = d->Open(kos64_canvas(), pid, desc.width, desc.height, desc.title, buf, NowMs());
    if (h < 0) {
        kos64_heap_free(buf);
        return GfxError(h);
    }
    *slot = Window{u32(h), pid, desc.abi_version, buf};
    puts("KOS64: gfx: process ");
    dec(pid);
    puts(" opened window ");
    dec(u64(h));
    puts(" \"");
    puts(desc.title);
    puts("\" ");
    dec(desc.width);
    puts("x");
    dec(desc.height);
    puts("\n");
    return h;
}

i64 GfxPresent(u32 pid, Memory& m, u64 a, u64 b, u64 c) {
    gx::Desktop* d = kos64_desktop();
    if (!d) return KOS_SC_E_UNAVAILABLE;
    if (c != sizeof(GfxSurface)) return KOS_SC_E_ARGUMENT;
    Window* w = FindWindow(pid, a);
    gx::Desktop::App* app = d->Find(pid, u32(a));
    if (!w || !app) return KOS_SC_E_HANDLE;
    GfxSurface s;
    if (!m.In(&s, b, sizeof s)) return KOS_SC_E_ADDRESS;
    if (s.struct_size != sizeof s || s.format != kFormatXrgb || s.width != app->w || s.height != app->h ||
        s.stride < s.width * 4 || s.stride % 4 || s.pixels % 4 ||
        u64(s.length) < u64(s.stride) * (s.height - 1) + u64(s.width) * 4)
        return KOS_SC_E_ARGUMENT;
    // Row by row, at most a page per copy, straight into the window's buffer
    for (u32 y = 0; y < s.height; ++y) {
        u8* dst = reinterpret_cast<u8*>(app->pixels + u64(y) * app->w);
        const u64 row = s.pixels + u64(y) * s.stride;
        for (u32 done = 0; done < s.width * 4;) {
            const u32 n = s.width * 4 - done > 4096 ? 4096 : s.width * 4 - done;
            if (!m.In(dst + done, row + done, n)) return KOS_SC_E_ADDRESS;
            done += n;
        }
    }
    return d->Presented(kos64_canvas(), pid, u32(a)) == 0 ? KOS_SC_OK : KOS_SC_E_HANDLE;
}

i64 GfxEvent(u32 pid, Memory& m, u64 a, u64 b, u64 c) {
    gx::Desktop* d = kos64_desktop();
    if (!d) return KOS_SC_E_UNAVAILABLE;
    if (c != sizeof(gx::Event)) return KOS_SC_E_ARGUMENT;
    Window* w = FindWindow(pid, a);
    if (!w) return KOS_SC_E_HANDLE;
    for (;;) {
        gx::Event e;
        const i32 r = d->NextEvent(pid, u32(a), e);
        if (r <= 0) return r < 0 ? KOS_SC_E_HANDLE : 0;
        const bool mouse = e.type >= gx::ev::kMouseDown && e.type <= gx::ev::kMouseMove;
        if (mouse && w->abi < 2) continue;          // ABI 1 windows get no mouse events
        if (!m.Out(b, &e, sizeof e)) return KOS_SC_E_ADDRESS;
        return 1;
    }
}

void FreeWindow(Window& w) {
    kos64_heap_free(w.pixels);
    w = Window{};
}

i64 GfxClose(u32 pid, u64 a, u64 b, u64 c) {
    gx::Desktop* d = kos64_desktop();
    if (!d) return KOS_SC_E_UNAVAILABLE;
    if (b || c) return KOS_SC_E_ARGUMENT;
    Window* w = FindWindow(pid, a);
    if (!w || d->Close(kos64_canvas(), pid, u32(a)) != w->pixels) return KOS_SC_E_HANDLE;
    puts("KOS64: gfx: process ");
    dec(pid);
    puts(" closed window ");
    dec(a);
    puts("\n");
    FreeWindow(*w);
    return KOS_SC_OK;
}

// ---- console input

i64 ConsoleRead(u64 a, u64 b, u64 c) {
    if (a != KOS_SC_STDIN || b || c) return KOS_SC_E_ARGUMENT;
    gx::Desktop* d = kos64_desktop();
    if (!d) return KOS_SC_E_UNAVAILABLE;
    if (g_in_at >= g_in_n) {
        const i32 n = d->TakeLine(g_in, sizeof g_in - 1);
        if (n < 0) return KOS_SC_E_AGAIN;
        g_in[n] = '\n';
        g_in_n = u32(n) + 1;
        g_in_at = 0;
    }
    return u8(g_in[g_in_at++]);
}

struct ProcessInfo {        // kos_user_process_info_t
    u32 size, pid, parent_thread, uid, gid;
    char cwd[KOS_SC_CWD_CAPACITY];
};
static_assert(sizeof(ProcessInfo) == KOS_SC_PROCESS_INFO_SIZE, "the process info of kos/user_syscall.h");
// No accounts on x86-64 yet: every process is the one session user
constexpr u32 kSessionUid = 1000, kSessionGid = 1000;

}  // namespace

// ---- the kernel's entries

// After the drivers (kernel64.c): the data partition mounted, if any
extern "C" void kos64_session_start(const char* cmdline) {
    kos64_fs_verbose = HasWord(cmdline, "kos64.fsverbose");
    g_svc = new (g_svc_mem) xf::Service();
    const u64 sectors = kos64_data_sectors();
    if (!sectors) {
        puts("KOS64: session: no KOs data partition: no programs from the disk; the terminal is the kernel's\n");
        return;
    }
    auto* view = new (g_view_mem) PartitionView();
    auto* fat = new (g_fat_mem) kos::fs::FAT32(view);
    if (!fat->Mount()) {
        puts("KOS64: error: session: the data partition is not a FAT32 volume the driver mounts\n");
        return;
    }
    g_svc->Attach(fat);
    u32 programs = 0;
    fat->EnumDirV2("/bin", [](const kos::fs::DirEntryV2* e, void* n) {
        if (!e->isDir) ++*static_cast<u32*>(n);
        return true;
    }, &programs);
    puts("KOS64: session: FAT32 data partition mounted (");
    dec(sectors / 2048);
    puts(" MiB); /bin holds ");
    dec(programs);
    puts(" files; writes only below /home and /tmp\n");
    g_session = true;
    g_shell_next_us = 0;
}

// The BSP's idle loop, at every wake (under the lock): the shell running
extern "C" void kos64_session_tick(void) {
    if (!g_session || g_shell_pid || kos64_now_us() < g_shell_next_us) return;
    static const char args[] = "/bin/sh.elf";
    ExecRequest r{};
    r.argc = 1;
    r.bytes = sizeof args;
    for (u32 i = 0; i < sizeof args; ++i) r.argv[i] = args[i];
    Proc kernel_side;                 // the kernel's own view: cwd "/"
    kernel_side.files.pid = 0;
    const i64 pid = Exec(kernel_side, 0, r);
    if (pid < 0) {
        puts("KOS64: error: session: /bin/sh.elf could not start, error ");
        dec(u64(-pid));
        puts("; trying again in 5 s\n");
        g_shell_next_us = kos64_now_us() + 5000000;
        return;
    }
    g_shell_pid = u32(pid);
    ++g_shell_starts;
    puts("KOS64: session: shell started (pid ");
    dec(u64(pid));
    puts(g_shell_starts == 1 ? ")\n" : "), again\n");
}

// The shell reads the terminal's lines: the kernel's own commands do not
extern "C" int kos64_session_reads_console(void) { return g_shell_pid != 0; }

// A process ended (process64.cpp, under the lock): its files and windows
extern "C" void kos64_session_ended(u32 pid) {
    if (Proc* p = Find(pid, false)) {
        const u32 open = xf::Service::OpenHandles(p->files);
        xf::Service::Release(p->files);
        p->used = false;
        if (open) {
            puts("KOS64: session: process ");
            dec(pid);
            puts(" ended with ");
            dec(open);
            puts(" files open: closed\n");
        }
    }
    gx::Desktop* d = kos64_desktop();
    for (Window& w : g_win) {
        if (!w.pixels || w.owner != pid) continue;
        if (d) d->Close(kos64_canvas(), pid, w.handle);
        puts("KOS64: gfx: process ");
        dec(pid);
        puts(" ended: window ");
        dec(w.handle);
        puts(" closed\n");
        FreeWindow(w);
    }
    if (pid == g_shell_pid) {
        g_shell_pid = 0;
        g_shell_next_us = kos64_now_us() + 1000000;
        g_in_n = g_in_at = 0;
        puts("KOS64: session: the shell ended; it starts again in 1 s\n");
    }
}

// The operations Dispatch() leaves (process64.cpp, Calls::More)
px::Outcome kos64_session_call(int slot, u32 pid, u32 parent, const vm::Space& space, u32 op, const px::Call& c) {
    (void)slot;
    Memory m;
    m.s = &space;
    switch (op) {
    case KOS_SC_CONSOLE_READ:
        return Ret(ConsoleRead(c.rdi, c.rsi, c.rdx));
    case KOS_SC_PROCESS_INFO: {
        if (c.rsi != sizeof(ProcessInfo) || c.rdx) return Ret(KOS_SC_E_ARGUMENT);
        ProcessInfo info{};
        info.size = sizeof info;
        info.pid = pid;
        info.parent_thread = parent;
        info.uid = kSessionUid;
        info.gid = kSessionGid;
        const Proc* p = Find(pid, false);
        const char* cwd = p ? p->files.cwd : "/";
        for (u32 i = 0; i + 1 < sizeof info.cwd && cwd[i]; ++i) info.cwd[i] = cwd[i];
        return Ret(m.Out(c.rdi, &info, sizeof info) ? KOS_SC_OK : KOS_SC_E_ADDRESS);
    }
    case KOS_SC_FILE_OPEN:
    case KOS_SC_FILE_READ:
    case KOS_SC_FILE_WRITE:
    case KOS_SC_FILE_CLOSE:
    case KOS_SC_FILE_LIST:
    case KOS_SC_FILE_MKDIR:
    case KOS_SC_FILE_RENAME:
    case KOS_SC_FILE_REMOVE:
    case KOS_SC_CHDIR: {
        Proc* p = Find(pid, true);
        if (!p) return Ret(KOS_SC_E_CAPACITY);
        return Ret(g_svc ? g_svc->Call(p->files, m, op, c.rdi, c.rsi, c.rdx) : KOS_SC_E_UNAVAILABLE);
    }
    case KOS_SC_EXEC: {
        if (!g_svc || !g_svc->Mounted()) return Ret(KOS_SC_E_UNAVAILABLE);
        if (c.rsi != sizeof(ExecRequest) || c.rdx) return Ret(KOS_SC_E_ARGUMENT);
        ExecRequest r;
        if (!m.In(&r, c.rdi, sizeof r)) return Ret(KOS_SC_E_ADDRESS);
        Proc* p = Find(pid, true);
        if (!p) return Ret(KOS_SC_E_CAPACITY);
        return Ret(Exec(*p, pid, r));
    }
    case KOS_SC_GFX_OPEN: return Ret(GfxOpen(pid, m, c.rdi, c.rsi, c.rdx));
    case KOS_SC_GFX_PRESENT: return Ret(GfxPresent(pid, m, c.rdi, c.rsi, c.rdx));
    case KOS_SC_GFX_EVENT: return Ret(GfxEvent(pid, m, c.rdi, c.rsi, c.rdx));
    case KOS_SC_GFX_CLOSE: return Ret(GfxClose(pid, c.rdi, c.rsi, c.rdx));
    }
    return Ret(KOS_SC_E_OPERATION);
}

// Ring 3's CONSOLE_WRITE (process64.cpp): to the terminal too
extern "C" void kos64_session_console(const char* text, u32 bytes) {
    if (gx::Desktop* d = kos64_desktop()) d->Write(kos64_canvas(), text, bytes);
}
