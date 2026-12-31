// x86-64 Ring 3 processes (#385), with the decisions of
// kernel/include/process/x64_process.hpp.
//
// - Each process: its own address space (private copies of the built-in
//   image, kos/user_image64.h, and a stack above an unmapped guard page),
//   its own kernel stack (RSP0, above a guard page), and its own 512-byte
//   FXSAVE area. A new process starts from the reset FPU/SSE state.
// - Context switch: every entry from Ring 3 leaves its frame at the top of
//   the process's kernel stack (traps.S). Switching is returning another
//   frame from kos64_interrupt: CR3, TSS.RSP0 and the FPU state follow.
//   The kernel's own idle loop (kos64_processes_run) is the context that
//   runs when no process is ready.
// - Preemption on every PIT tick (10 ms) when another process is ready;
//   YIELD, SLEEP, WAIT and EXIT switch at once.
// - System calls (int $0x83, the only gate Ring 3 may use) go through
//   Dispatch(); user memory only through uaccess64 (the process's own page
//   tables, never its address in Ring 0).
// - A process's fault ends it (its parent's WAIT reports vector, error code
//   and CR2) and the kernel goes on. Its space is freed at once; the slot
//   stays a zombie until the parent waits.
// - Before any process resumes, its frame must be a Ring 3 frame
//   (SafeUserFrame): a corrupted saved frame stops the kernel; invalid
//   live Ring 3 state ends only the process. No Ring 0 fallback.
#include <interrupts/x64_interrupts.hpp>
#include <kos/user_image64.h>
#include <memory/vm64.hpp>
#include <process/x64_process.hpp>
#include <process/elf64_loader.hpp>

extern "C" {
#include "serial64.h"
}

namespace vm = kos::vm64;
namespace x = kos::x64irq;
namespace px = kos::x64proc;
namespace ua = kos::uaccess64;
using u64 = kos::common::uint64_t;
using i64 = kos::common::int64_t;
using u32 = kos::common::uint32_t;
using u16 = kos::common::uint16_t;
using u8 = kos::common::uint8_t;

vm::Frames& kos64_frames();
vm::Phys& kos64_phys();
const vm::Space& kos64_kernel_space();
vm::Features kos64_features();
u64 kos64_frames_in_use();
u64 kos64_stack_alloc(u64 pages);
void kos64_set_rsp0(u64 top);
void* operator new(unsigned long, void* p) noexcept;

extern "C" {
extern const u8 kos64_user_image[], kos64_user_image_end[];
extern const u8 kos64_elf_hello[], kos64_elf_hello_end[];
extern const u8 kos64_elf_fault[], kos64_elf_fault_end[];
}

namespace {

inline u64 cr0() { u64 v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
inline u64 cr3() { u64 v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
inline u64 cr4() { u64 v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
inline void set_cr0(u64 v) { __asm__ volatile("mov %0, %%cr0" : : "r"(v) : "memory"); }
inline void set_cr3(u64 v) { __asm__ volatile("mov %0, %%cr3" : : "r"(v) : "memory"); }
inline void set_cr4(u64 v) { __asm__ volatile("mov %0, %%cr4" : : "r"(v) : "memory"); }

void puts(const char* s) { kos64_puts(s); }
void hex(u64 v) { kos64_put_hex(v); }
void dec(u64 v) { kos64_put_dec(v); }

constexpr u64 kKernelStackPages = 4;

struct alignas(16) Proc {
    u8 fx[512];                       // FXSAVE area (16-byte aligned)
    alignas(16) u8 space_mem[sizeof(vm::Space)];
    vm::Space* space = nullptr;       // null once the process has ended
    u64 kstack = 0;                   // its kernel stack's top (RSP0), kept for the slot
    x::Frame* frame = nullptr;        // where it resumes
    u64 wait_record = 0;              // WAIT: the user address of the record
    u64 program = 0;
};

alignas(16) u8 g_table_mem[sizeof(px::Table)];
alignas(16) u8 g_fx_reset[512];       // the reset FPU/SSE state every process starts with
Proc g_procs[px::kMaxProcesses];
px::Table* g_table;
volatile int g_active;                // processes are running: the hooks below act
int g_current = -1;                   // the running process's slot; -1: the kernel's idle loop
x::Frame* g_idle_frame;
u64 g_kernel_root;
volatile u64 g_ticks;
u64 g_created, g_switches, g_preemptions, g_syscalls, g_faults;
const kos64_image_header_t* g_image;
px::End g_init_end;
volatile int g_init_done;
int g_selftest_ring0_frame;           // kos64.selftest=ring0-frame

// ---- the FPU

inline void fxsave(u8* area) { __asm__ volatile("fxsave64 (%0)" : : "r"(area) : "memory"); }
inline void fxrstor(const u8* area) { __asm__ volatile("fxrstor64 (%0)" : : "r"(area) : "memory"); }

// CR0: EM off, MP on, TS off; CR4: OSFXSR, OSXMMEXCPT. The kernel itself is
// built without SSE/x87, so the state only changes in Ring 3.
bool FpuInit() {
    u32 a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 24)) || !(d & (1u << 25))) return false;   // FXSR, SSE (always in x86-64)
    set_cr0((cr0() & ~((1ull << 2) | (1ull << 3))) | (1ull << 1));
    set_cr4(cr4() | (1ull << 9) | (1ull << 10));
    const u32 mxcsr = 0x1F80;
    __asm__ volatile("fninit\n ldmxcsr %0" : : "m"(mxcsr));
    for (int i = 0; i < 512; ++i) g_fx_reset[i] = 0;
    fxsave(g_fx_reset);
    // Only the control part (FCW, FSW, FTW, MXCSR...) comes from the CPU: the
    // x87 and XMM registers are zero, not whatever they held before
    for (int i = 32; i < 512; ++i) g_fx_reset[i] = 0;
    return true;
}

// ---- the image

bool ImageValid(const kos64_image_header_t* h, u64 size) {
    if (size < sizeof *h || h->magic != KOS64_IMAGE_MAGIC || h->version != KOS64_IMAGE_VERSION) return false;
    const u64 base = KOS64_IMAGE_BASE;
    if (h->text_end <= base || (h->text_end & (vm::kPage - 1))) return false;
    if (h->entry < base || h->entry >= h->text_end) return false;
    if (h->data_end < h->text_end || h->bss_end < h->data_end) return false;
    if (h->bss_end - base > KOS64_IMAGE_MAX) return false;
    if (h->data_end - base != size) return false;
    return h->programs == KOS64_BUILTIN_PROGRAMS;
}

u64 PageUp(u64 v) { return (v + vm::kPage - 1) & ~(vm::kPage - 1); }

constexpr u64 kUserStackBase = KOS64_STACK_TOP - KOS64_STACK_PAGES * vm::kPage;
constexpr u64 kImageLimit = kUserStackBase - vm::kPage;
bool MapUserStack(vm::Space& s) {
    return s.MapFresh(kUserStackBase,KOS64_STACK_PAGES*vm::kPage,
                      vm::kRead|vm::kWrite|vm::kUser) == vm::Error::Ok;
}

// Private copies of the built-in flat image: text RX, data and bss RW
// (NX), the stack RW with an unmapped guard. Zeroed frames.
bool MapImage(vm::Space& s) {
    const kos64_image_header_t& h = *g_image;
    const u64 base = KOS64_IMAGE_BASE, data = h.text_end, end = PageUp(h.bss_end);
    if (s.MapFresh(base, data - base, vm::kRead | vm::kExec | vm::kUser) != vm::Error::Ok) return false;
    if (end > data && s.MapFresh(data, end - data, vm::kRead | vm::kWrite | vm::kUser) != vm::Error::Ok) return false;
    if (!MapUserStack(s)) return false;
    vm::Phys& phys = kos64_phys();
    const u64 bytes = u64(kos64_user_image_end - kos64_user_image);
    for (u64 off = 0; off < bytes; off += vm::kPage) {
        u8* page = reinterpret_cast<u8*>(phys.Table(s.Query(base + off).pa));
        const u64 n = bytes - off < vm::kPage ? bytes - off : vm::kPage;
        for (u64 i = 0; i < n; ++i) page[i] = kos64_user_image[off + i];
    }
    return true;
}

// ---- switching

[[noreturn]] void Stop(const char* why, const x::Frame* f) {
    puts("KOS64: kernel panic: ");
    puts(why);
    if (f) {
        puts(": RIP ");
        hex(f->rip);
        puts(" CS ");
        hex(f->cs);
        puts(" RFLAGS ");
        hex(f->rflags);
        puts(" RSP ");
        hex(f->rsp);
        puts(" SS ");
        hex(f->ss);
    }
    puts("\nKOS64: halted\n");
    for (;;) __asm__ volatile("cli; hlt");
}

// Where the running context resumes, saved before any switch
void Save(x::Frame* f) {
    if (g_current < 0) { g_idle_frame = f; return; }
    Proc& p = g_procs[g_current];
    // From Ring 3 the CPU switched to RSP0: the frame sits at its top
    if (reinterpret_cast<u64>(f) + sizeof(x::Frame) != p.kstack) Stop("a process's frame is not on its kernel stack", f);
    p.frame = f;
}

// Resume `next` (a slot, or -1 for the idle loop) after the running context
// was saved (or ended).
x::Frame* Resume(int next) {
    const int prev = g_current;
    if (prev >= 0 && prev != next && g_procs[prev].space) fxsave(g_procs[prev].fx);
    if (next != prev) ++g_switches;
    if (next < 0) {
        set_cr3(g_kernel_root);
        g_current = -1;
        return g_idle_frame;
    }
    Proc& p = g_procs[next];
    const x::Frame* f = p.frame;
    if (!px::SafeUserFrame(f->rip, f->cs, f->rflags, f->rsp, f->ss))
        Stop("a process would resume with a frame that is not Ring 3; no Ring 0 fallback", f);
    if (next != prev) {
        set_cr3(p.space->Root());
        kos64_set_rsp0(p.kstack);
        fxrstor(p.fx);
    }
    g_table->SetRunning(next);
    g_current = next;
    return p.frame;
}

// The running process gives the CPU away (it stays ready)
x::Frame* Switch(x::Frame* f) {
    Save(f);
    if (g_current >= 0 && g_table->StateOf(g_current) == px::State::Running) g_table->SetReady(g_current);
    return Resume(g_table->PickNext(g_current));
}

// A WAIT that blocked gets its child: the record into the waiter's own
// pages (its tables, whatever CR3 holds), the pid into its RAX.
void CompleteWait(const px::Reaped& r) {
    Proc& w = g_procs[r.waiter];
    const kos64_wait_t rec = px::WaitRecord(r);
    const ua::Result res = ua::CopyToUser(kos64_phys(), *w.space, w.wait_record, &rec, sizeof rec);
    w.frame->rax = u64(res == ua::Result::Ok ? i64(r.pid) : px::AddressError(res));
}

// The running process ends: its space goes now (off its CR3 first), its
// slot becomes a zombie or free, a waiting parent gets the result.
x::Frame* EndCurrent(const px::End& end) {
    const int me = g_current;
    Proc& p = g_procs[me];
    set_cr3(g_kernel_root);
    p.space->Destroy();
    p.space = nullptr;
    p.frame = nullptr;
    if (g_table->Pid(me) == 1) { g_init_end = end; g_init_done = 1; }
    g_current = -1;                    // nothing to save: its frame is gone
    const px::Reaped r = g_table->Exit(me, end);
    if (r.waiter >= 0) CompleteWait(r);
    return Resume(g_table->PickNext(me));
}

// Validate the real, live user frame before saving it for a switch or
// returning directly. A hardware frame from an active Ring 3 process can
// contain invalid user addresses or flags (e.g. NT set with POPFQ). End
// only that process. An unexpected kernel frame/stack is still fatal.
// The synthetic fault is reported to WAIT, with no error selector or CR2.
x::Frame* RejectInvalidUserFrame(x::Frame* f) {
    if (!g_active || g_current < 0) return nullptr;
    if (!f->FromUser())
        Stop("a process has a Ring 0 return frame; no Ring 0 fallback", f);
    Save(f);
    const bool control = px::SafeUserControl(f->cs, f->rflags, f->ss);
    const u32 vector = control ? px::UserReturnAddressFault(f->rip, f->rsp) : 13;
    if (!vector) return nullptr;
    ++g_faults;
    puts("KOS64: process ");
    dec(g_table->Pid(g_current));
    puts(control ? ": user fault: invalid user return address: " :
                   ": user fault: invalid user return control: ");
    puts(vector == 12 ? "#SS" : "#GP");
    puts(": ended, the kernel goes on\n");
    px::End end;
    end.how = KOS64_END_FAULTED;
    end.code = vector;
    return EndCurrent(end);
}

// ---- system calls

struct Calls final : px::Env {
    int slot;
    x::Frame* frame;
    const vm::Space& Space() const { return *g_procs[slot].space; }
    ua::Result CopyIn(void* dst, u64 capacity, u64 user, u64 bytes) override {
        return ua::CopyFromUser(kos64_phys(), Space(), dst, capacity, user, bytes);
    }
    ua::Result CopyOut(u64 user, const void* src, u64 bytes) override {
        return ua::CopyToUser(kos64_phys(), Space(), user, src, bytes);
    }
    ua::Result CheckOut(u64 user, u64 bytes) override { return ua::CheckPages(Space(), user, bytes, true); }
    void Console(const char* text, u32 bytes) override {
        char c[2] = {0, 0};
        for (u32 i = 0; i < bytes; ++i) {
            c[0] = (text[i] == '\n' || (text[i] >= 0x20 && text[i] < 0x7F)) ? text[i] : '?';
            kos64_puts(c);
        }
    }
    u64 UptimeUs() override { return g_ticks * 10000; }
    i64 Spawn(u64 program, u64 arg) override;
    px::WaitResult Wait(u32 pid, u64 record, px::Reaped& out) override {
        g_procs[slot].wait_record = record;
        return g_table->Wait(slot, pid, out);
    }
    void Sleep(u64 ticks) override { g_table->Sleep(slot, g_ticks + ticks); }
    void Exit(u32) override {}         // the caller ends the process (EndCurrent)
};

// A new process from program `program` of the image, child of `parent`:
// its pid, or E_ARGUMENT / E_CAPACITY / E_MEMORY.
i64 Create(u32 parent, u64 program, u64 arg) {
    const bool builtin = program < g_image->programs;
    const u8* file = nullptr;
    u64 file_size = 0;
    u64 entry = g_image->entry;
    if (!builtin) {
        switch (program) {
        case KOS64_PROG_ELF_HELLO:
            file = kos64_elf_hello;
            file_size = u64(kos64_elf_hello_end-kos64_elf_hello);
            break;
        case KOS64_PROG_ELF_FAULT:
            file = kos64_elf_fault;
            file_size = u64(kos64_elf_fault_end-kos64_elf_fault);
            break;
        default: return KOS64_SC_E_ARGUMENT;
        }
        // Reject malformed/foreign ELF before consuming a process slot.
        // The loader receives immutable kernel-owned file bytes; no file
        // system or arbitrary user-supplied executable input yet.
        kos::elf64::Plan plan{};
        if (kos::elf64::Parse(file,file_size,kImageLimit,plan) != kos::elf64::Result::Ok)
            return KOS64_SC_E_ARGUMENT;
    }
    const int slot = g_table->Create(parent);
    if (slot < 0) return KOS64_SC_E_CAPACITY;
    Proc& p = g_procs[slot];
    p.space = new (p.space_mem) vm::Space(kos64_frames(), kos64_phys(), kos64_features());
    bool ok = p.space->Create() == vm::Error::Ok;
    if (ok) {
        ok = p.space->ShareKernelHalf(kos64_kernel_space()) == vm::Error::Ok;
        if (ok) {
            if (builtin) ok = MapImage(*p.space);
            else ok = kos::elf64::Install(file,file_size,kImageLimit,*p.space,kos64_phys(),entry)
                        == kos::elf64::Result::Ok && MapUserStack(*p.space);
        }
    }
    if (!ok) {
        p.space->Destroy();
        p.space = nullptr;
        g_table->Discard(slot);
        return KOS64_SC_E_MEMORY;
    }
    x::Frame* f = reinterpret_cast<x::Frame*>(p.kstack - sizeof(x::Frame));
    u64* w = reinterpret_cast<u64*>(f);
    for (u32 i = 0; i < sizeof(x::Frame) / 8; ++i) w[i] = 0;
    f->rip = entry;
    f->cs = px::kUserCs;
    f->rflags = px::kInitialFlags;
    f->rsp = KOS64_STACK_TOP;
    f->ss = px::kUserSs;
    f->rdi = program;
    f->rsi = arg;
    p.frame = f;
    p.program = program;
    for (int i = 0; i < 512; ++i) p.fx[i] = g_fx_reset[i];
    ++g_created;
    return i64(g_table->Pid(slot));
}

i64 Calls::Spawn(u64 program, u64 arg) { return Create(g_table->Pid(slot), program, arg); }

}  // namespace

// ---- hooks for kos64_interrupt (interrupts64.cpp)

extern "C" x::Frame* kos64_proc_syscall(x::Frame* f) {
    if (!g_active || g_current < 0) {
        f->rax = u64(i64(KOS64_SC_E_OPERATION));
        return f;
    }
    ++g_syscalls;
    if (x::Frame* next = RejectInvalidUserFrame(f)) return next;
    Calls env;
    env.slot = g_current;
    env.frame = f;
    const px::Outcome o = px::Dispatch(env, px::Call{f->rax, f->rdi, f->rsi, f->rdx});
    switch (o.next) {
    case px::Next::Return:
        f->rax = u64(o.value);
        return f;
    case px::Next::Yield:
        f->rax = u64(o.value);
        return Switch(f);
    case px::Next::Blocked:
        f->rax = u64(o.value);          // SLEEP: 0; WAIT: written when a child ends
        return Resume(g_table->PickNext(g_current));
    case px::Next::Exit: {
        px::End end;
        end.how = KOS64_END_EXITED;
        end.code = u32(f->rdi);
        return EndCurrent(end);
    }
    }
    return f;
}

// One PIT tick (after its EOI): sleepers due wake; the running process is
// preempted when another one is ready, the idle loop left when any is.
extern "C" x::Frame* kos64_proc_tick(x::Frame* f) {
    ++g_ticks;
    if (!g_active) return f;
    if (!f->FromUser() && g_current >= 0) Stop("a tick in Ring 0 while a process runs", f);
    if (x::Frame* next = RejectInvalidUserFrame(f)) return next;
    int woken[px::kMaxProcesses];
    g_table->Wake(g_ticks, woken, px::kMaxProcesses);
    const int next = g_table->PickNext(g_current);
    if (next < 0) return f;
    if (g_current >= 0) ++g_preemptions;
    return Switch(f);
}

// Other IRQs and unexpected vectors may also return directly to Ring 3.
// The dispatcher calls this only after acknowledging hardware interrupts.
extern "C" x::Frame* kos64_proc_guard_return(x::Frame* f) {
    if (x::Frame* next = RejectInvalidUserFrame(f)) return next;
    return f;
}

// A Ring 3 fault while a process runs ends that process; null when no
// process is running (the caller decides).
extern "C" x::Frame* kos64_proc_fault(x::Frame* f, u64 fault_cr2) {
    if (!g_active || g_current < 0) return nullptr;
    ++g_faults;
    char line[200];
    x::Text t(line, sizeof line);
    x::DescribeFault(t, *f, fault_cr2);
    puts("KOS64: process ");
    dec(g_table->Pid(g_current));
    puts(": user fault: ");
    puts(line);
    puts(": ended, the kernel goes on\n");
    px::End end;
    end.how = KOS64_END_FAULTED;
    end.code = u32(f->vector);
    end.error = u32(f->error);
    end.address = f->vector == 14 ? fault_cr2 : 0;
    return EndCurrent(end);
}

extern "C" u64 kos64_proc_current_pid(void) { return g_active && g_current >= 0 ? g_table->Pid(g_current) : 0; }

// ---- the run: init (pid 1) and everything it starts, to the last process

namespace {
bool HasWord(const char* s, const char* w) {
    u32 n = 0;
    while (w[n]) ++n;
    for (const char* p = s; *p; ++p) {
        if (p != s && p[-1] != ' ') continue;
        u32 i = 0;
        while (i < n && p[i] == w[i]) ++i;
        if (i == n && (p[n] == 0 || p[n] == ' ')) return true;
    }
    return false;
}
}  // namespace

extern "C" int kos64_processes_run(const char* cmdline) {
    g_selftest_ring0_frame = HasWord(cmdline, "kos64.selftest=ring0-frame");
    g_image = reinterpret_cast<const kos64_image_header_t*>(kos64_user_image);
    const u64 size = u64(kos64_user_image_end - kos64_user_image);
    if (!ImageValid(g_image, size)) { puts("KOS64: error: processes: the built-in image is not valid\n"); return 0; }
    if (!FpuInit()) { puts("KOS64: error: processes: no FXSAVE/SSE\n"); return 0; }
    for (u32 i = 0; i < px::kMaxProcesses; ++i) {
        g_procs[i].kstack = kos64_stack_alloc(kKernelStackPages);
        if (!g_procs[i].kstack) { puts("KOS64: error: processes: no kernel stacks\n"); return 0; }
    }
    g_table = new (g_table_mem) px::Table();
    g_kernel_root = cr3();
    puts("KOS64: processes: ");
    dec(px::kMaxProcesses);
    puts(" slots, kernel stacks of ");
    dec(kKernelStackPages * 4);
    puts(" KiB above guard pages; syscall gate 0x83 (DPL 3); FPU/SSE saved per process (FXSAVE), CR4.OSFXSR on\n");
    puts("KOS64: processes: image at ");
    hex(KOS64_IMAGE_BASE);
    puts(": text ");
    dec((g_image->text_end - KOS64_IMAGE_BASE) >> 10);
    puts(" KiB RX, data+bss ");
    dec((PageUp(g_image->bss_end) - g_image->text_end) >> 10);
    puts(" KiB RW NX, stack ");
    dec(KOS64_STACK_PAGES * 4);
    puts(" KiB under ");
    hex(KOS64_STACK_TOP);
    puts(", ");
    dec(g_image->programs);
    puts(" programs\n");

    const u64 frames_before = kos64_frames_in_use();
    const i64 init = Create(0, KOS64_PROG_INIT, 0);
    if (init != 1) { puts("KOS64: error: processes: init not created\n"); return 0; }
    if (g_selftest_ring0_frame) {
        puts("KOS64: self-test: init's first frame changed to Ring 0\n");
        g_procs[0].frame->cs = 0x08;
        g_procs[0].frame->ss = 0x10;
    }
    g_active = 1;
    while (g_table->Live()) __asm__ volatile("sti; hlt" ::: "memory");   // the idle loop
    g_active = 0;

    const u64 frames_after = kos64_frames_in_use();
    puts("KOS64: processes: init ended: ");
    puts(g_init_end.how == KOS64_END_EXITED ? "exit code " : "fault, vector ");
    dec(g_init_end.code);
    puts("\nKOS64: processes: ");
    dec(g_created);
    puts(" created, ");
    dec(g_faults);
    puts(" ended by faults, ");
    dec(g_syscalls);
    puts(" system calls, ");
    dec(g_switches);
    puts(" context switches (");
    dec(g_preemptions);
    puts(" preemptions); all reaped; frames in use ");
    dec(frames_after);
    puts(frames_after == frames_before ? ", as before: no leaks\n" : ", not as before: leaked\n");
    const bool ok = g_init_done && g_init_end.how == KOS64_END_EXITED && g_init_end.code == 0 &&
                    frames_after == frames_before && g_preemptions > 0;
    if (!ok) puts("KOS64: error: processes: the run did not end cleanly\n");
    return ok;
}
