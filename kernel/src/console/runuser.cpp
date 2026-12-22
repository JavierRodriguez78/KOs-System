#include <console/runuser.hpp>
#include <console/tty.hpp>
#include <graphics/terminal.hpp>
#include <services/user_service.hpp>
#include <lib/stdio.hpp>
#include <lib/string.hpp>
#include <lib/user_elf.hpp>
#include <process/scheduler.hpp>
#ifdef KOS_RING3_TCP_MEMORY_TEST
#include <net/tcp_ipv4.hpp>
#endif

extern "C" const uint8_t kos_hello_user_begin[], kos_hello_user_end[];

namespace kos::console {
void RunUserHello(uint32_t argc, const char* const* argv, int32_t terminal) {
    namespace smp = kos::arch::x86::smp;
    using namespace kos::process;
    auto* scheduler = g_scheduler;
    if (!scheduler || !scheduler->IsSchedulingEnabled() || !smp::g_percpu_ready) {
        TTY::Write("runuser: scheduler is not ready\n");
        return;
    }
    UserProcessContext inherited{};
    auto* usvc = kos::services::GetUserService();
    const auto* user = usvc ? usvc->CurrentUser() : nullptr;
    if (!user) { TTY::Write("runuser: no signed-in user\n"); return; }
    inherited.uid = user->uid;
    inherited.gid = user->gid;
    const auto* cwd = kos::sys::table()->cwd;
    if (!cwd || !*cwd) cwd = "/";
    uint32_t i = 0;
    while (i < sizeof(inherited.cwd) && cwd[i]) {
        inherited.cwd[i] = cwd[i];
        ++i;
    }
    if (i == sizeof(inherited.cwd)) { TTY::Write("runuser: directory too long\n"); return; }
    inherited.cwd[i] = 0;
    inherited.terminal = terminal;
    const char* mode = argc > 1 ? argv[1] : "";
    auto is = [&](const char* name) {
        const char* text = mode;
        while (*text && *text == *name) { ++text; ++name; }
        return *text == *name;
    };
    inherited.grant_stdin = is("read") && argc == 2;
    bool needs_cpu0 = is("cat") || is("ls") || is("append") || is("ifconfig");
#if defined(KOS_RING3_DNS_TEST) && !defined(KOS_USER_DNS_PRIVATE)
    inherited.grant_dns_fixture = is("probe-dns") || is("probe-dns-cleanup") ||
#ifdef KOS_RING3_DNS_SEEDED_TEST
        (argc == 2 && is("probe-dns-no-seed")) ||
#endif
        (argc == 2 && is("probe-dns-gui"));
    needs_cpu0 |= inherited.grant_dns_fixture;
#endif
    if (terminal >= 0) {
        inherited.terminal_window = kos::gfx::Terminal::WindowOf(terminal);
        if (!inherited.terminal_window ||
            kos::gfx::Terminal::ThreadTerminal(SchedulerAPI::GetCurrentThreadId()) != terminal)
            return;
    }
#if defined(KOS_RING3_DNS_TEST) && !defined(KOS_USER_DNS_PRIVATE)
    if (argc == 2 && is("probe-dns-pair")) {
        uint32_t children[2]{};
        const uint32_t len = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
        inherited.grant_dns_fixture = true;
        for (unsigned n = 0; n < 2; ++n) {
            kos::lib::UserElf child;
            const char* args[] = {"runuser", "dns-pair-child", n ? "resolve" : "cancel"};
            if (child.Prepare(kos_hello_user_begin, len, 3, args) != kos::lib::UserElfResult::Ok)
                break;
            children[n] = child.Start("dns-ring3-probe", true, 0, &inherited);
            if (!children[n]) break;
        }
        bool success = children[0] && children[1] && children[0] != children[1];
        for (auto tid : children) {
            if (!tid) continue;
            if (!success) {
                scheduler->KillTask(tid);
                scheduler->AbandonUserCompletion(tid);
                continue;
            }
            ChildStatus status{};
            char output[128];
            const auto outcome = scheduler->WaitUser(tid, 700, output, sizeof(output), status);
            if (outcome != ChildWait::Exited) {
                scheduler->KillTask(tid);
                scheduler->AbandonUserCompletion(tid);
            } else {
                for (uint32_t pos = 0; pos < status.written; ++pos) TTY::PutChar(output[pos]);
            }
            success = outcome == ChildWait::Exited && status.code == 0;
            if (!success) {
                char diagnostic[80];
                kos::sys::snprintf(diagnostic, sizeof(diagnostic), "DNS probe %u: wait %u exit %u\n",
                                   tid, (unsigned)outcome, status.code);
                TTY::Write(diagnostic);
            }
        }
        TTY::Write(success ? "Ring 3 DNS pair PASS\n" : "Ring 3 DNS pair FAIL\n");
        return;
    }
#endif
#if defined(KOS_RING3_TCP_TEST) && !defined(KOS_USER_TCP_LOCAL) && !defined(KOS_USER_TCP_E1000) && !defined(KOS_USER_TCP_CLIENT)
#ifdef KOS_TCP_SS_TEST
    const bool ss_probe = is("probe-tcp-ss-pair");
    const kos::services::User* accounts[2]{};
    if (ss_probe) {
        if (argc != 2 || user->uid != 0) { TTY::Write("TCP ss probe: root required\n"); return; }
        accounts[0] = usvc->Find(reinterpret_cast<const int8_t*>("netalpha"));
        accounts[1] = usvc->Find(reinterpret_cast<const int8_t*>("netbeta"));
        if (!accounts[0] || !accounts[1] || accounts[0]->locked || accounts[1]->locked ||
            !accounts[0]->uid || !accounts[1]->uid || accounts[0]->uid == accounts[1]->uid) {
            TTY::Write("TCP ss probe: two fixture accounts required\n");
            return;
        }
    }
#else
    constexpr bool ss_probe = false;
#endif
#ifdef KOS_RING3_TCP_MEMORY_TEST
    if (argc == 2 && is("probe-tcp-memory-report")) {
        kos::net::tcp_ipv4::RequestRing3MemoryReport();
        TTY::Write("TCP memory report queued\n");
        return;
    }
#endif
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
    const bool loop_pair = is("probe-tcp-local-pair");
    const bool cancel_pair = loop_pair && argc == 3 && kos::lib::String::strcmp(argv[2], "cancel") == 0;
    if (loop_pair && (argc == 2 || cancel_pair)) {
#else
    constexpr bool loop_pair = false, cancel_pair = false;
    if ((is("probe-tcp-pair") || ss_probe) && argc == 2) {
#endif
        uint32_t children[2]{};
        const uint32_t len = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
        for (unsigned i = 0; i < 2; ++i) {
            kos::lib::UserElf child;
            const char* args[] = {"runuser", loop_pair ? "tcp-local-role" :
                ss_probe ? "tcp-ss-stream" : "tcp-stream", i ? "1" : "0", "cancel"};
#ifdef KOS_TCP_SS_TEST
            if (ss_probe) {
                inherited.uid = accounts[i]->uid;
                inherited.gid = accounts[i]->gid;
            }
#endif
            inherited.tcp_fixture_peer = loop_pair ?
                (i ? UserProcessContext::TcpFixtureLocalClient : UserProcessContext::TcpFixtureListener)
                : uint8_t(i);
            if (child.Prepare(kos_hello_user_begin, len, cancel_pair ? 4u : 3u, args) != kos::lib::UserElfResult::Ok)
                break;
            children[i] = child.Start("tcp-ring3-probe", true, i ? smp::OnlineCount() - 1 : 0,
                                      &inherited);
            if (!children[i]) break;
        }
        const bool launched_pair = children[0] && children[1] && children[0] != children[1];
        bool success = launched_pair;
        for (auto tid : children) {
            if (!tid) continue;
            if (!launched_pair || (!success && !ss_probe)) {
                scheduler->KillTask(tid);
                scheduler->AbandonUserCompletion(tid);
                continue;
            }
            ChildStatus status{};
            char output[192];
            auto result = scheduler->WaitUser(tid, 900, output, sizeof(output), status);
            if (result != ChildWait::Exited) {
                scheduler->KillTask(tid);
                scheduler->AbandonUserCompletion(tid);
            }
            for (uint32_t n = 0; result == ChildWait::Exited && n < status.written; ++n)
                TTY::PutChar(output[n]);
            if (result != ChildWait::Exited || status.code != 0) {
                char diagnostic[80];
                kos::sys::snprintf(diagnostic, sizeof(diagnostic), "TCP probe %u: wait %u exit %u\n",
                                   tid, (unsigned)result, status.code);
                TTY::Write(diagnostic);
                success = false;
            }
        }
        TTY::Write(success ? "Ring 3 TCP pair PASS\n" : "Ring 3 TCP pair FAIL\n");
        return;
    }
#ifndef KOS_RING3_LOOPBACK_PAIR_TEST
    if (argc == 2 && (is("probe-tcp-timeout") || is("probe-tcp-abandon") || is("probe-tcp-cancel")))
        inherited.tcp_fixture_peer = 2;
    if (argc == 2 && (is("probe-tcp-live-exit") || is("probe-tcp-gui")))
        inherited.tcp_fixture_peer = 0;
#ifdef KOS_RING3_PASSIVE_TEST
    if (argc == 2 && (is("probe-tcp-passive") || is("probe-tcp-passive-cancel")
#ifndef KOS_RING3_LOOPBACK_TEST
                      || is("probe-tcp-passive-close")
#endif
                      )) {
#ifdef KOS_TCP_SS_TEST
        const auto* account = usvc->Find(reinterpret_cast<const int8_t*>("netalpha"));
        if (user->uid != 0 || !account || account->locked || !account->uid) {
            TTY::Write("TCP incoming ss probe: unprivileged fixture account required\n");
            return;
        }
        inherited.uid = account->uid;
        inherited.gid = account->gid;
#endif
        inherited.tcp_fixture_peer = UserProcessContext::TcpFixtureListener;
    }
#endif
#endif
#endif
    kos::lib::UserElf program;
    const uint32_t size = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
    const auto result = program.Prepare(kos_hello_user_begin, size, argc, argv);
    if (result != kos::lib::UserElfResult::Ok) {
        TTY::Write(result == kos::lib::UserElfResult::InvalidArguments
                   ? "runuser: arguments exceed the pilot limits\n"
                   : "runuser: the isolated ELF could not be prepared\n");
        return;
    }
    const auto tid = program.Start("hello-user", true, needs_cpu0 ? 0u : smp::OnlineCount() - 1, &inherited);
    if (!tid) {
        TTY::Write("runuser: cannot start isolated task\n");
        return;
    }
    if (inherited.grant_stdin) TTY::Write("runuser: type one key\n");
    char output[kUserConsoleCapacity];
    ChildStatus status{};
    // Wait inside the kernel. A queued exit wakes the parent only after the
    // child is off its CPU and has released the address space and stack.
    const auto result_wait = scheduler->WaitUser(tid, 900, output, sizeof(output), status);
    if (result_wait == ChildWait::TimedOut) {
        scheduler->KillTask(tid);
        scheduler->AbandonUserCompletion(tid);
    }
    // A graphical terminal index may be reused after a window closes.
    // Never redirect this process's output to a different window.
    if (terminal >= 0 &&
        (kos::gfx::Terminal::WindowOf(terminal) != inherited.terminal_window ||
         kos::gfx::Terminal::ThreadTerminal(SchedulerAPI::GetCurrentThreadId()) != terminal)) return;
    char line[48];
    switch (result_wait) {
        case ChildWait::Exited:
            for (uint32_t n = 0; n < status.written; ++n) TTY::PutChar(output[n]);
            kos::sys::snprintf(line, sizeof(line), "runuser: exit %u\n", status.code);
            TTY::Write(line);
            break;
        case ChildWait::Faulted:
            kos::sys::snprintf(line, sizeof(line), "runuser: user exception %u\n", status.code);
            TTY::Write(line);
            break;
        case ChildWait::Cancelled: TTY::Write("runuser: cancelled\n"); break;
        case ChildWait::TimedOut:  TTY::Write("runuser: timeout; task stopped\n"); break;
        default:                  TTY::Write("runuser: no exit status\n"); break;
    }
}
}
