#pragma once
#include <kos/mouse_control.h>
#include <common/types.hpp>
#include <kos/user_syscall.h>
#include <kos/user_ipinfo.h>
#include <kos/gpu_report.h>
#include <kos/gpu_compute_command.h>
#include <kos/cpu_admin_command.h>

namespace kos::process {
    using namespace kos::common;

    // Kernel inputs, copied by value; no credentials or device pointers are
    // inherited from an ELF image. stdout is a separate explicit grant.
    struct UserProcessContext {
        uint32_t uid = 0xFFFFFFFFu, gid = 0xFFFFFFFFu;
        // Immutable authenticated account name, captured by the trusted launcher.
        // Never consult the mutable global login when a Ring 3 process asks.
        char user_name[KOS_SC_IDENTITY_NAME]{};
        void BindIdentity(uint32_t user, uint32_t group, const int8_t (&name)[KOS_SC_IDENTITY_NAME]) {
            uid = user; gid = group;
            uint32_t i = 0;
            while (i + 1 < sizeof(user_name) && name[i]) { user_name[i] = char(name[i]); ++i; }
            while (i < sizeof(user_name)) user_name[i++] = 0;
        }
        uint32_t pipe_epoch = 0; // authenticated session, never inherited from ELF
        uint32_t mq_epoch = 0; // independently authenticated queue session
        uint32_t session_epoch = 0; // ownership only; never grants an IPC syscall
        int32_t terminal = -1;
        uint32_t terminal_window = 0;
        bool grant_stdin = false;
        uint32_t account_admin_op = 0;
        char account_admin_name[KOS_SC_IDENTITY_NAME]{};
        bool grant_mq_escape = false; // verified foreground mqrecv only; not a panel grant
        kos_mouse_request_t mouse_request{};
        uint32_t mouse_epoch = 0;
        uint32_t cursor_change = 0; // exact confirmed mutation, verified foreground root only
        uint32_t cpu_record_seconds = 0; // verified foreground root passive recorder only
        bool grant_cpu_record = false;
        kos_cpu_admin_request_t cpu_admin{}; // exact verified invocation, one action only
        // Fixed verified cpuload worker; zero duration means no role.
        uint32_t load_start = 0, load_duration = 0, load_burst = 0;
        bool load_background = false;
        bool grant_cancel = false; // Foreground sleep only: Ctrl+C, not input.
        bool grant_top_panel = false;  // Trusted foreground monitor only.
        bool grant_ping = false;
        bool grant_trace = false;
        uint32_t trace_ip = 0;     // Bound to the address resolved by the launcher.
        uint32_t trace_map = 0; // Kernel-owned presentation token; never supplied by Ring 3.
        bool grant_admin_file_read = false; // Trusted root applets only; never permits writes.
        // The certificate store (#620, kos/cert_store.h): what the verified
        // web server's trusted launch, by root, asked for, and for which name
        uint8_t cert_grant = 0;
        char cert_name[20]{};
        static constexpr uint8_t CertImport = 1, CertRemove = 2, CertList = 3, CertLoad = 4;
        bool grant_mac_status = false;
        // ipinfo: the report its launcher made (kos/user_ipinfo.h); it lives
        // until the launcher has waited for the child. Never from Ring 3.
        const kos_ipinfo_t* ipinfo = nullptr;
        // ipinfo's RDAP servers (#444) and the target's address (its TLS
        // certificate, #445), chosen and resolved by its launcher: with the
        // TcpIpinfo role, the only addresses it may connect to (port 443)
        uint32_t ipinfo_servers[3] = {0, 0, 0};
        const kos_gpu_report_t* gpu_report = nullptr; // verified inventory launch only
        kos_gpu_compute_request_t gpu_compute{}; // exact verified one-shot request
#ifdef KOS_RING3_DNS_TEST
        bool grant_dns_fixture = false;  // Trusted private DNS launcher only.
#endif
#ifdef KOS_RING3_TCP_TEST
        uint8_t tcp_fixture_peer = 0xff; // Kernel launcher assigns a distinct fixture or application role.
#endif
        static constexpr uint8_t TcpFixtureListener = 3, TcpFixtureLocalClient = 4;
        static constexpr uint8_t TcpLocalServer = 5, TcpLocalClient = 6, TcpPrivateServer = 7, TcpPrivateClient = 8, TcpPortcheck = 9, TcpIpinfo = 10, TcpBrowser = 11;
        // The verified web server image (#615): its own listener and streams
        static constexpr uint8_t TcpWebServer = 12;
        uint32_t control_pid = 0; // Exact verified /bin control target; never inherited.
        uint8_t control_operation = 0;
        bool grant_exec_request = false; // Verified launcher only: one deferred private exec.
        // Nonzero, kernel-assigned pair for one isolated web document.
        uint32_t web_document = 0, web_origin = 0;
        // KOs Browser's renderer (#171): web_document is its generation and
        // web_origin its channel + 1 (process/web_render_channel.hpp)
        bool web_ipc = false;
        // The verified KOs Browser: may ask its launcher for renderers
        bool grant_web_renderer = false;
        bool stream_stdout = false; // Explicitly granted by a trusted launcher.
        // Exact isolated PID authorized for cancellation by the trusted parent.
        // Never set from argv, a manifest, or an executable.
        uint32_t cancel_pid = 0;
        char cwd[KOS_SC_CWD_CAPACITY] = "/";
        char build_target[KOS_SC_CWD_CAPACITY]{}; // Explicit kernel-only publication grant
    };

    using UserOutputSink = bool (*)(void*, const char*, uint32_t);
    enum class WebIpcRole { None, Browser, Renderer };
    enum class ChildWait { Exited, Faulted, Cancelled, TimedOut, NotChild, BufferTooSmall, InvalidContext, OutputClosed };
    struct ChildStatus {
        uint32_t written = 0, code = 0, cpu = 0;
        uint32_t end_tick = 0;   // PIT tick the child ended at (0: unknown)
        bool cpu_admin_requested = false;
    };
    constexpr uint32_t kIsolatedPidBit = 0x80000000u;
}
