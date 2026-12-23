#include <ui/kcc_project_bridge.hpp>
// Syscall table initialization for kernel
// This sets up function pointers at a fixed address so apps can call kernel functions.
// The layout must match KernelSyscallTable in syscall_app_stubs.cpp: only append.

#include <lib/syscalls.hpp>
#include <kernel/boot_options.hpp>
#include <lib/libc/proc.h>
#include <kos/gfx.h>
#include <kos/gfx3d.h>
#include <drivers/gpu/virtio_gpu.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <kos/audio.h>
#include <kos/mac.h>
#include <audio/audio_kernel.hpp>
#include <net/netstack.hpp>
#include <net/mac_command.hpp>
#include <ui/route_map.hpp>
#include <ui/app_gfx.hpp>
#include <console/logger.hpp>
#include <drivers/net/e1000/e1000_poll.h>
#include <process/scheduler.hpp>
#include <services/user_service.hpp>
#include <process/thread_manager.hpp>
#include <graphics/terminal.hpp>
#include <graphics/framebuffer.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <lib/elfloader.hpp>
#include <process/cpu0.hpp>

#define SYSCALL_TABLE_ADDR 0x00100000

struct KernelSyscallTable {
    int (*get_net_config)(kos::sys::NetConfig* config);
    int (*get_mac_address)(kos::common::uint8_t mac[6]);
    int (*send_ethernet_frame)(const kos::common::uint8_t* frame, kos::common::uint32_t len);
    void (*rx_poll)(void);
    int (*dns_resolve)(const char* hostname, char* ip_out, int ip_out_size);
    int32_t (*net_ping)(uint32_t dst_ip, uint16_t ident, uint16_t seq, uint8_t ttl,
                        uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);
    int32_t (*net_resolve)(const char* name, uint32_t* ip_out);
    uint32_t (*uptime_us)(void);
    uint32_t (*uptime_ms)(void);
    int32_t (*net_geo)(uint32_t ip, kos_geo_t* out);
    int32_t (*routemap_open)(const char* host, uint32_t dst_ip);
    int32_t (*routemap_hop)(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo);
    int32_t (*routemap_done)(int32_t reached);
    int32_t (*net_probe_udp)(uint32_t dst_ip, uint16_t sport, uint16_t dport, uint8_t ttl,
                             uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);
    int32_t (*proc_list)(kos_proc_t* out, int32_t max);
    int32_t (*proc_control)(uint32_t tid, int32_t op, int32_t arg);
    void (*sleep_ms)(uint32_t ms);
    void (*term_size)(uint32_t* cols, uint32_t* rows);
    void (*term_screen)(const uint16_t* cells, uint32_t cols, uint32_t rows);
    int32_t (*cpu_count)(void);
    int32_t (*cpu_stats)(kos_cpu_t* out, int32_t max);
    uint32_t (*thread_create)(kos_thread_fn fn, void* arg, int32_t cpu);
    int32_t (*thread_join)(uint32_t tid);
    // Graphics API for programs (<kos/gfx.h>)
    int32_t (*gfx_open)(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out);
    int32_t (*gfx_present)(kos_gfx_window_t window, const kos_gfx_surface_t* surface);
    int32_t (*gfx_next_event)(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms);
    int32_t (*gfx_close)(kos_gfx_window_t window);
    // 3D renderer (<kos/gfx3d.h>): the copy of libgfx3d built into the kernel,
    // for programs that cannot link it themselves (kcc programs). It runs in
    // the caller's thread on the caller's memory, like a linked library.
    int32_t (*g3d_init)(kos_g3d_context_t* ctx, const kos_g3d_target_t* target, uint32_t* depth, uint32_t depth_bytes);
    void (*g3d_destroy)(kos_g3d_context_t* ctx);
    int32_t (*g3d_clear)(kos_g3d_context_t* ctx, uint32_t flags, uint32_t color);
    int32_t (*g3d_set_model)(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
    int32_t (*g3d_set_view)(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
    int32_t (*g3d_set_projection)(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
    int32_t (*g3d_set_cull)(kos_g3d_context_t* ctx, uint32_t mode);
    int32_t (*g3d_set_texture)(kos_g3d_context_t* ctx, const kos_g3d_texture_t* tex);
    int32_t (*g3d_draw_triangles)(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t count);
    int32_t (*g3d_draw_indexed)(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t vertex_count,
                                const uint16_t* indices, uint32_t index_count);
    int32_t (*g3d_surface)(const kos_g3d_context_t* ctx, kos_gfx_surface_t* out);
    void (*g3d_mat4_identity)(kos_g3d_mat4_t* out);
    void (*g3d_mat4_mul)(kos_g3d_mat4_t* out, const kos_g3d_mat4_t* a, const kos_g3d_mat4_t* b);
    void (*g3d_mat4_translate)(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z);
    void (*g3d_mat4_scale)(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z);
    void (*g3d_mat4_rotate_x)(kos_g3d_mat4_t* out, int32_t angle);
    void (*g3d_mat4_rotate_y)(kos_g3d_mat4_t* out, int32_t angle);
    void (*g3d_mat4_rotate_z)(kos_g3d_mat4_t* out, int32_t angle);
    int32_t (*g3d_mat4_perspective)(kos_g3d_mat4_t* out, int32_t fov_y, kos_fx aspect, kos_fx near_z, kos_fx far_z);
    void (*g3d_mat4_look_at)(kos_g3d_mat4_t* out, const kos_g3d_vec3_t* eye, const kos_g3d_vec3_t* target,
                             const kos_g3d_vec3_t* up);
    kos_fx (*g3d_sin)(int32_t angle);
    kos_fx (*g3d_cos)(int32_t angle);
    // Audio API for programs (<kos/audio.h>, #34)
    int32_t (*audio_device_count)(void);
    int32_t (*audio_device_info)(uint32_t index, kos_audio_device_info_t* out);
    int32_t (*audio_open)(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out);
    int32_t (*audio_stream_info)(kos_audio_stream_t s, kos_audio_stream_info_t* out);
    int32_t (*audio_write)(kos_audio_stream_t s, const void* data, uint32_t frames, uint32_t timeout_ms);
    int32_t (*audio_status)(kos_audio_stream_t s, kos_audio_status_t* out);
    int32_t (*audio_wait)(kos_audio_stream_t s, uint32_t min_free, uint32_t timeout_ms);
    int32_t (*audio_drain)(kos_audio_stream_t s, uint32_t timeout_ms);
    int32_t (*audio_stop)(kos_audio_stream_t s);
    int32_t (*audio_close)(kos_audio_stream_t s);
    // Volume (<kos/audio.h> ABI 2, #35)
    int32_t (*audio_set_volume)(kos_audio_stream_t s, uint32_t volume, uint32_t muted);
    int32_t (*audio_get_volume)(kos_audio_stream_t s, uint32_t* volume, uint32_t* muted);
    int32_t (*audio_set_master_volume)(uint32_t device, uint32_t volume, uint32_t muted);
    int32_t (*audio_get_master_volume)(uint32_t device, uint32_t* volume, uint32_t* muted);
    // 3D backends (<kos/gfx3d.h> version 2, #44)
    int32_t (*g3d_init_ex)(kos_g3d_context_t* ctx, const kos_g3d_target_t* target, uint32_t* depth,
                           uint32_t depth_bytes, const kos_g3d_options_t* options, kos_g3d_backend_info_t* info);
    int32_t (*g3d_backend_info)(const kos_g3d_context_t* ctx, kos_g3d_backend_info_t* info);
    const char* (*g3d_reason_text)(uint32_t reason);
    int32_t (*mac_command)(uint32_t action);
    int32_t (*gpu_info)(kos_gpu_info_t* out);       // <kos/gpu.h>
    const struct g3d_device* (*g3d_system_device)(void);   // libgfx3d's 3D device (#51)
    int32_t (*kcc_project_create)(const kos_kcc_project_settings_t*, char*, char*);
    int32_t (*kcc_project_plan)(const char*, kos_kcc_project_plan_t*, char*);
    int32_t (*g3d_present)(kos_g3d_context_t* ctx, kos_gfx_window_t window);       // <kos/gfx3d.h> version 3 (#52)
    int32_t (*g3d_set_texture_mode)(kos_g3d_context_t* ctx, uint32_t mode);       // <kos/gfx3d.h> version 4
};

extern "C" {
    int kos_sys_syscall_get_net_config(kos::sys::NetConfig* config);
    int kos_sys_syscall_get_mac_address(kos::common::uint8_t mac[6]);
    int kos_sys_syscall_send_ethernet_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len);
}

namespace {

using namespace kos::net;

// Legacy string-returning resolver kept for old binaries.
int kernel_dns_resolve(const char* hostname, char* ip_str_out, int ip_str_size) {
    if (!hostname || !ip_str_out || ip_str_size < 16) return -1;
    uint32_t ip = 0;
    if (!stack::Resolve(hostname, &ip, 3000)) return -1;
    stack::FormatIp(ip, ip_str_out);
    return 0;
}

int32_t kernel_net_resolve(const char* name, uint32_t* ip_out) {
    return stack::Resolve(name, ip_out, 3000) ? 0 : -1;
}

uint32_t kernel_uptime_us() { return (uint32_t)stack::NowUs(); }
uint32_t kernel_uptime_ms() { return (uint32_t)(stack::NowUs() / 1000u); }

int32_t kernel_routemap_open(const char* host, uint32_t dst_ip) {
    return kos::ui::routemap::Open(host, dst_ip) ? 0 : -1;
}
int32_t kernel_routemap_hop(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo) {
    kos::ui::routemap::AddHop(ttl, ip, rtt_us, status, geo);
    return 0;
}
int32_t kernel_routemap_done(int32_t reached) {
    kos::ui::routemap::Done(reached != 0);
    return 0;
}

// ---- threads (top)

struct IrqOff {
    uint32_t f;
    IrqOff() { asm volatile("pushf; pop %0; cli" : "=r"(f) :: "memory"); }
    ~IrqOff() { if (f & 0x200) asm volatile("sti" ::: "memory"); }
};

uint8_t proc_state(kos::process::TaskState st) {
    using namespace kos::process;
    switch (st) {
        case TASK_RUNNING:    return KOS_PROC_RUNNING;
        case TASK_READY:      return KOS_PROC_READY;
        case TASK_BLOCKED:    return KOS_PROC_BLOCKED;
        case TASK_SLEEPING:   return KOS_PROC_SLEEPING;
        case TASK_SUSPENDED:  return KOS_PROC_SUSPENDED;
        default:              return KOS_PROC_ZOMBIE;
    }
}

int32_t kernel_proc_list(kos_proc_t* out, int32_t max) {
    using namespace kos::process;
    if (!out || max <= 0 || !g_thread_manager) return 0;
    const uint32_t self = g_scheduler && g_scheduler->GetCurrentTask() ? g_scheduler->GetCurrentTask()->task_id : 0;
    int32_t n = g_scheduler ? (int32_t)g_scheduler->SnapshotUserProcesses(out, max) : 0;
    IrqOff g;   // the registry and the threads must not change while copied
    for (ThreadEntry* e = g_thread_manager->GetThreadRegistryHead(); e && n < max; e = e->next) {
        Thread* t = e->thread;
        if (!t) continue;
        kos_proc_t& p = out[n++];
        p.tid = t->task_id;
        p.pid = e->pid;
        p.parent = e->parent_id;
        p.runtime = t->GetTotalRuntime();
        p.stack_size = t->GetStackSize();
        p.disk_read_kb = (uint32_t)(e->disk_read_bytes >> 10);
        p.disk_write_kb = (uint32_t)(e->disk_write_bytes >> 10);
        p.state = (t->task_id == self) ? (uint8_t)KOS_PROC_RUNNING : proc_state(t->GetState());
        p.priority = (uint8_t)t->GetPriority();
        p.type = (uint8_t)e->type;
        p.flags = (uint8_t)((e->is_system ? KOS_PROC_F_SYSTEM : 0) | (t->task_id == self ? KOS_PROC_F_CURRENT : 0));
        const char* nm = t->GetName() ? t->GetName() : "";
        uint32_t i = 0;
        for (; nm[i] && i + 1 < sizeof(p.name); ++i) p.name[i] = nm[i];
        p.name[i] = 0;
        p.cpu = t->last_cpu;
        p.affinity = t->cpu_affinity;
        p.reserved[0] = p.reserved[1] = 0;
    }
    return n;
}

int32_t kernel_proc_control(uint32_t tid, int32_t op, int32_t arg) {
    using namespace kos::process;
    if (!g_thread_manager || !tid) return -2;
    if (g_scheduler) {
        const auto* users = kos::services::GetUserService();
        const auto* actor = users ? users->CurrentUser() : nullptr;
        const auto result = g_scheduler->ControlUserProcess(tid, actor != nullptr, actor ? actor->uid : 0, op);
        if (result != -2) return result;
    }
    if (!kos::kernel::LegacyExecutionEnabled()) return -1;
    ThreadEntry* e = g_thread_manager->GetThreadEntry(tid);
    if (!e || !e->thread) return -2;
    // Threads the system cannot live without, and the caller itself.
    const uint32_t self = SchedulerAPI::GetCurrentThreadId();
    Thread* mainT = g_thread_manager->GetMainThread();
    Thread* idleT = g_thread_manager->GetIdleThread();
    const bool vital = tid == self ||
                       (mainT && mainT->task_id == tid) || (idleT && idleT->task_id == tid) ||
                       e->type == THREAD_IDLE || e->type == THREAD_KEYBOARD || e->type == THREAD_TIMER;
    switch (op) {
        case KOS_PROC_OP_KILL:
            if (vital) return -1;
            return ThreadManagerAPI::TerminateThread(tid) ? 0 : -2;
        case KOS_PROC_OP_SUSPEND:
            if (vital) return -1;
            return SchedulerAPI::SuspendThread(tid) ? 0 : -2;
        case KOS_PROC_OP_RESUME:
            return SchedulerAPI::ResumeThread(tid) ? 0 : -2;
        case KOS_PROC_OP_PRIORITY:
            if (vital || arg < (int32_t)PRIORITY_HIGH || arg > (int32_t)PRIORITY_LOW) return -1;
            return SchedulerAPI::SetThreadPriority(tid, (ThreadPriority)arg) ? 0 : -2;
        default:
            return -2;
    }
}

void kernel_sleep_ms(uint32_t ms) { kos::process::SchedulerAPI::SleepThread(ms ? ms : 1); }

void kernel_term_size(uint32_t* cols, uint32_t* rows) {
    uint32_t c = 80, r = 25;
    if (kos::gfx::IsAvailable() && kos::gfx::Terminal::Current() != kos::gfx::Terminal::kNone)
        kos::gfx::Terminal::GetSize(c, r);
    if (cols) *cols = c;
    if (rows) *rows = r;
}

void kernel_term_screen(const uint16_t* cells, uint32_t cols, uint32_t rows) {
    if (!cells || !cols || !rows) return;
    if (kos::gfx::IsAvailable() && kos::gfx::Terminal::Current() != kos::gfx::Terminal::kNone) {
        kos::gfx::Terminal::Screen(cells, cols, rows);
        return;
    }
    // Text mode: straight into VGA text memory (80x25)
    volatile uint16_t* vga = (volatile uint16_t*)0xB8000;
    for (uint32_t r = 0; r < 25; ++r)
        for (uint32_t c = 0; c < 80; ++c)
            vga[r * 80 + c] = (r < rows && c < cols) ? cells[r * cols + c] : (uint16_t)0x0720;
}

// ---- Processors and application worker threads ----

namespace smp = kos::arch::x86::smp;

int32_t kernel_cpu_count() { return (int32_t)smp::OnlineCount(); }

int32_t kernel_cpu_stats(kos_cpu_t* out, int32_t max) {
    if (!out || max <= 0) return 0;
    int32_t n = (int32_t)smp::OnlineCount();
    if (n > max) n = max;
    for (int32_t i = 0; i < n; ++i) {
        const smp::PerCpu& c = smp::g_cpus[i];
        out[i].busy_ticks = c.busy_ticks;
        out[i].idle_ticks = c.idle_ticks;
        out[i].online = (uint8_t)c.online;
        out[i].apic_id = (uint8_t)c.apic_id;
        out[i].reserved[0] = out[i].reserved[1] = 0;
    }
    return n;
}

// Worker threads of the running programs, with the address space of the
// program that created them; ended when that program exits.
constexpr uint32_t kMaxWorkers = 128;
struct Worker { uint32_t tid; uint32_t pd; };
Worker s_workers[kMaxWorkers];
uint32_t s_worker_count = 0;
uint32_t s_worker_serial = 0;

uint32_t current_space() {
    using namespace kos::process;
    Thread* self = g_scheduler ? g_scheduler->GetCurrentTask() : nullptr;
    return self ? self->page_dir : 0;
}

void app_worker_entry() {
    using namespace kos::process;
    Thread* self = g_scheduler ? g_scheduler->GetCurrentTask() : nullptr;
    if (!self || !self->user_fn) return;
    ((kos_thread_fn)self->user_fn)(self->user_arg);
}

uint32_t kernel_thread_create(kos_thread_fn fn, void* arg, int32_t cpu) {
    using namespace kos::process;
    if (!fn || !g_thread_manager) return 0;
    {
        IrqOff g;
        if (s_worker_count >= kMaxWorkers) return 0;
    }
    if (cpu < 0) cpu = -1;
    if (cpu >= (int32_t)smp::OnlineCount()) return 0;
    char name[16] = "worker-";
    uint32_t serial = 1, i = 7;
    asm volatile("lock xaddl %0, %1" : "+r"(serial), "+m"(s_worker_serial) :: "memory", "cc");
    ++serial;
    char digits[10]; uint32_t nd = 0;
    do { digits[nd++] = (char)('0' + serial % 10); serial /= 10; } while (serial && nd < sizeof(digits));
    while (nd && i + 1 < sizeof(name)) name[i++] = digits[--nd];
    name[i] = 0;
    const uint32_t me = SchedulerAPI::GetCurrentThreadId();
    const uint32_t tid = g_thread_manager->CreateWorkerThread((void*)&app_worker_entry, 64 * 1024, PRIORITY_LOW,
                                                              name, (void*)fn, arg, cpu, me);
    if (!tid) return 0;
    // Its output and keys are those of the program's terminal
    const int32_t term = kos::gfx::Terminal::ThreadTerminal(me);
    if (term != kos::gfx::Terminal::kNone) kos::gfx::Terminal::BindThread(tid, term);
    IrqOff g;
    if (s_worker_count < kMaxWorkers) s_workers[s_worker_count++] = { tid, current_space() };
    return tid;
}

int32_t kernel_thread_join(uint32_t tid) {
    using namespace kos::process;
    if (!tid || !g_scheduler) return -1;
    const uint32_t pd = current_space();
    bool known = false;
    {
        IrqOff g;
        for (uint32_t i = 0; i < s_worker_count; ++i)
            if (s_workers[i].tid == tid && s_workers[i].pd == pd) { known = true; break; }
    }
    if (!known) return -1;
    while (g_scheduler->IsAlive(tid)) SchedulerAPI::SleepThread(5);
    IrqOff g;
    for (uint32_t i = 0; i < s_worker_count; ++i)
        if (s_workers[i].tid == tid) { s_workers[i] = s_workers[--s_worker_count]; break; }
    return 0;
}

// Ends the workers a program (address space `pd`) left running.
void kernel_app_exit_cleanup(uint32_t pd) {
    using namespace kos::process;
    if (!pd) return;
    kos::ui::appgfx::ProcessExit(pd);     // windows it left open
    kos::audio::ProcessExit(pd);          // audio streams it left open
    kos::drivers::gpu::gfx3d_device::ProcessExit(pd);   // 3D contexts it left open
    if (!g_scheduler) return;
    uint32_t mine[kMaxWorkers];
    uint32_t n = 0;
    {
        IrqOff g;
        for (uint32_t i = 0; i < s_worker_count;) {
            if (s_workers[i].pd == pd) { mine[n++] = s_workers[i].tid; s_workers[i] = s_workers[--s_worker_count]; }
            else ++i;
        }
    }
    for (uint32_t i = 0; i < n; ++i)
        if (g_scheduler->IsAlive(mine[i])) SchedulerAPI::KillThread(mine[i]);
    for (uint32_t i = 0; i < n; ++i)
        for (int t = 0; t < 200 && g_scheduler->IsAlive(mine[i]); ++t) SchedulerAPI::SleepThread(5);
}

} // namespace

// The same thread and CPU data for kernel code (the desktop's process monitor)
extern "C" int32_t kos_kernel_proc_list(kos_proc_t* out, int32_t max) { return kernel_proc_list(out, max); }
extern "C" int32_t kos_kernel_proc_control(uint32_t tid, int32_t op, int32_t arg) { return kernel_proc_control(tid, op, arg); }
extern "C" int32_t kos_kernel_cpu_stats(kos_cpu_t* out, int32_t max) { return kernel_cpu_stats(out, max); }

namespace kos {
namespace sys {

void InitializeSyscallTable() {
    static_assert(sizeof(KernelSyscallTable) <= 0x400, "syscall table outgrew its reserved area (linker.ld)");
    KernelSyscallTable* table = (KernelSyscallTable*)SYSCALL_TABLE_ADDR;
    using kos::process::OnCpu0;
    // Programs run on any CPU. Entries wrapped in OnCpu0 use kernel code
    // that is only safe on CPU 0 (see process/cpu0.hpp); the others (clock,
    // sleep, CPU statistics, the graphics API under its spinlock, the 3D
    // renderer working on the caller's memory) run where the caller is.
    table->get_net_config = OnCpu0<&kos_sys_syscall_get_net_config>::Call;
    table->get_mac_address = OnCpu0<&kos_sys_syscall_get_mac_address>::Call;
    table->send_ethernet_frame = OnCpu0<&kos_sys_syscall_send_ethernet_frame>::Call;
    table->rx_poll = OnCpu0<&e1000_rx_poll>::Call;
    table->dns_resolve = OnCpu0<&kernel_dns_resolve>::Call;
    table->net_ping = OnCpu0<&net::stack::Ping>::Call;
    table->net_resolve = OnCpu0<&kernel_net_resolve>::Call;
    table->uptime_us = kernel_uptime_us;
    table->uptime_ms = kernel_uptime_ms;
    table->net_geo = OnCpu0<&net::stack::GeoLookup>::Call;
    table->routemap_open = OnCpu0<&kernel_routemap_open>::Call;
    table->routemap_hop = OnCpu0<&kernel_routemap_hop>::Call;
    table->routemap_done = OnCpu0<&kernel_routemap_done>::Call;
    table->net_probe_udp = OnCpu0<&net::stack::ProbeUdp>::Call;
    table->proc_list = OnCpu0<&kernel_proc_list>::Call;
    table->proc_control = OnCpu0<&kernel_proc_control>::Call;
    table->sleep_ms = kernel_sleep_ms;
    table->term_size = OnCpu0<&kernel_term_size>::Call;
    table->term_screen = OnCpu0<&kernel_term_screen>::Call;
    table->cpu_count = kernel_cpu_count;
    table->cpu_stats = kernel_cpu_stats;
    table->thread_create = OnCpu0<&kernel_thread_create>::Call;
    table->thread_join = OnCpu0<&kernel_thread_join>::Call;
    table->gfx_open = kos::ui::appgfx::Open;
    table->gfx_present = kos::ui::appgfx::Present;
    table->gfx_next_event = kos::ui::appgfx::NextEvent;
    table->gfx_close = kos::ui::appgfx::Close;
    table->g3d_init = kos_g3d_init;
    table->g3d_destroy = kos_g3d_destroy;
    table->g3d_clear = kos_g3d_clear;
    table->g3d_set_model = kos_g3d_set_model;
    table->g3d_set_view = kos_g3d_set_view;
    table->g3d_set_projection = kos_g3d_set_projection;
    table->g3d_set_cull = kos_g3d_set_cull;
    table->g3d_set_texture = kos_g3d_set_texture;
    table->g3d_draw_triangles = kos_g3d_draw_triangles;
    table->g3d_draw_indexed = kos_g3d_draw_indexed;
    table->g3d_surface = kos_g3d_surface;
    table->g3d_mat4_identity = kos_g3d_mat4_identity;
    table->g3d_mat4_mul = kos_g3d_mat4_mul;
    table->g3d_mat4_translate = kos_g3d_mat4_translate;
    table->g3d_mat4_scale = kos_g3d_mat4_scale;
    table->g3d_mat4_rotate_x = kos_g3d_mat4_rotate_x;
    table->g3d_mat4_rotate_y = kos_g3d_mat4_rotate_y;
    table->g3d_mat4_rotate_z = kos_g3d_mat4_rotate_z;
    table->g3d_mat4_perspective = kos_g3d_mat4_perspective;
    table->g3d_mat4_look_at = kos_g3d_mat4_look_at;
    table->g3d_sin = kos_g3d_sin;
    table->g3d_cos = kos_g3d_cos;
    table->audio_device_count = kos::audio::api::DeviceCount;
    table->audio_device_info = kos::audio::api::DeviceInfo;
    table->audio_open = kos::audio::api::Open;
    table->audio_stream_info = kos::audio::api::StreamInfo;
    table->audio_write = kos::audio::api::Write;
    table->audio_status = kos::audio::api::Status;
    table->audio_wait = kos::audio::api::Wait;
    table->audio_drain = kos::audio::api::Drain;
    table->audio_stop = kos::audio::api::Stop;
    table->audio_close = kos::audio::api::Close;
    table->audio_set_volume = kos::audio::api::SetVolume;
    table->audio_get_volume = kos::audio::api::GetVolume;
    table->audio_set_master_volume = kos::audio::api::SetMasterVolume;
    table->audio_get_master_volume = kos::audio::api::GetMasterVolume;
    table->g3d_init_ex = kos_g3d_init_ex;
    table->g3d_backend_info = kos_g3d_backend_info;
    table->g3d_reason_text = kos_g3d_reason_text;
    table->mac_command = kos::net::MacCommand;
    table->gpu_info = kos::drivers::gpu::virtio_gpu::VirtioGpuDriver::Query;
    table->g3d_system_device = kos::drivers::gpu::gfx3d_device::Get;
    table->kcc_project_create = OnCpu0<&kos::ui::kcc_project_bridge::Create>::Call;
    table->kcc_project_plan = OnCpu0<&kos::ui::kcc_project_bridge::ReadPlan>::Call;
    table->g3d_present = kos_g3d_present;
    table->g3d_set_texture_mode = kos_g3d_set_texture_mode;
    kos::lib::g_app_exit_hook = kernel_app_exit_cleanup;

    console::Logger::Log("Syscall table initialized at 0x00100000");
}

} // namespace sys
} // namespace kos
