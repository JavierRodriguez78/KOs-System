#include <kos/user_ipinfo.h>
#include <kos/gpu_report.h>
#include <arch/x86/hardware/interrupts/user_syscall.hpp>
#include <arch/x86/hardware/interrupts/interrupt_frame.hpp>
#include <kos/user_syscall.h>
#include <kos/web_renderer.h>
#include <process/web_render_channel.hpp>
#include <kos/user_net.h>
#include <kos/e1000_stats.h>
#include <kos/cpu_sample.h>
#include <kos/sched_stats.h>
#include <lib/cpu_sample_snapshot.hpp>
#include <lib/e1000_stats_snapshot.hpp>
#include <drivers/net/e1000/e1000_poll.h>
#include <kos/user_dns.h>
#include <kos/user_system.h>
#include <kos/hw_inventory.h>
#include <hwinfo/inventory_store.hpp>
#include <kernel/trusted_utc.hpp>
#include <kernel/seed_entropy.hpp>
#ifdef KOS_ENTROPY_TEST
#include <kos/user_entropy_test.h>
#endif
#include <arch/x86/hardware/rtc/rtc.hpp>
#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <memory/heap.hpp>
#include <memory/pmm.hpp>
#include <net/netstack.hpp>
#if defined(KOS_TCP_SS_TEST) || defined(KOS_RING3_TCP_TEST)
#include <net/tcp_ipv4.hpp>
#endif
#ifdef KOS_RING3_TCP_TEST
#include <kos/user_tcp_test.h>
#endif
#include <ui/route_map.hpp>
#include <net/nic.hpp>
#include <memory/uaccess.hpp>
#include <lib/user_file_io.hpp>
#include <lib/cert_store_syscall.hpp>
#include <lib/user_media.hpp>
#include <kos/graphics_control.h>
#include <ui/cursor.hpp>
#include <ui/input.hpp>
#include <process/pipe.hpp>
#include <process/message_queue.hpp>
#include <ui/app_gfx.hpp>
#include <graphics/gpu_accel.hpp>
#include <lib/user_gfx3d.hpp>
#include <process/scheduler.hpp>
#include <graphics/terminal.hpp>
#include <drivers/vga/vga.hpp>

namespace kos::arch::x86::hardware::interrupts {
namespace {
    namespace uaccess = kos::memory::uaccess;

#ifdef KOS_USER_TCP_SERVER
    // The web server role (#615): every TCP selector goes to its own mailbox
    // (tcp_ipv4::OpenServerListener and the rest). Same argument rules as
    // the other roles; LISTEN takes EBX=port, ECX=IPv4 address (127.0.0.1,
    // the interface's address or 0.0.0.0), EDX=0.
    int32_t ServerTcp(uint32_t op, uint32_t ebx, uint32_t ecx, uint32_t edx,
                      const process::UserNetworkGrant& grant) {
        namespace tcp = kos::net::tcp_ipv4;
        using Mailbox = kos::net::UserTcpMailbox;
        const auto owner = grant.owner;
        switch (op) {
        case KOS_SC_TCP_LISTEN_IPV4:
            if (edx) return KOS_SC_E_ARGUMENT;
            return tcp::OpenServerListener(owner, grant.uid, ecx, ebx);
        case KOS_SC_TCP_CONNECT_IPV4:
            return tcp::OpenServerConnect(owner, ebx, ecx, edx, grant.uid);
        case KOS_SC_TCP_ACCEPT: {
            if (ecx < 100 || ecx > 5000 || edx) return KOS_SC_E_ARGUMENT;
            kos::net::UserTcpCommand cmd{};
            cmd.op = kos::net::UserTcpOp::Accept;
            cmd.timeout_ms = uint16_t(ecx);
            return tcp::SubmitServer(owner, ebx, cmd) ? KOS_SC_OK : KOS_SC_E_HANDLE;
        }
        case KOS_SC_TCP_POLL: {
            if (edx != sizeof(kos_user_tcp_result_t)) return KOS_SC_E_ARGUMENT;
            kos::net::UserTcpReply reply{};
            uint32_t ticket{};
            const auto polled = tcp::PollServer(owner, ebx, reply, ticket);
            if (polled != KOS_SC_OK) return polled;
            kos_user_tcp_result_t out{};
            out.result = reply.result;
            out.count = reply.count;
            for (uint32_t i = 0; i < out.count; ++i) out.bytes[i] = reply.bytes[i];
            if (uaccess::CopyToUser(ecx, &out, sizeof(out), sizeof(out)) != uaccess::Result::Ok)
                return KOS_SC_E_ADDRESS;
            return tcp::AcknowledgeServer(owner, ebx, ticket) ? KOS_SC_OK : KOS_SC_E_CANCELLED;
        }
        case KOS_SC_TCP_CANCEL:
            if (ecx || edx) return KOS_SC_E_ARGUMENT;
            return tcp::CancelServer(owner, ebx) ? KOS_SC_OK : KOS_SC_E_HANDLE;
        case KOS_SC_TCP_CLOSE: {
            if (ecx || edx) return KOS_SC_E_ARGUMENT;
            kos::net::UserTcpCommand cmd{};
            cmd.op = kos::net::UserTcpOp::Close;
            return tcp::SubmitServer(owner, ebx, cmd) ? KOS_SC_OK : KOS_SC_E_HANDLE;
        }
        case KOS_SC_TCP_READ: case KOS_SC_TCP_WRITE: {
            const bool read = op == KOS_SC_TCP_READ;
            if (!edx || edx > KOS_USER_TCP_MAX_BYTES ||
                (read && ecx && (ecx < Mailbox::MinReadTimeoutMs || ecx > Mailbox::MaxReadTimeoutMs)))
                return KOS_SC_E_ARGUMENT;
            kos::net::UserTcpCommand cmd{};
            cmd.op = read ? kos::net::UserTcpOp::Read : kos::net::UserTcpOp::Write;
            cmd.count = uint16_t(edx);
            if (read) cmd.timeout_ms = uint16_t(ecx);
            else if (uaccess::CopyFromUser(cmd.bytes, sizeof(cmd.bytes), ecx, cmd.count) != uaccess::Result::Ok)
                return KOS_SC_E_ADDRESS;
            return tcp::SubmitServer(owner, ebx, cmd) ? KOS_SC_OK : KOS_SC_E_HANDLE;
        }
        default:
            return KOS_SC_E_OPERATION;
        }
    }
#endif

    int32_t WriteConsole(process::Scheduler& scheduler, uint32_t handle,
                         uint32_t user_text, uint32_t count) {
        if (handle != KOS_SC_STDOUT) return KOS_SC_E_HANDLE;
        if (count > KOS_SC_MAX_WRITE) return KOS_SC_E_ARGUMENT;
        char text[KOS_SC_MAX_WRITE];
        if (uaccess::CopyFromUser(text, sizeof(text), user_text, count) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        switch (scheduler.AppendUserConsole(text, count)) {
            case process::UserConsoleResult::Ok: return static_cast<int32_t>(count);
            case process::UserConsoleResult::Full: return KOS_SC_E_CAPACITY;
            case process::UserConsoleResult::Again: return KOS_SC_E_AGAIN;
            default: return KOS_SC_E_HANDLE;
        }
    }

    int32_t TopPanel(process::Scheduler& scheduler, uint32_t user, uint32_t bytes, uint32_t mode) {
        int32_t terminal;
        uint32_t window, owner;
        if (!scheduler.GetTopPanelTarget(terminal, window, owner)) return KOS_SC_E_ACCESS;
        if (mode == KOS_TOP_QUERY) {
            if (bytes != sizeof(kos_top_panel_info_t)) return KOS_SC_E_ARGUMENT;
            kos_top_panel_info_t info{};
            info.cols = KOS_TOP_COLS;
            info.rows = KOS_TOP_ROWS;
            if (terminal >= 0 && !gfx::Terminal::TopPanelSize(terminal, window, info.cols, info.rows))
                return KOS_SC_E_HANDLE;
            info.online_cpus = smp::OnlineCount();
            for (uint32_t i = 0; i < info.online_cpus && i < KOS_TOP_CPUS; ++i) {
                info.cpu[i].busy = smp::g_cpus[i].busy_ticks;
                info.cpu[i].idle = smp::g_cpus[i].idle_ticks;
            }
            return uaccess::CopyToUser(user, &info, sizeof(info), bytes) == uaccess::Result::Ok
                ? KOS_SC_OK : KOS_SC_E_ADDRESS;
        }
        uint16_t cells[KOS_TOP_COLS * KOS_TOP_ROWS];
        if (mode != KOS_TOP_PRESENT || bytes != sizeof(cells)) return KOS_SC_E_ARGUMENT;
        if (uaccess::CopyFromUser(cells, sizeof(cells), user, bytes) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        bool shown = terminal >= 0 ? gfx::Terminal::ShowTopPanel(terminal, window, owner, cells)
                                  : drivers::vga::VGA::ShowTopPanel(owner, cells);
        return shown ? KOS_SC_OK : KOS_SC_E_HANDLE;
    }

    int32_t DescribeAbi(uint32_t user_buffer, uint32_t bytes, uint32_t reserved) {
        if (bytes != KOS_SC_ABI_INFO_SIZE || reserved != 0) return KOS_SC_E_ARGUMENT;
        const kos_user_abi_info_t info{sizeof(info), KOS_SC_ABI_VERSION, uaccess::kMaxCopy, 0};
        const auto result = uaccess::CopyToUser(user_buffer, &info, sizeof(info), sizeof(info));
        return result == uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
    }
}

// Syscalls a migratable program (#324) may make on any CPU: what they touch
// is guarded by a spinlock (the scheduler's, uaccess on the current CPU) or
// is per CPU. Every other one is served on CPU 0: the terminals, FAT32/ATA,
// the window manager, audio and the network stack protect their data by
// disabling interrupts, which does not stop another CPU.
bool RunsOnAnyCpu(uint32_t version, uint32_t op) {
    if (version != KOS_SC_ABI_VERSION) return true;     // refused before any work
    switch (op) {
        case KOS_SC_GET_ABI_INFO: case KOS_SC_YIELD: case KOS_SC_SLEEP_TICKS: case KOS_SC_EXIT:
        case KOS_SC_UPTIME: case KOS_SC_CONSOLE_WRITE: case KOS_SC_CPU_LOAD_STEP:
        case KOS_SC_SCHED_STATS: case KOS_SC_PROCESS_INFO: case KOS_SC_SELF_IDENTITY:
        case KOS_SC_PROCESS_LIST:
        case KOS_SC_WEB_RENDER_REPLY: case KOS_SC_WEB_IPC_OPEN: case KOS_SC_WEB_IPC_SEND:
        case KOS_SC_WEB_IPC_RECV: case KOS_SC_WEB_IPC_FRAME:
            return true;
        default:
            return false;
    }
}

uint32_t DispatchUserSyscall(uint32_t esp) {
    auto& frame = *reinterpret_cast<InterruptFrame*>(esp);
    auto* scheduler = process::g_scheduler;
    if (!scheduler || !scheduler->IsCurrentUserFrame(esp)) {
        frame.eax = KOS_SC_E_CONTEXT;
        return esp;
    }
    const auto version = frame.eax >> 16;
    const auto op = frame.eax & 0xFFFFu;
    // A CPU 0 service asked for on another CPU: nothing is done here. The
    // frame goes back to the int instruction and the thread moves to CPU 0,
    // where the same syscall runs from the start. Only for migratable
    // threads; one pinned here by its creator is served here as before.
    if (smp::CurrentCpu() != 0 && !RunsOnAnyCpu(version, op)) {
        uint8_t insn[2];
        if (frame.eip >= 2 &&
            uaccess::CopyFromUser(insn, sizeof(insn), frame.eip - 2, sizeof(insn)) == uaccess::Result::Ok &&
            insn[0] == 0xCD && insn[1] == KOS_SC_VECTOR) {
            frame.eip -= 2;
            if (const auto next = scheduler->OnUserCpu0Syscall(esp)) return next;
            frame.eip += 2;
        }
    }
    const bool no_args = (frame.ebx | frame.ecx | frame.edx) == 0;
    int32_t result;
    if (version == 0 && op == KOS_SC_DISCOVER)
        result = no_args ? KOS_SC_ABI_VERSION : KOS_SC_E_ARGUMENT;
    else if (version != KOS_SC_ABI_VERSION)
        result = KOS_SC_E_VERSION;
    else if (scheduler->IsCurrentWebRenderer() && !kos_web_renderer_allows(op))
        result = KOS_SC_E_ACCESS;
    else {
        switch (op) {
            case KOS_SC_WEB_RENDER_REPLY: {
                if (!scheduler->IsCurrentWebRenderer()) { result = KOS_SC_E_ACCESS; break; }
                if (frame.ecx != KOS_WEB_RENDER_REPLY_BYTES || frame.edx) {
                    result = KOS_SC_E_ARGUMENT; break;
                }
                char reply[KOS_WEB_RENDER_REPLY_BYTES];
                if (uaccess::CopyFromUser(reply, sizeof(reply), frame.ebx, frame.ecx) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS; break;
                }
                result = scheduler->SubmitWebRendererReply(reply, sizeof(reply));
                break;
            }
            // KOs Browser and its isolated renderer (#171): the role decides
            case KOS_SC_WEB_IPC_OPEN: case KOS_SC_WEB_IPC_SEND:
            case KOS_SC_WEB_IPC_RECV: case KOS_SC_WEB_IPC_FRAME:
                result = process::web_ipc::Dispatch(op, frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_GET_ABI_INFO:
                result = DescribeAbi(frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_YIELD:
                if (!no_args) { result = KOS_SC_E_ARGUMENT; break; }
                // Save the scalar return in the original frame before it
                // can be staged by the scheduler. No borrow across the switch.
                frame.eax = KOS_SC_OK;
                return scheduler->OnYieldInterrupt(esp);
            case KOS_SC_CONSOLE_WRITE:
                result = WriteConsole(*scheduler, frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_CONSOLE_READ:
                result = frame.ebx != KOS_SC_STDIN ? KOS_SC_E_HANDLE :
                         (frame.ecx || frame.edx ? KOS_SC_E_ARGUMENT : scheduler->ReadUserConsole());
                break;
            case KOS_SC_EXEC_REQUEST: {
                if (!scheduler->CanRequestUserExec()) { result = KOS_SC_E_ACCESS; break; }
                kos_user_exec_request_t request{};
                if (frame.ecx != sizeof(request) || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                if (uaccess::CopyFromUser(&request, sizeof(request), frame.ebx, frame.ecx) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS;
                    break;
                }
                result = scheduler->SubmitUserExec(request);
                break;
            }
            case KOS_SC_BUILD_PUBLISH:
                result = kos::lib::PublishUserBuild(frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_CERT_STORE:
                result = kos::lib::DispatchCertStore(frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_FILE_OPEN: case KOS_SC_FILE_READ: case KOS_SC_FILE_WRITE:
            case KOS_SC_FILE_READ_AT:
            case KOS_SC_FILE_CLOSE: case KOS_SC_FILE_LIST: case KOS_SC_FILE_MKDIR:
            case KOS_SC_FILE_RENAME: case KOS_SC_FILE_REMOVE:
                result = kos::lib::DispatchUserFileIo(op, frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_PIPE_CATALOG: {
                uint32_t uid=0xffffffffu,epoch=0;
                if(!scheduler->GetCurrentPipeSession(uid,epoch)){result=KOS_SC_E_ACCESS;break;}
                auto* manager=kos::process::g_pipe_manager;
                if(!manager){result=KOS_SC_E_UNAVAILABLE;break;}
                if(frame.ebx==KOS_PIPE_LIST){
                    kos_pipe_snapshot_t snapshot{};
                    if(frame.edx!=sizeof(snapshot)){result=KOS_SC_E_ARGUMENT;break;}
                    if(uaccess::CheckWritable(frame.ecx,sizeof(snapshot))!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                    result=manager->ProtectedList(uid,epoch,snapshot);
                    if(result==KOS_SC_OK&&uaccess::CopyToUser(frame.ecx,&snapshot,sizeof(snapshot),sizeof(snapshot))!=uaccess::Result::Ok)
                        result=KOS_SC_E_ADDRESS;
                }else if(frame.ebx==KOS_PIPE_CREATE||frame.ebx==KOS_PIPE_REMOVE){
                    kos_pipe_request_t request{};
                    if(frame.edx!=sizeof(request)){result=KOS_SC_E_ARGUMENT;break;}
                    if(uaccess::CopyFromUser(&request,sizeof(request),frame.ecx,sizeof(request))!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                    result=manager->ProtectedChange(uid,epoch,frame.ebx,request);
                }else result=KOS_SC_E_ARGUMENT;
                break;
            }
            case KOS_SC_MQ_CATALOG: {
                uint32_t uid=0xffffffffu,epoch=0;
                if(!scheduler->GetCurrentMqSession(uid,epoch)){result=KOS_SC_E_ACCESS;break;}
                auto* manager=kos::process::g_message_queue_manager;
                if(!manager){result=KOS_SC_E_UNAVAILABLE;break;}
                if(frame.ebx==KOS_MQ_LIST){
                    kos_mq_snapshot_t snapshot{};
                    if(frame.edx!=sizeof(snapshot)){result=KOS_SC_E_ARGUMENT;break;}
                    if(uaccess::CheckWritable(frame.ecx,sizeof(snapshot))!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                    result=manager->ProtectedList(uid,epoch,snapshot);
                    if(result==KOS_SC_OK&&uaccess::CopyToUser(frame.ecx,&snapshot,sizeof(snapshot),sizeof(snapshot))!=uaccess::Result::Ok)
                        result=KOS_SC_E_ADDRESS;
                }else if(frame.ebx==KOS_MQ_CREATE||frame.ebx==KOS_MQ_REMOVE){
                    kos_mq_request_t request{};
                    if(frame.edx!=sizeof(request)){result=KOS_SC_E_ARGUMENT;break;}
                    if(uaccess::CopyFromUser(&request,sizeof(request),frame.ecx,sizeof(request))!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                    result=manager->ProtectedChange(uid,epoch,frame.ebx,request);
                }else result=KOS_SC_E_ARGUMENT;
                break;
            }
            case KOS_SC_MQ_SEND: {
                kos_mq_send_t request{};
                if(frame.ecx!=sizeof(request)||frame.edx){result=KOS_SC_E_ARGUMENT;break;}
                if(uaccess::CopyFromUser(&request,sizeof(request),frame.ebx,sizeof(request))!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                result=scheduler->SendCurrentMq(request);
                break;
            }
            case KOS_SC_MQ_RECEIVE: {
                kos_mq_receive_t request{};
                if(frame.ecx!=sizeof(request)||frame.edx){result=KOS_SC_E_ARGUMENT;break;}
                if(uaccess::CheckWritable(frame.ebx,sizeof(request))!=uaccess::Result::Ok||
                    uaccess::CopyFromUser(&request,sizeof(request),frame.ebx,sizeof(request))!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                result=scheduler->ReceiveCurrentMq(request);
                if(result==KOS_SC_OK&&uaccess::CopyToUser(frame.ebx,&request,sizeof(request),sizeof(request))!=uaccess::Result::Ok)
                    result=KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_MOUSE_INFO: {
                if(frame.ecx!=sizeof(kos_mouse_info_t)||frame.edx){result=KOS_SC_E_ARGUMENT;break;}
                const auto info=kos::ui::MouseInfo();
                result=uaccess::CopyToUser(frame.ebx,&info,sizeof(info),sizeof(info))==uaccess::Result::Ok?KOS_SC_OK:KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_MOUSE_CALIBRATE: {
                const kos_mouse_request_t request{frame.ebx,frame.ecx,frame.edx};
                if(!kos_mouse_mutation(request)){result=KOS_SC_E_ARGUMENT;break;}
                const auto epoch=scheduler->ConsumeMouseGrant(request);
                result=epoch?kos::ui::ApplyMouseCalibration(epoch,request):KOS_SC_E_ACCESS;
                break;
            }
            case KOS_SC_CURSOR_CONTROL: {
                const auto op=frame.ebx;
                if(frame.ecx||frame.edx||(op!=KOS_CURSOR_QUERY&&!kos_cursor_mutation(op))) {
                    result=KOS_SC_E_ARGUMENT;break;
                }
                if(op!=KOS_CURSOR_QUERY&&!scheduler->ConsumeCursorGrant(op)) {result=KOS_SC_E_ACCESS;break;}
                if(!kos::ui::appgfx::Available()) {result=KOS_SC_E_UNAVAILABLE;break;}
                const bool hw=kos::gfx::gpu::HardwareCursorActive();
                if(op==KOS_CURSOR_QUERY) {
                    result=hw||kos::ui::GetCursorStyle()==kos::ui::CursorStyle::Triangle?
                        KOS_CURSOR_TRIANGLE:KOS_CURSOR_CROSSHAIR;break;
                }
                if(hw&&op==KOS_CURSOR_CROSSHAIR) {result=KOS_SC_E_UNSUPPORTED;break;}
                kos::ui::SetCursorStyle(op==KOS_CURSOR_TRIANGLE?kos::ui::CursorStyle::Triangle:kos::ui::CursorStyle::Crosshair);
                result=KOS_SC_OK;break;
            }
            case KOS_SC_GFX_OPEN: case KOS_SC_GFX_PRESENT: case KOS_SC_GFX_EVENT: case KOS_SC_GFX_CLOSE:
            case KOS_SC_AUDIO_OPEN: case KOS_SC_AUDIO_WRITE: case KOS_SC_AUDIO_STATUS: case KOS_SC_AUDIO_CLOSE:
            case KOS_SC_AUDIO_DRAIN: case KOS_SC_AUDIO_DEVICE_INFO:
            case KOS_SC_MEDIA_FEATURES: case KOS_SC_DISPLAY_INFO:
                result = kos::lib::DispatchUserMedia(op, frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_G3D_QUERY: case KOS_SC_G3D_OPEN: case KOS_SC_G3D_CLOSE:
            case KOS_SC_G3D_CLEAR: case KOS_SC_G3D_DRAW: case KOS_SC_G3D_PRESENT:
                result = kos::lib::DispatchUserGfx3d(op, frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_PING_START:
            case KOS_SC_TRACE_START:
            case KOS_SC_PING_POLL: {
                const bool start = op != KOS_SC_PING_POLL;
                const bool trace = op == KOS_SC_TRACE_START;
                if (frame.edx || (trace ? frame.ecx > KOS_USER_TRACE_RETRY
                                       : frame.ecx != (start ? 0u : KOS_USER_PING_BYTES))) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                if (smp::CurrentCpu() != 0) { result = KOS_SC_E_UNSUPPORTED; break; }
                if (!start && uaccess::CheckWritable(frame.ebx, KOS_USER_PING_BYTES) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS;
                    break;
                }
                uint8_t ttl = 0;
                uint32_t map = 0;
                const auto owner = scheduler->ClaimUserEcho(start, trace, frame.ebx, frame.ecx, ttl, map);
                if (!owner) { result = KOS_SC_E_ACCESS; break; }
                if (start) {
                    result = kos::net::stack::StartUserPing(owner, frame.ebx, ttl,
                        scheduler->GetCurrentTick(), trace && frame.ecx != KOS_USER_TRACE_ICMP);
                    break;
                }
                kos_ping_result_t out{};
                result = kos::net::stack::PollUserPing(owner, scheduler->GetCurrentTick(), out);
                if (result == KOS_SC_OK) {
                    if (map) kos::ui::routemap::RecordTrackedHop(map, ttl, out);
                    if (uaccess::CopyToUser(frame.ebx, &out, sizeof(out), sizeof(out)) != uaccess::Result::Ok)
                        result = KOS_SC_E_ADDRESS;
                }
                break;
            }
#ifdef KOS_TCP_SS_TEST
            case KOS_SC_TEST_TCP_INVENTORY: {
                if (frame.ecx != sizeof(kos_user_tcp_inventory_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT; break;
                }
                kos_user_process_info_t caller{};
                if (!scheduler->GetCurrentUserProcessInfo(caller) || caller.uid == 0xffffffffu) {
                    result = KOS_SC_E_ACCESS; break;
                }
                const auto out = kos::net::tcp_ipv4::ReadInventory(caller.uid);
                result = uaccess::CopyToUser(frame.ebx, &out, sizeof(out), sizeof(out)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
#endif
#if defined(KOS_RING3_LOOPBACK_PAIR_TEST) || defined(KOS_USER_TCP_CLIENT)
            case KOS_SC_TCP_CONNECT_IPV4: {
                const auto grant = scheduler->GetUserNetworkGrant(op);
                if (!grant.owner) { result = KOS_SC_E_ACCESS; break; }
#ifdef KOS_USER_TCP_SERVER
                if (grant.peer == kos::process::UserProcessContext::TcpWebServer) {
                    result = ServerTcp(op, frame.ebx, frame.ecx, frame.edx, grant);
                    break;
                }
#endif
#ifdef KOS_USER_TCP_CLIENT
#ifdef KOS_USER_PORTCHECK
                // ipinfo (#444, #445): only an address its launcher chose, port 443
                if (grant.peer == kos::process::UserProcessContext::TcpIpinfo) {
                    result = !kos::process::AllowsIpinfoEndpoint(grant, frame.ebx, frame.ecx)
                        ? KOS_SC_E_ACCESS
                        : kos::net::tcp_ipv4::OpenMailboxIpinfo(grant.owner, frame.ebx, frame.edx, grant.uid);
                    break;
                }
                // KOs Browser (#171): ports 80 and 443 of public addresses
                if (grant.peer == kos::process::UserProcessContext::TcpBrowser) {
                    result = (frame.ecx != 80 && frame.ecx != 443) || !frame.ebx ? KOS_SC_E_ACCESS
                        : kos::net::tcp_ipv4::OpenMailboxBrowser(grant.owner, frame.ebx, frame.ecx, frame.edx, grant.uid);
                    break;
                }
#endif
                result = kos::net::tcp_ipv4::OpenMailboxPrivateClient(grant.owner, frame.ebx, frame.ecx,
                                                                    frame.edx, grant.uid);
#else
                result = kos::net::tcp_ipv4::OpenMailboxLoopback(grant.owner, frame.ebx, frame.ecx,
                                                               frame.edx, grant.uid);
#endif
                break;
            }
#endif
#if defined(KOS_USER_TCP_SERVER) && !defined(KOS_RING3_PASSIVE_TEST)
            // Only the web server role listens in the normal image (#615)
            case KOS_SC_TCP_LISTEN_IPV4: case KOS_SC_TCP_ACCEPT: {
                const auto grant = scheduler->GetUserNetworkGrant(op);
                result = grant.owner && grant.peer == kos::process::UserProcessContext::TcpWebServer
                    ? ServerTcp(op, frame.ebx, frame.ecx, frame.edx, grant) : KOS_SC_E_ACCESS;
                break;
            }
#endif
#ifdef KOS_RING3_TCP_TEST
#ifdef KOS_RING3_PASSIVE_TEST
            case KOS_SC_TCP_LISTEN_IPV4: case KOS_SC_TCP_ACCEPT:
#if !defined(KOS_USER_TCP_LOCAL) && !defined(KOS_USER_TCP_E1000) && !defined(KOS_USER_TCP_CLIENT)
            case KOS_SC_TEST_TCP_LISTEN: case KOS_SC_TEST_TCP_ACCEPT:
#endif
#endif
#if defined(KOS_RING3_PASSIVE_TEST) || defined(KOS_USER_TCP_CLIENT)
            case KOS_SC_TCP_WRITE: case KOS_SC_TCP_READ: case KOS_SC_TCP_POLL:
            case KOS_SC_TCP_CLOSE: case KOS_SC_TCP_CANCEL:
#endif
#if !defined(KOS_USER_TCP_LOCAL) && !defined(KOS_USER_TCP_E1000) && !defined(KOS_USER_TCP_CLIENT)
            case KOS_SC_TEST_TCP_OPEN: case KOS_SC_TEST_TCP_READ:
            case KOS_SC_TEST_TCP_WRITE: case KOS_SC_TEST_TCP_POLL:
            case KOS_SC_TEST_TCP_CLOSE: case KOS_SC_TEST_TCP_CANCEL:
#endif
            {
                namespace tcp = kos::net::tcp_ipv4;
                using Mailbox = kos::net::UserTcpMailbox;
                static_assert(Mailbox::MaxBytes == KOS_TEST_TCP_MAX_BYTES, "mailbox cap");
                const auto grant = scheduler->GetUserNetworkGrant(op);
                const auto owner = grant.owner;
                if (!owner) { result = KOS_SC_E_ACCESS; break; }
#ifdef KOS_USER_TCP_SERVER
                if (grant.peer == kos::process::UserProcessContext::TcpWebServer) {
                    result = ServerTcp(op, frame.ebx, frame.ecx, frame.edx, grant);
                    break;
                }
#endif
#ifdef KOS_USER_PORTCHECK
                if (op == KOS_SC_TCP_READ && frame.edx > 96u &&
                    grant.peer != kos::process::UserProcessContext::TcpIpinfo &&
                    grant.peer != kos::process::UserProcessContext::TcpBrowser) { result = KOS_SC_E_ARGUMENT; break; }
#endif
                auto operation = op;
#if defined(KOS_RING3_PASSIVE_TEST) || defined(KOS_USER_TCP_CLIENT)
                switch (op) {
                    case KOS_SC_TCP_WRITE:  operation = KOS_SC_TEST_TCP_WRITE; break;
                    case KOS_SC_TCP_READ:   operation = KOS_SC_TEST_TCP_READ; break;
                    case KOS_SC_TCP_POLL:   operation = KOS_SC_TEST_TCP_POLL; break;
                    case KOS_SC_TCP_CLOSE:  operation = KOS_SC_TEST_TCP_CLOSE; break;
                    case KOS_SC_TCP_CANCEL: operation = KOS_SC_TEST_TCP_CANCEL; break;
                    default: break;
                }
#endif
#ifdef KOS_RING3_PASSIVE_TEST
                const bool listen = operation == KOS_SC_TCP_LISTEN_IPV4 || operation == KOS_SC_TEST_TCP_LISTEN;
                const bool accept = operation == KOS_SC_TCP_ACCEPT || operation == KOS_SC_TEST_TCP_ACCEPT;
                if (listen) {
                    const bool legacy_listen = operation == KOS_SC_TEST_TCP_LISTEN;
                    if ((legacy_listen && frame.ebx) || frame.ecx || frame.edx) {
                        result = KOS_SC_E_ARGUMENT; break;
                    }
                    result = tcp::OpenMailboxListener(owner, grant.uid, legacy_listen ? tcp::FixturePassivePort : frame.ebx);
                } else if (accept) {
                    if (frame.ecx < 100 || frame.ecx > 5000 || frame.edx) {
                        result = KOS_SC_E_ARGUMENT; break;
                    }
                    Mailbox::Command cmd{};
                    cmd.op = Mailbox::Op::Accept;
                    cmd.timeout_ms = uint16_t(frame.ecx);
                    result = tcp::SubmitMailbox(owner, frame.ebx, cmd) ? KOS_SC_OK : KOS_SC_E_HANDLE;
                } else if (operation == KOS_SC_TEST_TCP_OPEN) {
                    result = KOS_SC_E_ACCESS; break;
#else
                if (operation == KOS_SC_TEST_TCP_OPEN) {
#endif
#if defined(KOS_USER_TCP_CLIENT)
                    result = KOS_SC_E_ACCESS; break;
#elif !defined(KOS_RING3_PASSIVE_TEST)
                    if (frame.ebx < 100 || frame.ebx > 5000 || frame.ecx || frame.edx) {
                        result = KOS_SC_E_ARGUMENT; break;
                    }
                    const auto h = tcp::OpenMailboxPeer(owner, grant.peer, uint16_t(frame.ebx), grant.uid);
                    result = h ? int32_t(h) : KOS_SC_E_CAPACITY;
#endif
                } else if (operation == KOS_SC_TEST_TCP_POLL) {
                    if (frame.edx != sizeof(kos_user_tcp_result_t)) {
                        result = KOS_SC_E_ARGUMENT; break;
                    }
                    Mailbox::Reply reply{};
                    uint32_t ticket{};
                    result = tcp::PollUserMailbox(owner, frame.ebx, reply, ticket);
                    if (result != KOS_SC_OK) break;
                    kos_user_tcp_result_t out{};
                    out.result = reply.result;
                    out.count = reply.count;
                    for (uint32_t i = 0; i < out.count; ++i) out.bytes[i] = reply.bytes[i];
                    if (uaccess::CopyToUser(frame.ecx, &out, sizeof(out), sizeof(out)) != uaccess::Result::Ok) {
                        result = KOS_SC_E_ADDRESS; break;
                    }
                    if (!tcp::AcknowledgeMailbox(owner, frame.ebx, ticket)) result = KOS_SC_E_CANCELLED;
                } else if (operation == KOS_SC_TEST_TCP_CANCEL) {
                    result = frame.ecx || frame.edx ? KOS_SC_E_ARGUMENT :
                        tcp::CancelMailbox(owner, frame.ebx) ? KOS_SC_OK : KOS_SC_E_HANDLE;
                } else {
                    Mailbox::Command cmd{};
                    if (operation == KOS_SC_TEST_TCP_CLOSE) {
                        if (frame.ecx || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                        cmd.op = Mailbox::Op::Close;
                    } else {
                        if (!frame.edx || frame.edx > KOS_USER_TCP_MAX_BYTES ||
                            (operation == KOS_SC_TEST_TCP_READ && frame.ecx &&
                             (frame.ecx < Mailbox::MinReadTimeoutMs || frame.ecx > Mailbox::MaxReadTimeoutMs))) {
                            result = KOS_SC_E_ARGUMENT; break;
                        }
                        cmd.count = uint16_t(frame.edx);
                        cmd.op = operation == KOS_SC_TEST_TCP_READ ? Mailbox::Op::Read : Mailbox::Op::Write;
                        if (cmd.op == Mailbox::Op::Read) cmd.timeout_ms = uint16_t(frame.ecx);
                        if (cmd.op == Mailbox::Op::Write &&
                            uaccess::CopyFromUser(cmd.bytes, sizeof(cmd.bytes), frame.ecx, cmd.count) != uaccess::Result::Ok) {
                            result = KOS_SC_E_ADDRESS; break;
                        }
                    }
                    result = tcp::SubmitMailbox(owner, frame.ebx, cmd) ? KOS_SC_OK : KOS_SC_E_HANDLE;
                }
                break;
            }
#endif
            case KOS_SC_GPU_COMPUTE: {
                if(frame.edx==KOS_GPU_COMPUTE_SUBMIT) {
                    if(frame.ecx!=sizeof(kos_gpu_compute_request_t)){result=KOS_SC_E_ARGUMENT;break;}
                    kos_gpu_compute_request_t req{};
                    if(uaccess::CopyFromUser(&req,sizeof(req),frame.ebx,frame.ecx)!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                    result=kos_gpu_compute_valid(&req)?scheduler->SubmitGpuCompute(req):KOS_SC_E_ARGUMENT;
                } else if(frame.edx==KOS_GPU_COMPUTE_POLL) {
                    if(frame.ecx!=sizeof(kos_gpu_compute_reply_t)){result=KOS_SC_E_ARGUMENT;break;}
                    if(uaccess::CheckWritable(frame.ebx,frame.ecx)!=uaccess::Result::Ok){result=KOS_SC_E_ADDRESS;break;}
                    kos_gpu_compute_reply_t reply{};
                    result=scheduler->PollGpuCompute(reply);
                    if(result==KOS_SC_OK && uaccess::CopyToUser(frame.ebx,&reply,sizeof(reply),frame.ecx)!=uaccess::Result::Ok)
                        result=KOS_SC_E_ADDRESS;
                } else result=KOS_SC_E_ARGUMENT;
                break;
            }
            case KOS_SC_GPU_REPORT: {
                if (frame.ecx != sizeof(kos_gpu_report_t) || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                auto* report = static_cast<kos_gpu_report_t*>(kos::memory::Heap::Alloc(sizeof(kos_gpu_report_t)));
                if (!report) { result = KOS_SC_E_MEMORY; break; }
                if (!scheduler->ReadUserGpuReport(report)) result = KOS_SC_E_ACCESS;
                else result = uaccess::CopyToUser(frame.ebx, report, sizeof(*report), sizeof(*report)) ==
                              uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                kos::memory::Heap::Free(report);
                break;
            }
            case KOS_SC_IPINFO_REPORT: {
                if (frame.ecx != sizeof(kos_ipinfo_t) || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                auto* report = static_cast<kos_ipinfo_t*>(kos::memory::Heap::Alloc(sizeof(kos_ipinfo_t)));
                if (!report) { result = KOS_SC_E_MEMORY; break; }
                if (!scheduler->ReadUserIpinfo(report)) {
                    result = KOS_SC_E_ACCESS;
                } else {
                    // Larger than one copy (uaccess::kMaxCopy): in parts
                    const auto* bytes = reinterpret_cast<const uint8_t*>(report);
                    result = KOS_SC_OK;
                    for (uint32_t done = 0; done < sizeof(*report) && result == KOS_SC_OK;) {
                        const uint32_t part = sizeof(*report) - done < uaccess::kMaxCopy
                            ? sizeof(*report) - done : uaccess::kMaxCopy;
                        if (uaccess::CopyToUser(frame.ebx + done, bytes + done, part, part) != uaccess::Result::Ok)
                            result = KOS_SC_E_ADDRESS;
                        done += part;
                    }
                }
                kos::memory::Heap::Free(report);
                break;
            }
            case KOS_SC_MAC_STATUS: {
                kos_user_mac_status_t info{sizeof(info), {}, {}};
                if (frame.ecx != sizeof(info) || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                if (!scheduler->CanReadUserMacStatus()) { result = KOS_SC_E_ACCESS; break; }
                if (smp::CurrentCpu() != 0) { result = KOS_SC_E_UNSUPPORTED; break; }
                if (!kos_nic_get_mac(info.active) || !kos_nic_get_original_mac(info.original)) {
                    result = KOS_SC_E_UNAVAILABLE;
                    break;
                }
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
#ifdef KOS_USER_DNS
            case KOS_SC_DNS_START: case KOS_SC_DNS_POLL: case KOS_SC_DNS_CLOSE:
            case KOS_SC_DNS_TAKE: {
#ifdef KOS_USER_DNS_PRIVATE
                if (op == KOS_SC_DNS_POLL) { result = KOS_SC_E_OPERATION; break; }
#endif
                // Deny ungranted DNS consistently on every CPU. Only an authorized
                // request may reach the CPU0-only resolver and its arguments.
                const auto owner = scheduler->GetUserNetworkGrant(op).owner;
                if (!owner) { result = KOS_SC_E_ACCESS; break; }
                if (smp::CurrentCpu() != 0) { result = KOS_SC_E_UNSUPPORTED; break; }
                if (op == KOS_SC_DNS_START) {
                    char name[KOS_SC_DNS_MAX_NAME];
                    if (!frame.ecx || frame.ecx > sizeof(name)) { result = KOS_SC_E_ARGUMENT; break; }
                    if (uaccess::CopyFromUser(name, sizeof(name), frame.ebx, frame.ecx) != uaccess::Result::Ok) {
                        result = KOS_SC_E_ADDRESS;
                        break;
                    }
                    result = kos::net::stack::StartUserDns(owner, name, frame.ecx, frame.edx);
                } else if (op == KOS_SC_DNS_CLOSE) {
                    result = (frame.ecx || frame.edx) ? KOS_SC_E_ARGUMENT
                        : kos::net::stack::CloseUserDns(owner, frame.ebx);
                } else if (op == KOS_SC_DNS_TAKE) {
                    kos_user_dns_result_t out{};
                    if (frame.edx != sizeof(out)) { result = KOS_SC_E_ARGUMENT; break; }
                    if (uaccess::CheckWritable(frame.ecx, sizeof(out)) != uaccess::Result::Ok) {
                        result = KOS_SC_E_ADDRESS;
                        break;
                    }
                    out.status = kos::net::stack::PollUserDns(owner, frame.ebx, out.ipv4);
                    if (out.status == KOS_SC_E_AGAIN || out.status == KOS_SC_E_HANDLE) {
                        result = out.status;
                        break;
                    }
                    if (uaccess::CopyToUser(frame.ecx, &out, sizeof(out), sizeof(out)) != uaccess::Result::Ok) {
                        result = KOS_SC_E_ADDRESS;
                        break;
                    }
                    // DNS user syscalls run on CPU0 and the owner is the
                    // current task. Retire only after copying the result.
                    result = kos::net::stack::CloseUserDns(owner, frame.ebx);
                } else {
                    if (frame.edx || frame.ecx == 0) { result = KOS_SC_E_ARGUMENT; break; }
                    uint32_t address;
                    if (uaccess::CheckWritable(frame.ecx, sizeof(address)) != uaccess::Result::Ok) {
                        result = KOS_SC_E_ADDRESS;
                        break;
                    }
                    result = kos::net::stack::PollUserDns(owner, frame.ebx, address);
                    if (result == KOS_SC_OK &&
                        uaccess::CopyToUser(frame.ecx, &address, sizeof(address), sizeof(address)) != uaccess::Result::Ok)
                        result = KOS_SC_E_ADDRESS;
                }
                break;
            }
#endif
            case KOS_SC_NET_INFO: {
                if (frame.ecx != sizeof(kos_user_net_info_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                if (kos::arch::x86::smp::CurrentCpu() != 0) {
                    result = KOS_SC_E_UNSUPPORTED;
                    break;
                }
                const auto local = kos::net::stack::ReadLocalInfo();
                kos_user_net_info_t info{};
                info.size = sizeof(info);
                info.flags = (local.adapter ? KOS_USER_NET_ADAPTER : 0u) |
                             (local.ip ? KOS_USER_NET_IPV4 : 0u);
                info.ip = local.ip;
                info.mask = local.mask;
                info.gateway = local.gateway;
                info.dns = local.dns;
                for (uint32_t i = 0; i < sizeof(info.mac); ++i) info.mac[i] = local.mac[i];
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_CPU_SAMPLE: {
                if (frame.ecx != sizeof(kos_cpu_sample_t)) { result = KOS_SC_E_ARGUMENT; break; }
                if (uaccess::CheckWritable(frame.ebx, sizeof(kos_cpu_sample_t)) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS; break;
                }
                process::telemetry::Sample sample{};
                uint32_t have = 0;
                if (!process::telemetry::Read(frame.edx, sample, have)) {
                    result = have ? KOS_SC_E_NOT_FOUND : KOS_SC_E_AGAIN;
                    break;
                }
                const auto public_sample = kos::lib::MakeCpuSample(sample, have);
                result = uaccess::CopyToUser(frame.ebx, &public_sample, sizeof(public_sample), sizeof(public_sample)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_SCHED_STATS: {
                // Counts only (#320): no task IDs, names or controls
                if (frame.ecx != sizeof(kos_sched_stats_t) || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                if (uaccess::CheckWritable(frame.ebx, sizeof(kos_sched_stats_t)) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS; break;
                }
                kos_sched_stats_t stats;
                scheduler->ReadSchedStats(stats);
                result = uaccess::CopyToUser(frame.ebx, &stats, sizeof(stats), sizeof(stats)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_CPU_LOAD_STEP:
                result = frame.ecx || frame.edx ? KOS_SC_E_ARGUMENT : scheduler->CpuLoadStep(frame.ebx);
                break;
            case KOS_SC_CPU_ADMIN:
                // No arguments, pointers or changes from an IRQ. The
                // authenticated waiting launcher applies the exact grant
                // after a successful, reaped child exit.
                result = !no_args ? KOS_SC_E_ARGUMENT :
                    scheduler->SubmitCpuAdminGrant() ? KOS_SC_OK : KOS_SC_E_ACCESS;
                break;
            case KOS_SC_CPU_RECORD:
                if (frame.ebx > KOS_CPU_RECORD_MAX_S || frame.ecx || frame.edx)
                    result = KOS_SC_E_ARGUMENT;
                else if (kos::arch::x86::smp::CurrentCpu() != 0 ||
                         !scheduler->ConsumeCpuRecordGrant(frame.ebx)) result = KOS_SC_E_ACCESS;
                else {
                    process::telemetry::Stream(frame.ebx);
                    result = KOS_SC_OK;
                }
                break;
            case KOS_SC_E1000_STATS: {
                if (frame.ecx != sizeof(kos_e1000_stats_t)) {
                    result = KOS_SC_E_ARGUMENT; break;
                }
                if (frame.edx != KOS_E1000_STATS_VERSION) {
                    result = KOS_SC_E_VERSION; break;
                }
                if (uaccess::CheckWritable(frame.ebx, sizeof(kos_e1000_stats_t)) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS; break;
                }
                using namespace kos::drivers::net::e1000;
                E1000Driver::Health h{};
                E1000Driver::TxStats tx{};
                E1000Driver::RxStats rx{};
                const bool active = ReadCounters(h, tx, rx);
                const auto info = kos::lib::MakeE1000Stats(active, h, tx, rx);
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_PROCESS_CONTROL:
                result = frame.edx ? KOS_SC_E_ARGUMENT : scheduler->ControlUserWithGrant(frame.ebx, frame.ecx);
                break;
            case KOS_SC_PROC_CANCEL:
                result = frame.ecx || frame.edx ? KOS_SC_E_ARGUMENT : scheduler->CancelUserWithGrant(frame.ebx);
                break;
            case KOS_SC_UPTIME: {
                // microseconds since boot as 64 bits at ebx (ecx = 8), or
                // just the milliseconds in eax with ebx = ecx = 0
                if (frame.edx || (frame.ebx ? frame.ecx != sizeof(uint64_t) : frame.ecx != 0)) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                const uint64_t us = kos::net::stack::NowUs();
                result = static_cast<int32_t>(static_cast<uint32_t>(us / 1000u) & 0x7FFFFFFFu);
                if (frame.ebx && uaccess::CopyToUser(frame.ebx, &us, sizeof(us), sizeof(us)) != uaccess::Result::Ok)
                    result = KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_HARDWARE_INFO: {
                using Pci = hardware::pci::PeripheralComponentIntercontroller;
                if (frame.ecx != sizeof(kos_user_hardware_info_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                const kos_user_hardware_info_t info{sizeof(info), smp::OnlineCount(), Pci::InventoryCount(),
                    Pci::InventoryTruncated() ? KOS_USER_PCI_TRUNCATED : 0u};
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_PCI_ENTRY: {
                if (frame.ecx != sizeof(kos_user_pci_entry_t)) { result = KOS_SC_E_ARGUMENT; break; }
                kos_user_pci_entry_t info{};
                if (!hardware::pci::PeripheralComponentIntercontroller::InventoryEntry(frame.edx, info)) {
                    result = KOS_SC_E_NOT_FOUND;
                    break;
                }
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_HW_INVENTORY: {
                // One record in, the same record out (#333). Whether identifiers
                // may be copied is decided here from the calling process: UID 0
                // and an explicit KOS_HW_WANT_IDENTIFIERS, never the request alone.
                if (frame.ecx != sizeof(kos_hw_record_t) || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                kos_hw_record_t record;
                if (uaccess::CopyFromUser(&record, sizeof(record), frame.ebx, sizeof(record)) != uaccess::Result::Ok) {
                    result = KOS_SC_E_ADDRESS; break;
                }
                kos_user_identity_t identity{};
                const bool administrator = scheduler->GetCurrentUserIdentity(identity) && identity.uid == 0;
                result = kos::hwinfo::QueryInventory(record, administrator);
                if (result == KOS_SC_OK &&
                    uaccess::CopyToUser(frame.ebx, &record, sizeof(record), sizeof(record)) != uaccess::Result::Ok)
                    result = KOS_SC_E_ADDRESS;
                // The stack copy may hold identifiers: clear it before returning.
                volatile uint8_t* wipe = reinterpret_cast<volatile uint8_t*>(&record);
                for (uint32_t i = 0; i < sizeof(record); ++i) wipe[i] = 0;
                break;
            }
            case KOS_SC_ENTROPY:
#ifdef KOS_ENTROPY_TEST
            case KOS_SC_TEST_ENTROPY:
#endif
            {
                if (!frame.ecx || frame.ecx > KOS_SC_ENTROPY_MAX ||
                    (op == KOS_SC_ENTROPY && frame.edx)) { result = KOS_SC_E_ARGUMENT; break; }
                uint8_t seed[KOS_SC_ENTROPY_MAX]{};
#ifdef KOS_ENTROPY_TEST
                if (op == KOS_SC_TEST_ENTROPY)
                    result = kernel::entropy::ReadTestFixture(seed, frame.ecx, frame.edx);
                else
#endif
                    result = kernel::entropy::ReadSeed(seed, frame.ecx);
                if (result == KOS_SC_OK && uaccess::CopyToUser(frame.ebx, seed, sizeof(seed), frame.ecx) !=
                    uaccess::Result::Ok) result = KOS_SC_E_ADDRESS;
                kernel::entropy::Wipe(seed, sizeof(seed));
                break;
            }
            case KOS_SC_RTC_INFO: {
                if (frame.ecx != sizeof(kos_user_rtc_info_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                hardware::rtc::DateTime time{};
                if (!hardware::rtc::RTC::TryRead(time)) { result = KOS_SC_E_AGAIN; break; }
                const kos_user_rtc_info_t info{sizeof(info), time.year, time.month, time.day,
                                                time.hour, time.minute, time.second, 0};
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_TRUSTED_UTC: {
                if (frame.ecx != sizeof(kos_user_utc_info_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                const auto utc = kos::kernel::utc::Snapshot();
                result = uaccess::CopyToUser(frame.ebx, &utc, sizeof(utc), sizeof(utc)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_MEMORY_INFO: {
                if (frame.ecx != sizeof(kos_user_memory_info_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                kos_user_memory_info_t info{};
                info.size = sizeof(info);
                info.page_bytes = 4096;
                info.total_frames = memory::PMM::TotalFrames();
                info.free_frames = memory::PMM::FreeFrames();
                if (!memory::Heap::TrySnapshot(info.heap_bytes, info.heap_used)) {
                    result = KOS_SC_E_AGAIN;
                    break;
                }
                if (!info.total_frames || info.free_frames > info.total_frames ||
                    info.heap_used > info.heap_bytes) { result = KOS_SC_E_UNAVAILABLE; break; }
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_TOP_PANEL:
                result = TopPanel(*scheduler, frame.ebx, frame.ecx, frame.edx);
                break;
            case KOS_SC_PROCESS_LIST: {
                if (frame.ecx != sizeof(kos_user_monitor_info_t) || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                kos_user_monitor_info_t info{};
                if (!scheduler->GetOwnedProcessSnapshot(info)) { result = KOS_SC_E_ACCESS; break; }
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                         uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_SLEEP_TICKS: {
                if (!frame.ebx || frame.ebx > KOS_USER_SLEEP_MAX || frame.ecx || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                frame.eax = KOS_SC_OK;
                if (const auto next = scheduler->OnUserSleep(esp, frame.ebx)) return next;
                result = KOS_SC_E_AGAIN;
                break;
            }
            case KOS_SC_ACCOUNT_ADMIN: {
                kos_account_request_t request{};
                if(frame.ecx!=sizeof(request)||frame.edx){result=KOS_SC_E_ARGUMENT;break;}
                if(uaccess::CopyFromUser(&request,sizeof(request),frame.ebx,sizeof(request))!=uaccess::Result::Ok)
                    result=KOS_SC_E_ADDRESS;
                else result=scheduler->SubmitAccountAdmin(request);
                kos_account_wipe(&request,sizeof(request));
                break;
            }
            case KOS_SC_SELF_IDENTITY: {
                if (frame.ecx != KOS_SC_IDENTITY_SIZE || frame.edx) { result = KOS_SC_E_ARGUMENT; break; }
                kos_user_identity_t identity{};
                if (!scheduler->GetCurrentUserIdentity(identity)) { result = KOS_SC_E_ACCESS; break; }
                result = uaccess::CopyToUser(frame.ebx, &identity, sizeof(identity), sizeof(identity)) ==
                             uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_PROCESS_INFO: {
                if (frame.ecx != KOS_SC_PROCESS_INFO_SIZE || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                kos_user_process_info_t info{};
                if (!scheduler->GetCurrentUserProcessInfo(info)) { result = KOS_SC_E_CONTEXT; break; }
                result = uaccess::CopyToUser(frame.ebx, &info, sizeof(info), sizeof(info)) ==
                             uaccess::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
                break;
            }
            case KOS_SC_EXIT:
                if (frame.ebx > 255 || frame.ecx || frame.edx) {
                    result = KOS_SC_E_ARGUMENT;
                    break;
                }
                if (const auto next = scheduler->OnUserExit(esp, static_cast<uint8_t>(frame.ebx)))
                    return next;
                result = KOS_SC_E_CONTEXT;
                break;
            default:
                result = KOS_SC_E_OPERATION;
                break;
        }
    }
    frame.eax = static_cast<uint32_t>(result);
    return esp;
}
}
