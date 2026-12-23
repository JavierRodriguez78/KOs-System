#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <console/tty.hpp>
#include <graphics/terminal.hpp>
#include <lib/user_elf.hpp>
#include <memory/heap.hpp>
#include <memory/paging.hpp>
#include <memory/pmm.hpp>
#include <process/scheduler.hpp>
#include <services/user_service.hpp>

extern "C" const uint8_t kos_hello_user_begin[], kos_hello_user_end[];
extern "C" const uint8_t kos_ps_user_begin[], kos_ps_user_end[];
extern "C" const uint8_t kos_threads_user_begin[], kos_threads_user_end[];
extern "C" int32_t kos_kernel_proc_list(kos_proc_t*, int32_t);
extern "C" int32_t kos_kernel_proc_control(uint32_t, int32_t, int32_t);

namespace {
    using namespace kos::process;
    using kos::gfx::Terminal;
    struct ParentProbe {
        int32_t terminal;
        uint32_t uid;
        const char* cwd;
        const char* argument;
        volatile bool done;
        bool input = false;
    };

    constexpr uint32_t orphan_ip = kos::memory::AddressSpace::kProgramBase;
    constexpr uint32_t orphan_stack = orphan_ip + 2 * PAGE_SIZE;
    constexpr uint8_t orphan_loop[] = {0xEB, 0xFE};
    volatile uint32_t orphan_child_id;

    void RunOrphanProbeParent() {
        using kos::memory::AddressSpace;
        const auto dir = AddressSpace::CreateUser();
        KASSERT(dir && AddressSpace::MapUserPages(dir, orphan_ip, 1, false));
        KASSERT(AddressSpace::MapUserPages(dir, orphan_stack, 1, true));
        KASSERT(AddressSpace::InitializeUserPage(dir, orphan_ip, orphan_loop, sizeof(orphan_loop)));
        orphan_child_id = g_scheduler->CreateUserTask(
            dir, orphan_ip, orphan_stack + PAGE_SIZE, "orphan-probe-child", false,
            kos::arch::x86::smp::OnlineCount() - 1);
        KASSERT(orphan_child_id);
        // Return normally, leaving an active child and no wait.
    }

    void RunUserTestParent() {
        auto& scheduler = *g_scheduler;
        auto& job = *static_cast<ParentProbe*>(scheduler.GetCurrentTask()->user_arg);
        Terminal::BindThread(scheduler.GetCurrentTask()->task_id, job.terminal);
        UserProcessContext context{};
        context.uid = job.uid;
        context.gid = job.uid + 100;
        context.terminal = job.terminal;
        context.terminal_window = Terminal::WindowOf(job.terminal);
        for (uint32_t i = 0; (context.cwd[i] = job.cwd[i]); ++i) {}
        KASSERT(context.terminal_window);
        context.grant_stdin = job.input;
        const char* const argv[] = {"test-child", job.argument};
        kos::lib::UserElf image;
        const uint32_t size = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
        KASSERT(image.Prepare(kos_hello_user_begin, size, 2, argv) == kos::lib::UserElfResult::Ok);
        const auto id = image.Start("process-probe-child", true, kos::arch::x86::smp::OnlineCount() - 1, &context);
        KASSERT(id);
        // The child's copy must be independent of this parent's scratch.
        context.cwd[1] = 'z';
        context.uid = 99;
        ChildStatus state{};
        char out[kUserConsoleCapacity];
        KASSERT(scheduler.WaitUser(id, 120, out, sizeof(out), state) == ChildWait::Exited);
        KASSERT(state.code == (job.input ? 0u : 42u) && state.written > 0);
        for (uint32_t i = 0; i < state.written; ++i) kos::console::TTY::PutChar(out[i]);
        KASSERT(scheduler.WaitUser(id, 0, out, sizeof(out), state) == ChildWait::NotChild);
        job.done = true;
    }
}

static void RunRing3ProcessProbe() {
    namespace smp = kos::arch::x86::smp;
    using namespace kos::memory;
    const auto spaces = AddressSpace::Count();
    auto& scheduler = *g_scheduler;
    const auto t1 = Terminal::Create(0x70000001, 60, 12);
    const auto t2 = Terminal::Create(0x70000002, 60, 12);
    KASSERT(t1 >= 0 && t2 >= 0 && t1 != t2);
    ParentProbe jobs[] = {{t1, 21, "/home/uno", "primero", false},
                          {t2, 22, "/home/dos", "segundo", false}};
    for (auto& job : jobs)
        KASSERT(scheduler.CreateTask((void*)&RunUserTestParent, 16384, PRIORITY_NORMAL,
                                     "test-parent", &job, 0));
    for (unsigned attempt = 0; attempt < 120 && (!jobs[0].done || !jobs[1].done); ++attempt)
        SchedulerAPI::SleepThread(20);
    KASSERT(jobs[0].done && jobs[1].done);
    KASSERT(Terminal::TestContains(t1, "argv: primero") && !Terminal::TestContains(t1, "argv: segundo"));
    KASSERT(Terminal::TestContains(t2, "argv: segundo") && !Terminal::TestContains(t2, "argv: primero"));
    KASSERT(Terminal::TestContains(t1, "cwd: /home/uno") && !Terminal::TestContains(t1, "cwd: /home/dos"));
    KASSERT(Terminal::TestContains(t2, "cwd: /home/dos") && !Terminal::TestContains(t2, "cwd: /home/uno"));
    ParentProbe keys[] = {{t1, 21, "/home/uno", "read", false, true},
                          {t2, 22, "/home/dos", "read", false, true}};
    for (auto& job : keys)
        KASSERT(scheduler.CreateTask((void*)&RunUserTestParent, 16384, PRIORITY_NORMAL,
                                     "input-parent", &job, 0));
    bool one = false, two = false;
    for (unsigned attempt = 0; attempt < 100 && (!one || !two); ++attempt) {
        KASSERT(!scheduler.RouteUserKey(t1, Terminal::WindowOf(t2), 'x'));
        if (!one) one = scheduler.RouteUserKey(t1, Terminal::WindowOf(t1), 'a');
        if (!two) two = scheduler.RouteUserKey(t2, Terminal::WindowOf(t2), 'b');
        SchedulerAPI::SleepThread(20);
    }
    for (unsigned attempt = 0; attempt < 100 && (!keys[0].done || !keys[1].done); ++attempt)
        SchedulerAPI::SleepThread(20);
    KASSERT(one && two && keys[0].done && keys[1].done);
    KASSERT(Terminal::TestContains(t1, "key: a") && !Terminal::TestContains(t1, "key: b"));
    KASSERT(Terminal::TestContains(t2, "key: b") && !Terminal::TestContains(t2, "key: a"));
    KASSERT(!scheduler.RouteUserKey(t1, Terminal::WindowOf(t1), 'q'));
    Terminal::Destroy(t1);
    Terminal::Destroy(t2);
    UserProcessContext files{};
    files.uid = 21;
    const char* dir = "/home/examples";
    for (uint32_t i = 0; (files.cwd[i] = dir[i]); ++i) {}
    auto file_app = [&](const char* token) {
        const char* const argv[] = {"test-child", "probe-file", token};
        kos::lib::UserElf image;
        const uint32_t size = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
        KASSERT(image.Prepare(kos_hello_user_begin, size, token ? 3 : 2, argv) == kos::lib::UserElfResult::Ok);
        const auto id = image.Start("file-probe-child", false, 0, &files);
        KASSERT(id);
        ChildStatus result{};
        KASSERT(scheduler.WaitUser(id, 180, nullptr, 0, result) == ChildWait::Exited);
        return result.code;
    };
    const auto warm = file_app(nullptr);
    KASSERT(warm > KOS_SC_STDIN && warm < 64);
    const auto live = Heap::Used();
    char token[] = {char('0' + warm / 10), char('0' + warm % 10), 0};
    KASSERT(file_app(token) == 0);
    KASSERT(Heap::Used() == live && AddressSpace::Count() == spaces);
    const char* const hold_args[] = {"test-child", "probe-hold"};
    kos::lib::UserElf hold;
    const uint32_t hold_size = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
    KASSERT(hold.Prepare(kos_hello_user_begin, hold_size, 2, hold_args) == kos::lib::UserElfResult::Ok);
    const auto held = hold.Start("held-file-probe", false, 0, &files);
    KASSERT(held);
    ChildStatus held_status{};
    KASSERT(scheduler.WaitUser(held, 18, nullptr, 0, held_status) == ChildWait::TimedOut);
    KASSERT(scheduler.KillTask(held));
    KASSERT(scheduler.WaitUser(held, 180, nullptr, 0, held_status) == ChildWait::Cancelled);
    KASSERT(Heap::Used() == live && AddressSpace::Count() == spaces);
    kos::console::Logger::Log("ring3-io: handle ownership + reuse + cleanup + isolated input PASS");


    // Cancel a benign isolated loop through the Process Monitor's real
    // kernel control endpoint, then wait for the reaper-owned completion.
    constexpr uint32_t code = AddressSpace::kProgramBase, stack = code + 2 * PAGE_SIZE;
    constexpr uint8_t loop[] = {0xEB, 0xFE};
    const auto free_before = PMM::FreeFrames();
    const auto heap_before = Heap::End();
    const auto pd = AddressSpace::CreateUser();
    KASSERT(pd && AddressSpace::MapUserPages(pd, code, 1, false));
    KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
    KASSERT(AddressSpace::InitializeUserPage(pd, code, loop, sizeof(loop)));
    UserProcessContext context{};
    context.uid = 21;
    const auto id = scheduler.CreateUserTask(pd, code, stack + PAGE_SIZE, "monitor-test",
                                             false, smp::OnlineCount() - 1, &context);
    KASSERT(id);
    ChildStatus timeout{};
    KASSERT(scheduler.WaitUser(id, 1, nullptr, 0, timeout) == ChildWait::TimedOut);
    kos_proc_t rows[8]{};
    const auto n = kos_kernel_proc_list(rows, 8);
    bool visible = false;
    for (int32_t i = 0; i < n; ++i) if (rows[i].tid == id) {
        visible = rows[i].pid == (id | kIsolatedPidBit) &&
                  rows[i].parent == scheduler.GetCurrentTask()->task_id;
    }
    KASSERT(visible && scheduler.ControlUserProcess(id, true, 22, KOS_PROC_OP_KILL) == -1);
    auto* usvc = kos::services::GetUserService();
    KASSERT(usvc && usvc->Login("root", "root"));
    KASSERT(kos_kernel_proc_control(id, KOS_PROC_OP_KILL, 0) == 0);
    usvc->Logout();
    ChildStatus result{};
    KASSERT(scheduler.WaitUser(id, 150, nullptr, 0, result) == ChildWait::Cancelled);
    KASSERT(!scheduler.IsAlive(id) && AddressSpace::Count() == spaces);
    KASSERT(PMM::FreeFrames() + (Heap::End() - heap_before) / PAGE_SIZE == free_before);
    const auto cancel_pd = AddressSpace::CreateUser();
    KASSERT(cancel_pd && AddressSpace::MapUserPages(cancel_pd, code, 1, false));
    KASSERT(AddressSpace::MapUserPages(cancel_pd, stack, 1, true));
    KASSERT(AddressSpace::InitializeUserPage(cancel_pd, code, loop, sizeof(loop)));
    const auto victim = scheduler.CreateUserTask(cancel_pd, code, stack + PAGE_SIZE, "cancel-target",
                                                 false, smp::OnlineCount() - 1, &context);
    KASSERT(victim);
    const uint32_t victim_pid = victim | kIsolatedPidBit;
    char argument[9]{};
    for (uint32_t i = 0; i < 8; ++i) argument[i] = "0123456789abcdef"[(victim_pid >> (28 - i * 4)) & 15u];
    auto cancel = [&](uint32_t uid, uint32_t grant, const char* expected) {
        const char* const argv[] = {"test-child", "probe-cancel", argument, expected ? expected : "deny"};
        kos::lib::UserElf image;
        KASSERT(image.Prepare(kos_hello_user_begin, hold_size, 4, argv) == kos::lib::UserElfResult::Ok);
        UserProcessContext cancel_context{};
        cancel_context.uid = uid;
        cancel_context.cancel_pid = grant;
        const auto child = image.Start("cancel-requester", false, 0, &cancel_context);
        if (!expected) { KASSERT(!child); return; }
        KASSERT(child);
        ChildStatus status{};
        KASSERT(scheduler.WaitUser(child, 180, nullptr, 0, status) == ChildWait::Exited);
        KASSERT(status.code == 0);
    };
    auto snapshot_for = [&](uint32_t uid, const char* expected) {
        const char* const argv[] = {"test-child", "probe-monitor", argument, expected};
        kos::lib::UserElf image;
        KASSERT(image.Prepare(kos_hello_user_begin, hold_size, 4, argv) == kos::lib::UserElfResult::Ok);
        UserProcessContext reader{};
        reader.uid = uid;
        const auto child = image.Start("monitor-reader", false, 0, &reader);
        KASSERT(child);
        ChildStatus result{};
        KASSERT(scheduler.WaitUser(child, 180, nullptr, 0, result) == ChildWait::Exited);
        KASSERT(result.code == 0);
    };
    snapshot_for(21, "own");
    snapshot_for(22, "other");
    snapshot_for(0, "other");
    kos::console::Logger::Log("ring3-monitor: scoped snapshot and bounded sleep PASS");
    // Run the two exact installed ELF artifacts as independent CPL3 readers,
    // with an actual live process on the other CPU/UID. The shell's disk
    // resolution/integrity policy is covered separately in the normal ISO.
    auto contains = [](const char* buf, uint32_t size, const char* token) {
        for (uint32_t i = 0; i < size; ++i) {
            uint32_t j = 0;
            while (token[j] && i + j < size && buf[i+j] == token[j]) ++j;
            if (!token[j]) return true;
        }
        return false;
    };
    auto list_for = [&](bool threads, uint32_t uid, const char* expected) {
        const auto* begin = threads ? kos_threads_user_begin : kos_ps_user_begin;
        const auto* end = threads ? kos_threads_user_end : kos_ps_user_end;
        const char* const argv[] = {threads ? "threads" : "ps"};
        kos::lib::UserElf image;
        KASSERT(image.Prepare(begin, uint32_t(end-begin), 1, argv) == kos::lib::UserElfResult::Ok);
        UserProcessContext reader{};
        reader.uid = uid;
        const auto child = image.Start(argv[0], true, 0, &reader);
        KASSERT(child);
        char out[512];
        ChildStatus result{};
        KASSERT(scheduler.WaitUser(child, 180, out, sizeof(out), result) == ChildWait::Exited);
        KASSERT(result.code == 0 && result.written > 0);
        KASSERT(contains(out, result.written, expected));
        KASSERT(contains(out, result.written, threads ? "TID(hex) PID UID CORE STATE TICKS COMMAND" :
                                                       "PID UID CORE STATE TICKS COMMAND"));
        KASSERT(contains(out, result.written, "cancel-target") == (uid == 21));
        // Kernel task names must never leak, including for root.
        KASSERT(!contains(out, result.written, "test-parent"));
        KASSERT(scheduler.IsAlive(victim));
    };
    for (unsigned threads = 0; threads < 2; ++threads) {
        list_for(threads, 21, "UID 21 | count 2");
        list_for(threads, 22, "UID 22 | count 1");
        list_for(threads, 0, "UID 0 | count 1");
    }
    kos::console::Logger::Log("ring3-process-bin: ps/threads UID isolation PASS");

    cancel(21, 0, "deny");
    cancel(0, 0, "deny");
    cancel(21, victim_pid, nullptr); // kernel rejects a grant assigned to a non-root identity
    KASSERT(scheduler.IsAlive(victim));
    cancel(0, victim_pid, "allow");
    KASSERT(scheduler.WaitUser(victim, 180, nullptr, 0, result) == ChildWait::Cancelled);
    KASSERT(!scheduler.IsAlive(victim) && AddressSpace::Count() == spaces);
    kos::console::Logger::Log("ring3-admin: narrow grant, default deny and cancellation PASS");
    auto* parent = scheduler.CreateTask((void*)&RunOrphanProbeParent, 16384, PRIORITY_NORMAL, "orphan-probe", nullptr, 0, false);
    KASSERT(parent);
    const auto parent_id = parent->task_id;
    KASSERT(scheduler.ResumeTask(parent_id));
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        if (orphan_child_id && !scheduler.IsAlive(orphan_child_id) && !scheduler.IsAlive(parent_id) &&
            AddressSpace::Count() == spaces) break;
        SchedulerAPI::SleepThread(20);
    }
    KASSERT(orphan_child_id && !scheduler.IsAlive(orphan_child_id) &&
            !scheduler.IsAlive(parent_id) && AddressSpace::Count() == spaces);
    kos::console::Logger::Log("ring3-process: two terminals + monitor cancellation + wait PASS");
}
