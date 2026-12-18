#include <kos/kcc_project.h>
// Syscall table: fixed memory location where kernel stores function pointers
// Apps can call kernel functions through this table

#include <lib/syscalls.hpp>
#include <lib/libc/proc.h>
#include <kos/gfx.h>
#include <kos/gfx3d.h>
#include <kos/gpu.h>
#include <kos/audio.h>
#include <kos/mac.h>
#include <lib/libc/net.h>

// Fixed address for syscall table - must match kernel's definition
#define SYSCALL_TABLE_ADDR 0x00100000

// Layout must match syscall_table_init.cpp: only append.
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
    // 3D backends (<kos/gfx3d.h> version 2, #44): for kcc programs; gcc-built
    // programs link libgfx3d and call it directly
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

// Access the kernel's syscall table
static KernelSyscallTable* get_syscall_table() {
    return (KernelSyscallTable*)SYSCALL_TABLE_ADDR;
}

extern "C" {

int kos_sys_syscall_get_net_config(kos::sys::NetConfig* config) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->get_net_config) {
        return table->get_net_config(config);
    }
    return -1;
}

int kos_sys_syscall_get_mac_address(kos::common::uint8_t mac[6]) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->get_mac_address) {
        return table->get_mac_address(mac);
    }
    return -1;
}

int kos_sys_syscall_send_ethernet_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->send_ethernet_frame) {
        return table->send_ethernet_frame(frame, len);
    }
    return -1;
}

void kos_sys_syscall_rx_poll(void) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->rx_poll) {
        table->rx_poll();
    }
}

// DNS resolve syscall - runs entirely in kernel
int kos_dns_resolve(const char* hostname, char* ip_str_out, int ip_str_size) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->dns_resolve) {
        return table->dns_resolve(hostname, ip_str_out, ip_str_size);
    }
    return -1;
}

int32_t kos_net_ping(uint32_t dst_ip, uint16_t ident, uint16_t seq, uint8_t ttl,
                     uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->net_ping) {
        return table->net_ping(dst_ip, ident, seq, ttl, payload_len, timeout_ms, out);
    }
    if (out) out->status = KOS_PING_ERROR;
    return KOS_PING_ERROR;
}

int32_t kos_net_resolve(const char* name, uint32_t* ip_out) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->net_resolve) return table->net_resolve(name, ip_out);
    return -1;
}

uint32_t kos_uptime_us(void) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->uptime_us) return table->uptime_us();
    return 0;
}

uint32_t kos_uptime_ms(void) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->uptime_ms) return table->uptime_ms();
    return 0;
}

int32_t kos_net_geo(uint32_t ip, kos_geo_t* out) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->net_geo) return table->net_geo(ip, out);
    if (out) { out->kind = KOS_GEO_UNKNOWN; out->cc[0] = 0; out->asn = 0; }
    return KOS_GEO_UNKNOWN;
}

int32_t kos_routemap_open(const char* host, uint32_t dst_ip) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->routemap_open) return table->routemap_open(host, dst_ip);
    return -1;
}

int32_t kos_routemap_hop(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->routemap_hop) return table->routemap_hop(ttl, ip, rtt_us, status, geo);
    return -1;
}

int32_t kos_routemap_done(int32_t reached) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->routemap_done) return table->routemap_done(reached);
    return -1;
}

int32_t kos_net_probe_udp(uint32_t dst_ip, uint16_t sport, uint16_t dport, uint8_t ttl,
                          uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->net_probe_udp)
        return table->net_probe_udp(dst_ip, sport, dport, ttl, payload_len, timeout_ms, out);
    if (out) out->status = KOS_PING_ERROR;
    return KOS_PING_ERROR;
}

int32_t kos_proc_list(kos_proc_t* out, int32_t max) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->proc_list) ? table->proc_list(out, max) : 0;
}

int32_t kos_proc_control(uint32_t tid, int32_t op, int32_t arg) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->proc_control) ? table->proc_control(tid, op, arg) : -2;
}

void kos_sleep_ms(uint32_t ms) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->sleep_ms) table->sleep_ms(ms);
}

void kos_term_size(uint32_t* cols, uint32_t* rows) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->term_size) { table->term_size(cols, rows); return; }
    if (cols) *cols = 80;
    if (rows) *rows = 25;
}

void kos_term_screen(const uint16_t* cells, uint32_t cols, uint32_t rows) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->term_screen) table->term_screen(cells, cols, rows);
}

int32_t kos_cpu_count(void) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->cpu_count) ? table->cpu_count() : 1;
}

int32_t kos_cpu_stats(kos_cpu_t* out, int32_t max) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->cpu_stats) ? table->cpu_stats(out, max) : 0;
}

uint32_t kos_thread_create(kos_thread_fn fn, void* arg, int32_t cpu) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->thread_create) ? table->thread_create(fn, arg, cpu) : 0;
}

int32_t kos_thread_join(uint32_t tid) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->thread_join) ? table->thread_join(tid) : -1;
}

int32_t kos_gfx_open(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->gfx_open) ? table->gfx_open(desc, out) : KOS_GFX_E_UNAVAILABLE;
}

int32_t kos_gfx_present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->gfx_present) ? table->gfx_present(window, surface) : KOS_GFX_E_UNAVAILABLE;
}

int32_t kos_gfx_next_event(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->gfx_next_event) ? table->gfx_next_event(window, out, timeout_ms) : KOS_GFX_E_UNAVAILABLE;
}

int32_t kos_gfx_close(kos_gfx_window_t window) {
    KernelSyscallTable* table = get_syscall_table();
    return (table && table->gfx_close) ? table->gfx_close(window) : KOS_GFX_E_UNAVAILABLE;
}

// Audio (<kos/audio.h>). A kernel without the service: no device.
int32_t kos_audio_device_count(void) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_device_count) ? t->audio_device_count() : 0;
}

int32_t kos_audio_device_info(uint32_t index, kos_audio_device_info_t* out) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_device_info) ? t->audio_device_info(index, out) : KOS_AUDIO_E_UNAVAILABLE;
}

int32_t kos_audio_open(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_open) ? t->audio_open(desc, out) : KOS_AUDIO_E_UNAVAILABLE;
}

int32_t kos_audio_stream_info(kos_audio_stream_t s, kos_audio_stream_info_t* out) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_stream_info) ? t->audio_stream_info(s, out) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_write(kos_audio_stream_t s, const void* data, uint32_t frames, uint32_t timeout_ms) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_write) ? t->audio_write(s, data, frames, timeout_ms) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_status(kos_audio_stream_t s, kos_audio_status_t* out) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_status) ? t->audio_status(s, out) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_wait(kos_audio_stream_t s, uint32_t min_free, uint32_t timeout_ms) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_wait) ? t->audio_wait(s, min_free, timeout_ms) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_drain(kos_audio_stream_t s, uint32_t timeout_ms) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_drain) ? t->audio_drain(s, timeout_ms) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_stop(kos_audio_stream_t s) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_stop) ? t->audio_stop(s) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_close(kos_audio_stream_t s) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_close) ? t->audio_close(s) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_set_volume(kos_audio_stream_t s, uint32_t volume, uint32_t muted) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_set_volume) ? t->audio_set_volume(s, volume, muted) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_get_volume(kos_audio_stream_t s, uint32_t* volume, uint32_t* muted) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_get_volume) ? t->audio_get_volume(s, volume, muted) : KOS_AUDIO_E_HANDLE;
}

int32_t kos_audio_set_master_volume(uint32_t device, uint32_t volume, uint32_t muted) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_set_master_volume) ? t->audio_set_master_volume(device, volume, muted) : KOS_AUDIO_E_UNAVAILABLE;
}

int32_t kos_audio_get_master_volume(uint32_t device, uint32_t* volume, uint32_t* muted) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->audio_get_master_volume) ? t->audio_get_master_volume(device, volume, muted) : KOS_AUDIO_E_UNAVAILABLE;
}

int32_t kos_gpu_info(kos_gpu_info_t* out) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->gpu_info) ? t->gpu_info(out) : -1;
}

// libgfx3d in a program asks for the kernel's 3D device here: this replaces
// its own, weak version
const struct g3d_device* g3d_system_device(void) {
    KernelSyscallTable* t = get_syscall_table();
    return (t && t->g3d_system_device) ? t->g3d_system_device() : nullptr;
}

int32_t kos_mac_command(uint32_t action) {
    const auto* t = get_syscall_table();
    return t->mac_command ? t->mac_command(action) : KOS_MAC_UNAVAILABLE;
}

int32_t kos_kcc_project_create(const kos_kcc_project_settings_t* settings, char* manifest, char* error) {
    KernelSyscallTable* t = get_syscall_table();
    return t->kcc_project_create ? t->kcc_project_create(settings, manifest, error) : -1;
}

int32_t kos_kcc_project_plan(const char* manifest, kos_kcc_project_plan_t* plan, char* error) {
    KernelSyscallTable* t = get_syscall_table();
    return t->kcc_project_plan ? t->kcc_project_plan(manifest, plan, error) : -1;
}

} // extern "C"
