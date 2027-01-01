// Host tests of the x86-64 process decisions (#385): the process table
// (create, exit, wait in both orders, orphans, sleep, round robin, pids),
// the Ring 3 frame rule, bounded user copies on real vm64 page tables, and
// the syscall ABI with bad arguments of every kind.
// Only the i386 header's numbers: its typedefs clash with the host's <cstdint>
#define __ASSEMBLER__
#include <kos/user_syscall.h>
#undef __ASSEMBLER__
#include <process/x64_process.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace p = kos::x64proc;
namespace v = kos::vm64;
namespace ua = kos::uaccess64;
using U64 = kos::common::uint64_t;
using I64 = kos::common::int64_t;
using p::State;
using p::WaitResult;

// One ABI: the x86-64 numbers are the i386 ones
static_assert(KOS64_SC_VECTOR == KOS_SC_VECTOR && KOS64_SC_ABI_VERSION == KOS_SC_ABI_VERSION, "vector, version");
static_assert(KOS64_SC_DISCOVER == KOS_SC_DISCOVER && KOS64_SC_GET_ABI_INFO == KOS_SC_GET_ABI_INFO, "ops");
static_assert(KOS64_SC_YIELD == KOS_SC_YIELD && KOS64_SC_CONSOLE_WRITE == KOS_SC_CONSOLE_WRITE, "ops");
static_assert(KOS64_SC_EXIT == KOS_SC_EXIT && KOS64_SC_SLEEP_TICKS == KOS_SC_SLEEP_TICKS, "ops");
static_assert(KOS64_SC_UPTIME == KOS_SC_UPTIME && KOS64_SC_SPAWN == KOS_SC_SPAWN && KOS64_SC_WAIT == KOS_SC_WAIT, "ops");
static_assert(KOS64_SC_CPU_INFO == KOS_SC_CPU_INFO, "CPU_INFO (#387): one number in both ABIs");
// #389: the session's operations, records and errors are the i386 ones
static_assert(KOS64_SC_PROCESS_INFO == KOS_SC_PROCESS_INFO && KOS64_SC_CONSOLE_READ == KOS_SC_CONSOLE_READ &&
              KOS64_SC_FILE_OPEN == KOS_SC_FILE_OPEN && KOS64_SC_FILE_READ == KOS_SC_FILE_READ &&
              KOS64_SC_FILE_WRITE == KOS_SC_FILE_WRITE && KOS64_SC_FILE_CLOSE == KOS_SC_FILE_CLOSE &&
              KOS64_SC_FILE_LIST == KOS_SC_FILE_LIST && KOS64_SC_FILE_MKDIR == KOS_SC_FILE_MKDIR &&
              KOS64_SC_FILE_RENAME == KOS_SC_FILE_RENAME && KOS64_SC_FILE_REMOVE == KOS_SC_FILE_REMOVE &&
              KOS64_SC_GFX_OPEN == KOS_SC_GFX_OPEN && KOS64_SC_GFX_PRESENT == KOS_SC_GFX_PRESENT &&
              KOS64_SC_GFX_EVENT == KOS_SC_GFX_EVENT && KOS64_SC_GFX_CLOSE == KOS_SC_GFX_CLOSE &&
              KOS64_SC_CHDIR == KOS_SC_CHDIR && KOS64_SC_EXEC == KOS_SC_EXEC && KOS64_SC_STDIN == KOS_SC_STDIN,
              "#389 operations: one number in both ABIs");
static_assert(KOS64_SC_E_NOT_FOUND == KOS_SC_E_NOT_FOUND && KOS64_SC_E_IO == KOS_SC_E_IO &&
              KOS64_SC_E_AGAIN == KOS_SC_E_AGAIN && KOS64_SC_E_ACCESS == KOS_SC_E_ACCESS &&
              KOS64_SC_E_EXISTS == KOS_SC_E_EXISTS && KOS64_SC_E_UNAVAILABLE == KOS_SC_E_UNAVAILABLE &&
              KOS64_SC_E_IS_DIR == KOS_SC_E_IS_DIR && KOS64_SC_E_TOO_LONG == KOS_SC_E_TOO_LONG,
              "#389 errors: one value in both ABIs");
static_assert(KOS64_SC_STDOUT == KOS_SC_STDOUT && KOS64_SC_MAX_WRITE == KOS_SC_MAX_WRITE, "console");
static_assert(KOS64_SC_ABI_INFO_SIZE == KOS_SC_ABI_INFO_SIZE && KOS64_SC_MAX_COPY == 4096, "abi info");
static_assert(KOS64_SC_E_HANDLE == KOS_SC_E_HANDLE && KOS64_SC_E_MEMORY == KOS_SC_E_MEMORY, "errors");
static_assert(KOS64_SC_E_ADDRESS == KOS_SC_E_ADDRESS && KOS64_SC_E_ARGUMENT == KOS_SC_E_ARGUMENT, "errors");
static_assert(KOS64_SC_E_CAPACITY == KOS_SC_E_CAPACITY && KOS64_SC_E_OPERATION == KOS_SC_E_OPERATION, "errors");
static_assert(KOS64_SC_E_VERSION == KOS_SC_E_VERSION && KOS64_SC_E_FORMAT == KOS_SC_E_FORMAT, "errors");

static p::End exited(unsigned code) { p::End e; e.how = KOS64_END_EXITED; e.code = code; return e; }

static void table_basics() {
    p::Table t;
    const int a = t.Create(0);
    const int b = t.Create(t.Pid(a));
    assert(a >= 0 && b >= 0 && a != b && t.Pid(a) == 1 && t.Pid(b) == 2);
    assert(t.StateOf(a) == State::Ready && t[b].parent == 1 && t.Live() == 2);
    assert(t.Find(1) == a && t.Find(2) == b && t.Find(3) == -1 && t.Find(0) == -1);

    // exit before wait: zombie, then reaped by the wait
    p::Reaped r = t.Exit(b, exited(7));
    assert(r.waiter == -1 && t.StateOf(b) == State::Zombie);
    p::Reaped got;
    assert(t.Wait(a, 0, got) == WaitResult::Reaped && got.pid == 2 && got.end.code == 7 && got.waiter == a);
    assert(t.StateOf(b) == State::Free && t.Live() == 1);
    assert(t.Wait(a, 0, got) == WaitResult::NoChild);

    // wait before exit: blocks, the exit hands over the result
    const int c = t.Create(t.Pid(a));
    assert(t.Wait(a, t.Pid(c), got) == WaitResult::Blocked && t.StateOf(a) == State::Waiting);
    r = t.Exit(c, exited(9));
    assert(r.waiter == a && r.pid == 3 && r.end.code == 9 && t.StateOf(a) == State::Ready);
    assert(t.StateOf(c) == State::Free);

    // waiting for a specific child is not woken by another one
    const int d = t.Create(t.Pid(a)), e = t.Create(t.Pid(a));
    assert(t.Wait(a, t.Pid(e), got) == WaitResult::Blocked);
    r = t.Exit(d, exited(1));
    assert(r.waiter == -1 && t.StateOf(d) == State::Zombie && t.StateOf(a) == State::Waiting);
    r = t.Exit(e, exited(2));
    assert(r.waiter == a && r.end.code == 2);
    assert(t.Wait(a, 0, got) == WaitResult::Reaped && got.end.code == 1);

    // not my child; myself
    const int other = t.Create(0);
    assert(t.Wait(a, t.Pid(other), got) == WaitResult::NoChild);
    assert(t.Wait(a, t.Pid(a), got) == WaitResult::NoChild);
    printf("table: exit before and after wait, specific child, not a child: PASS\n");
}

static void orphans_and_capacity() {
    p::Table t;
    const int parent = t.Create(0);
    const int z = t.Create(t.Pid(parent)), live = t.Create(t.Pid(parent));
    t.Exit(z, exited(0));
    assert(t.StateOf(z) == State::Zombie);
    unsigned freed = 0;
    int slots[p::kMaxProcesses];
    p::Reaped r = t.Exit(parent, exited(0), &freed, slots);
    assert(freed == 1 && slots[0] == z && t.StateOf(z) == State::Free);
    assert(r.waiter == -1 && t.StateOf(parent) == State::Free);   // no parent: freed at once
    assert(t[live].parent == 0);
    r = t.Exit(live, exited(3));                                  // an orphan: reaped by the kernel
    assert(t.StateOf(live) == State::Free && t.Live() == 0);

    for (unsigned i = 0; i < p::kMaxProcesses; ++i) assert(t.Create(0) >= 0);
    assert(t.Create(0) == -1 && t.Live() == p::kMaxProcesses);
    t.Discard(3);
    assert(t.Live() == p::kMaxProcesses - 1 && t.Create(0) == 3);
    printf("table: orphans reaped, zombies of a dead parent freed, %u slots then full: PASS\n", p::kMaxProcesses);
}

static void pids_never_reused_while_present() {
    p::Table t;
    const int keep = t.Create(0);            // pid 1 stays
    std::vector<unsigned> seen;
    for (int i = 0; i < 100; ++i) {
        const int s = t.Create(0);
        seen.push_back(t.Pid(s));
        t.Exit(s, exited(0));
    }
    for (size_t i = 1; i < seen.size(); ++i) assert(seen[i] == seen[i - 1] + 1);   // increasing
    assert(t.Pid(keep) == 1);
    printf("table: pids increase and are not handed out twice: PASS\n");
}

static void sleep_and_round_robin() {
    p::Table t;
    const int a = t.Create(0), b = t.Create(0), c = t.Create(0);
    t.SetRunning(a);
    assert(t.PickNext(a) == b);
    t.SetReady(a);
    assert(t.PickNext(c) == a && t.PickNext(-1) == a);
    t.Sleep(b, 100);
    assert(t.PickNext(a) == c);
    int woken[4];
    assert(t.Wake(99, woken, 4) == 0 && t.StateOf(b) == State::Sleeping);
    assert(t.Wake(100, woken, 4) == 1 && woken[0] == b && t.StateOf(b) == State::Ready);
    // fairness: always picking after the last one visits everybody in turn
    int cur = -1;
    std::string order;
    for (int i = 0; i < 6; ++i) { cur = t.PickNext(cur); order += char('a' + cur); }
    assert(order == "abcabc");
    t.Sleep(a, 5); t.Sleep(b, 5); t.Sleep(c, 5);
    assert(t.PickNext(-1) == -1);
    printf("table: sleepers wake on time, round robin in turn, none ready: PASS\n");
}

static void random_table() {
    std::mt19937 rng(385);
    for (int round = 0; round < 200; ++round) {
        p::Table t;
        std::vector<int> live;
        for (int step = 0; step < 200; ++step) {
            const int op = rng() % 4;
            if (op == 0 || live.empty()) {
                // only a running process spawns: never a zombie or a waiter
                const int by = live.empty() ? -1 : live[rng() % live.size()];
                if (by >= 0 && t.StateOf(by) != State::Ready) continue;
                const int s = t.Create(by >= 0 ? t.Pid(by) : 0);
                if (s >= 0) live.push_back(s);
            } else if (op == 1) {
                const int s = live[rng() % live.size()];
                if (t.StateOf(s) == State::Zombie || t.StateOf(s) == State::Waiting) continue;
                t.Exit(s, exited(rng() % 256));
            } else if (op == 2) {
                const int s = live[rng() % live.size()];
                if (t.StateOf(s) != State::Ready) continue;
                p::Reaped got;
                t.Wait(s, 0, got);
            } else {
                int w[p::kMaxProcesses];
                t.Wake(step, w, p::kMaxProcesses);
            }
            live.clear();
            for (unsigned i = 0; i < p::kMaxProcesses; ++i)
                if (t.StateOf(int(i)) != State::Free) live.push_back(int(i));
            // invariants: unique pids; a zombie has a live parent; a waiter
            // has a child it can wait for
            for (int x : live) {
                for (int y : live) assert(x == y || t.Pid(x) != t.Pid(y));
                if (t.StateOf(x) == State::Zombie) assert(t[x].parent && t.Find(t[x].parent) >= 0);
                if (t.StateOf(x) == State::Waiting) {
                    bool child = false;
                    for (int y : live)
                        child |= t[y].parent == t.Pid(x) && (!t[x].wait_for || t[x].wait_for == t.Pid(y));
                    assert(child);
                }
            }
        }
    }
    printf("table: 200 random runs keep unique pids, zombies with parents, waiters with children: PASS\n");
}

static void frame_rule() {
    assert(p::SafeUserFrame(0x400000, 0x23, 0x202, 0x7FFFF0, 0x1B));
    assert(!p::SafeUserFrame(0x400000, 0x08, 0x202, 0x7FFFF0, 0x10));          // Ring 0
    assert(!p::SafeUserFrame(0x400000, 0x23, 0x002, 0x7FFFF0, 0x1B));          // IF off
    assert(!p::SafeUserFrame(0x400000, 0x23, 0x3202, 0x7FFFF0, 0x1B));         // IOPL 3
    assert(!p::SafeUserFrame(0x400000, 0x23, 0x4202, 0x7FFFF0, 0x1B));         // NT
    assert(!p::SafeUserFrame(0xFFFFFFFF80000000ull, 0x23, 0x202, 0x7FFFF0, 0x1B));   // kernel RIP
    assert(!p::SafeUserFrame(0x400000, 0x23, 0x202, 0xFFFF800000000000ull, 0x1B));   // kernel RSP
    assert(!p::SafeUserFrame(0x400000, 0x23, 0x202, 0x7FFFF0, 0x10));          // kernel SS
    assert(p::UserFlags(0xFFFFFFFFFFFFFFFFull) == (p::kUserFlags | 0x202));
    assert(!(p::UserFlags(~0ull) & (p::kFlagIopl | p::kFlagNt | p::kFlagVm | p::kFlagRf)));
    assert(p::SafeUserFrame(0x400000, 0x23, p::UserFlags(~0ull), 0x7FFFF0, 0x1B));
    assert(p::SafeUserControl(0x23, 0x202, 0x1B));
    assert(!p::SafeUserControl(0x08, 0x202, 0x10));
    assert(!p::SafeUserControl(0x23, 0x3202, 0x1B));
    assert(p::UserReturnAddressFault(0x400000, 0x7FFFF0) == 0);
    assert(p::UserReturnAddressFault(v::kLowEnd, 0x7FFFF0) == 13);
    assert(p::UserReturnAddressFault(0x400000, v::kLowEnd) == 12);
    assert(p::UserReturnAddressFault(0x400000, 0xFFFF800000000000ull) == 12);
    assert(p::UserReturnAddressFault(0x400000, 0x0000800000000000ull) == 12);
    printf("frame: only Ring 3 frames with IF on and IOPL 0 resume a process; user addresses fault separately: PASS\n");
}

// ---- user copies on real page tables

struct Arena : v::Frames, v::Phys {
    static constexpr U64 kBase = 0x200000;
    std::vector<U64> mem;
    std::vector<U64> free_list;
    U64 next = kBase;
    explicit Arena(size_t frames) : mem(frames * 512) {}
    U64 Alloc() override {
        U64 pa;
        if (!free_list.empty()) { pa = free_list.back(); free_list.pop_back(); }
        else { pa = next; next += 4096; assert((pa - kBase) / 8 < mem.size()); }
        return pa;
    }
    void Free(U64 pa) override { free_list.push_back(pa); }
    U64* Table(U64 pa) override { return &mem[(pa - kBase) / 8]; }
};

struct UserSpace {
    Arena arena{512};
    v::Space kernel{arena, arena, feat()}, user{arena, arena, feat()};
    static v::Features feat() { v::Features f; f.nx = true; return f; }
    UserSpace() {
        assert(kernel.Create() == v::Error::Ok && user.Create() == v::Error::Ok);
        assert(kernel.MapFresh(v::kKernelBase, 4096, v::kRead | v::kWrite) == v::Error::Ok);
        user.ShareKernelHalf(kernel);
        assert(user.MapFresh(0x400000, 4096, v::kRead | v::kExec | v::kUser) == v::Error::Ok);    // code, RX
        assert(user.MapFresh(0x600000, 2 * 4096, v::kRead | v::kWrite | v::kUser) == v::Error::Ok);   // data, RW
        // 0x602000 unmapped
    }
};

static void copies() {
    UserSpace u;
    char text[] = "hello, across a page";
    // a write straddling two data pages, read back
    const U64 at = 0x601000 - 7;
    assert(ua::CopyToUser(u.arena, u.user, at, text, sizeof text) == ua::Result::Ok);
    char back[64];
    memset(back, 'x', sizeof back);
    assert(ua::CopyFromUser(u.arena, u.user, back, sizeof back, at, sizeof text) == ua::Result::Ok);
    assert(!memcmp(back, text, sizeof text) && back[sizeof text] == 'x');
    // code pages are readable, not writable
    assert(ua::CopyFromUser(u.arena, u.user, back, sizeof back, 0x400000, 16) == ua::Result::Ok);
    assert(ua::CopyToUser(u.arena, u.user, 0x400000, text, 4) == ua::Result::ReadOnly);
    // past the last mapped page: refused, the destination unchanged
    memset(back, 'y', sizeof back);
    assert(ua::CopyFromUser(u.arena, u.user, back, sizeof back, 0x602000 - 4, 8) == ua::Result::Unmapped);
    assert(back[0] == 'y' && back[7] == 'y');
    assert(ua::CopyToUser(u.arena, u.user, 0x602000 - 4, text, 8) == ua::Result::Unmapped);
    char probe[8];                                  // the partial write did not happen
    char zero[8] = {};
    assert(ua::CopyFromUser(u.arena, u.user, probe, 8, 0x602000 - 8, 8) == ua::Result::Ok && !memcmp(probe, zero, 8));
    // kernel half (mapped, supervisor), page 0, non-canonical, wrapping
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, v::kKernelBase, 8) == ua::Result::OutOfRange);
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, 0, 8) == ua::Result::OutOfRange);
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, 0x0000800000000000ull, 8) == ua::Result::OutOfRange);
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, ~U64(0) - 3, 8) == ua::Result::OutOfRange);
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, v::kUserEnd - 4, 8) == ua::Result::OutOfRange);
    // sizes: the copy limit, the kernel buffer, zero bytes
    static char big[8192];
    assert(ua::CopyFromUser(u.arena, u.user, big, sizeof big, 0x600000, 4097) == ua::Result::TooLarge);
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, 0x600000, 9) == ua::Result::Small);
    assert(ua::CopyFromUser(u.arena, u.user, back, 8, 0, 0) == ua::Result::Ok);
    // a supervisor page in the user half is never the process's: a kernel
    // mapping cannot be placed there (vm64 refuses), so the walk of a
    // missing table level is what is left to check
    assert(ua::CheckPages(u.user, 0x10000000, 8, false) == ua::Result::Unmapped);
    printf("copies: across pages, read-only code, unmapped, kernel half, wrap, limits; no partial copy: PASS\n");
}

// ---- the syscall ABI

struct FakeEnv : p::Env {
    UserSpace u;
    std::string console;
    std::vector<std::pair<U64, U64>> spawned;
    I64 spawn_result = 42;
    WaitResult wait_result = WaitResult::NoChild;
    p::Reaped reaped;
    U64 slept = 0;
    int exited = -1;
    ua::Result CopyIn(void* dst, U64 cap, U64 user, U64 bytes) override { return ua::CopyFromUser(u.arena, u.user, dst, cap, user, bytes); }
    ua::Result CopyOut(U64 user, const void* src, U64 bytes) override { return ua::CopyToUser(u.arena, u.user, user, src, bytes); }
    ua::Result CheckOut(U64 user, U64 bytes) override { return ua::CheckPages(u.user, user, bytes, true); }
    void Console(const char* text, unsigned bytes) override { console.append(text, bytes); }
    U64 UptimeUs() override { return 1234567; }
    I64 CpuInfo() override { return (4 << 16) | 2; }
    I64 Spawn(U64 program, U64 arg) override { spawned.push_back({program, arg}); return spawn_result; }
    WaitResult Wait(unsigned, U64, p::Reaped& out) override { out = reaped; return wait_result; }
    void Sleep(U64 ticks) override { slept = ticks; }
    void Exit(unsigned code) override { exited = int(code); }
};

static I64 call(FakeEnv& e, U64 op, U64 a = 0, U64 b = 0, U64 c = 0, U64 version = 1, p::Next* next = nullptr) {
    const p::Outcome o = p::Dispatch(e, p::Call{KOS64_SC_ENCODE(version, op), a, b, c});
    if (next) *next = o.next;
    return o.value;
}

static void abi() {
    FakeEnv e;
    p::Next next;
    // discover, versions, selector bits
    assert(call(e, 0, 0, 0, 0, 0) == 1 && call(e, 0, 1, 0, 0, 0) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_YIELD, 0, 0, 0, 2) == KOS64_SC_E_VERSION);
    assert(call(e, KOS64_SC_YIELD, 0, 0, 0, 0) == KOS64_SC_E_VERSION);
    assert(p::Dispatch(e, p::Call{(1ull << 32) | KOS64_SC_ENCODE(1, KOS64_SC_YIELD), 0, 0, 0}).value == KOS64_SC_E_ARGUMENT);
    assert(call(e, 999) == KOS64_SC_E_OPERATION && call(e, KOS_SC_FILE_OPEN) == KOS64_SC_E_OPERATION);

    // ABI info: size exact, writable user memory only
    assert(call(e, KOS64_SC_GET_ABI_INFO, 0x600100, 16) == KOS64_SC_OK);
    kos64_abi_info_t info;
    assert(ua::CopyFromUser(e.u.arena, e.u.user, &info, sizeof info, 0x600100, sizeof info) == ua::Result::Ok);
    assert(info.size == 16 && info.version == 1 && info.max_copy == 4096 && info.pointer_bits == 64);
    assert(call(e, KOS64_SC_GET_ABI_INFO, 0x600100, 15) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_GET_ABI_INFO, 0x600100, 16, 1) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_GET_ABI_INFO, 0x400000, 16) == KOS64_SC_E_ADDRESS);      // code: read-only
    assert(call(e, KOS64_SC_GET_ABI_INFO, v::kKernelBase, 16) == KOS64_SC_E_ADDRESS);

    // yield
    assert(call(e, KOS64_SC_YIELD, 0, 0, 0, 1, &next) == 0 && next == p::Next::Yield);
    assert(call(e, KOS64_SC_YIELD, 1, 0, 0, 1, &next) == KOS64_SC_E_ARGUMENT && next == p::Next::Return);

    // console
    assert(ua::CopyToUser(e.u.arena, e.u.user, 0x600200, "hi there", 8) == ua::Result::Ok);
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 1, 0x600200, 8) == 8 && e.console == "hi there");
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 2, 0x600200, 8) == KOS64_SC_E_HANDLE);
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 1, 0x600200, 129) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 1, v::kKernelBase, 8) == KOS64_SC_E_ADDRESS);
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 1, 0x602000 - 4, 8) == KOS64_SC_E_ADDRESS);
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 1, 0x0000800000000000ull, 8) == KOS64_SC_E_ADDRESS);
    assert(call(e, KOS64_SC_CONSOLE_WRITE, 1, 0, 0) == 0);
    assert(e.console == "hi there");

    // exit
    assert(call(e, KOS64_SC_EXIT, 256) == KOS64_SC_E_ARGUMENT && e.exited == -1);
    assert(call(e, KOS64_SC_EXIT, 3, 1) == KOS64_SC_E_ARGUMENT && e.exited == -1);
    call(e, KOS64_SC_EXIT, 255, 0, 0, 1, &next);
    assert(next == p::Next::Exit && e.exited == 255);

    // sleep
    assert(call(e, KOS64_SC_SLEEP_TICKS, 0) == KOS64_SC_E_ARGUMENT && call(e, KOS64_SC_SLEEP_TICKS, 101) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_SLEEP_TICKS, 5, 0, 0, 1, &next) == 0 && next == p::Next::Blocked && e.slept == 5);

    // uptime
    assert(call(e, KOS64_SC_UPTIME) == 1234);
    assert(call(e, KOS64_SC_UPTIME, 0x600300, 8) == KOS64_SC_OK);
    U64 us = 0;
    assert(ua::CopyFromUser(e.u.arena, e.u.user, &us, 8, 0x600300, 8) == ua::Result::Ok && us == 1234567);
    assert(call(e, KOS64_SC_UPTIME, 0x600300, 4) == KOS64_SC_E_ARGUMENT && call(e, KOS64_SC_UPTIME, 0, 8) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_UPTIME, 0x400000, 8) == KOS64_SC_E_ADDRESS);
    // CPU_INFO (#387): no arguments, the kernel's answer as it is
    assert(call(e, KOS64_SC_CPU_INFO) == ((4 << 16) | 2));
    assert(call(e, KOS64_SC_CPU_INFO, 1) == KOS64_SC_E_ARGUMENT && call(e, KOS64_SC_CPU_INFO, 0, 1) == KOS64_SC_E_ARGUMENT &&
           call(e, KOS64_SC_CPU_INFO, 0, 0, 1) == KOS64_SC_E_ARGUMENT);

    // spawn: arguments passed on, the kernel's answer returned
    assert(call(e, KOS64_SC_SPAWN, 3, 77) == 42 && e.spawned.back() == std::make_pair(U64(3), U64(77)));
    assert(call(e, KOS64_SC_SPAWN, 3, 77, 1) == KOS64_SC_E_ARGUMENT && e.spawned.size() == 1);
    e.spawn_result = KOS64_SC_E_CAPACITY;
    assert(call(e, KOS64_SC_SPAWN, 3, 0) == KOS64_SC_E_CAPACITY);

    // wait: record checked first; reaped, no child, blocked
    e.wait_result = WaitResult::Reaped;
    e.reaped.pid = 5; e.reaped.end.how = KOS64_END_FAULTED; e.reaped.end.code = 14; e.reaped.end.error = 6;
    e.reaped.end.address = 0xdead000;
    assert(call(e, KOS64_SC_WAIT, 0, 0x600400, 24) == 5);
    kos64_wait_t w;
    assert(ua::CopyFromUser(e.u.arena, e.u.user, &w, sizeof w, 0x600400, sizeof w) == ua::Result::Ok);
    assert(w.pid == 5 && w.how == KOS64_END_FAULTED && w.code == 14 && w.error == 6 && w.address == 0xdead000);
    assert(call(e, KOS64_SC_WAIT, 0, 0x600400, 16) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_WAIT, 1ull << 31, 0x600400, 24) == KOS64_SC_E_ARGUMENT);
    assert(call(e, KOS64_SC_WAIT, 0, 0x400000, 24) == KOS64_SC_E_ADDRESS);
    assert(call(e, KOS64_SC_WAIT, 0, 0x602000 - 8, 24) == KOS64_SC_E_ADDRESS);
    e.wait_result = WaitResult::NoChild;
    assert(call(e, KOS64_SC_WAIT, 9, 0x600400, 24) == KOS64_SC_E_HANDLE);
    e.wait_result = WaitResult::Blocked;
    call(e, KOS64_SC_WAIT, 0, 0x600400, 24, 1, &next);
    assert(next == p::Next::Blocked);
    printf("abi: discover, versions, selector bits, every op with good and bad arguments: PASS\n");
}

int main() {
    table_basics();
    orphans_and_capacity();
    pids_never_reused_while_present();
    sleep_and_round_robin();
    random_table();
    frame_rule();
    copies();
    abi();
    printf("x86-64 processes: all tests passed\n");
    return 0;
}
