#include <process/affinity.hpp>
#include <process/web_render_channel.hpp>
#include <kernel/boot_options.hpp>
#include <lib/command_line.hpp>

#include <lib/stdio.hpp>
#include <lib/sysapi.hpp>
#include <lib/libc/stdio.h>
#include <lib/socket.hpp>
#include <console/tty.hpp>
#include <console/logger.hpp>
#include <fs/filesystem.hpp>
#include <lib/elfloader.hpp>
#include <lib/user_elf.hpp>
#include <lib/system_bin.hpp>
#include <kos/process_control.h>
#include <kos/sleep_command.h>
#include <kos/cpustat_command.h>
#include <kos/cpuload_command.h>
#include <kos/cpu_admin_command.h>
#include <kos/graphics_control.h>
#include <ui/input.hpp>
#include <kos/gpu_report.h>
#include <ui/gpu_compute.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <graphics/gpu_accel.hpp>
#include <process/cpu_adaptive_service.hpp>
#include <process/cpu_admin_control.hpp>
#include <kos/help_status.h>
#include <kos/logs_launch.h>
#include <lib/user_exec_request.hpp>
#include <console/runuser.hpp>
#include <console/shell.hpp>
#include <lib/user_file_io.hpp>
#include <services/user_service.hpp>
#ifdef KOS_RING3_KCC_TEST
#include <lib/serial.hpp>
#endif
#include <lib/cert_store_syscall.hpp>
#include <kos/cert_store.h>
#include <lib/string.hpp>
#include <memory/pmm.hpp>
#include <memory/heap.hpp>
#include <memory/paging.hpp>
#include <process/scheduler.hpp>
#include <process/pipe.hpp>
#include <process/message_queue.hpp>
#ifndef KOS_BUILD_APPS
#include <graphics/terminal.hpp>
#include <drivers/vga/vga.hpp>
#include <net/netstack.hpp>
#include <kos/user_net.h>
#include <ui/route_map.hpp>
#include <ui/world_map_data.hpp>
#include <net/ipinfo.hpp>
#ifdef KOS_USER_PORTCHECK
#include <net/tcp_ipv4.hpp>
#include <kernel/seed_entropy.hpp>
#endif
#endif
#include <arch/x86/hardware/pci/peripheral_component_inter_constants.hpp>
#include <arch/x86/hardware/rtc/rtc.hpp>
#include <process/cpu0.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>

using namespace kos::sys;
using namespace kos::console;
using namespace kos::common;

// Use fully qualified name for global filesystem pointer
static uint32_t g_list_flags = 0; // flags used by listdir_ex

// Forward declaration for path normalization used by sys_listdir and sys_chdir
static bool normalize_abs_path(const int8_t* inPath, const int8_t* cwd, int8_t* outBuf, int outSize);

#ifdef __cplusplus
extern "C" {
#endif
int ps_service_getinfo(char* buffer, int maxlen);
#ifdef __cplusplus
}
#endif
extern "C" int sys_get_process_info(char* buffer, int maxlen) {
    return ps_service_getinfo(buffer, maxlen);
}

// --- App-facing key queues ---
// One queue per terminal (keys typed in its window go to the program running
// there) and one for programs without a terminal (text mode, or keys typed
// while another kind of window has the focus).
namespace {
    struct KeyQueue {
        volatile int head = 0;
        volatile int tail = 0;
        int8_t buf[256];
    };
#ifndef KOS_BUILD_APPS
    constexpr int32_t kKeyQueues = kos::gfx::Terminal::kMaxTerminals + 1;
#else
    constexpr int32_t kKeyQueues = 1;
#endif
    KeyQueue g_key_queues[kKeyQueues];

    KeyQueue& shared_queue() { return g_key_queues[kKeyQueues - 1]; }
    KeyQueue* terminal_queue(int32_t term) {
        return (term >= 0 && term < kKeyQueues - 1) ? &g_key_queues[term] : nullptr;
    }
    // The queue of the calling program: its terminal's, or the shared one
    KeyQueue& my_queue() {
#ifndef KOS_BUILD_APPS
        if (KeyQueue* q = terminal_queue(kos::gfx::Terminal::ThreadTerminal(kos::process::SchedulerAPI::GetCurrentThreadId())))
            return *q;
#endif
        return shared_queue();
    }
    void push_key(KeyQueue& q, int8_t c) {
        const int next_tail = (q.tail + 1) & 0xFF;
        if (next_tail == q.head) return;   // full: drop the key
        q.buf[q.tail] = c;
        q.tail = next_tail;
    }
}

extern "C" void sys_offer_key(int8_t c) { push_key(shared_queue(), c); }

extern "C" void sys_offer_key_to_terminal(int32_t term, int8_t c) {
    KeyQueue* q = terminal_queue(term);
    push_key(q ? *q : shared_queue(), c);
}

// Drops keys typed before a program starts (e.g. while the previous program was
// still running): they were meant for the shell, not for the new program.
extern "C" void sys_flush_keys() { KeyQueue& q = my_queue(); q.head = q.tail; }

extern "C" int32_t sys_key_poll(int8_t* out) {
    KeyQueue& q = my_queue();
    uint32_t flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");   // workers poll too
    int32_t got = 0;
    if (q.head != q.tail) {
        const int8_t c = q.buf[q.head];
        q.head = (q.head + 1) & 0xFF;
        if (out) *out = c;
        got = 1;
    }
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    return got;
}

extern "C" void sys_putc(int8_t c) { TTY::PutChar(c); }
extern "C" void sys_puts(const int8_t* s) { TTY::Write(s); }
extern "C" void sys_hex(uint8_t v) { TTY::WriteHex(v); }
extern "C" void sys_listroot() { if (kos::fs::g_fs_ptr) kos::fs::g_fs_ptr->ListRoot(); }
extern "C" void sys_clear() { TTY::Clear(); }
extern "C" void sys_set_attr(uint8_t a) { TTY::SetAttr(a); }
extern "C" void sys_set_color(uint8_t fg, uint8_t bg) { TTY::SetColor(fg, bg); }
// PCI config read helper: mediates access to PCI config space ports
extern "C" uint32_t sys_pci_cfg_read(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset) {
    using namespace kos::arch::x86::hardware::pci;
    uint32_t id = PCI_ENABLE_BIT |
                  (((uint32_t)bus & PCI_BUS_MASK) << PCI_BUS_SHIFT) |
                  (((uint32_t)device & PCI_DEVICE_MASK) << PCI_DEVICE_SHIFT) |
                  (((uint32_t)function & PCI_FUNCTION_MASK) << PCI_FUNCTION_SHIFT) |
                  (offset & PCI_REGISTER_MASK);
    uint32_t val;
    asm volatile ("outl %0, %1" :: "a"(id), "Nd"(PCI_COMMAND_PORT));
    asm volatile ("inl %1, %0" : "=a"(val) : "Nd"(PCI_DATA_PORT));
    uint8_t shift = (offset & 3) * 8;
    return val >> shift;
}

// RTC date/time provider for apps
extern "C" void sys_get_datetime(uint16_t* year, uint8_t* month, uint8_t* day,
                                  uint8_t* hour, uint8_t* minute, uint8_t* second) {
    using namespace kos::arch::x86::hardware::rtc;
    DateTime dt; RTC::Read(dt);
    if (year)   *year = dt.year;
    if (month)  *month = dt.month;
    if (day)    *day = dt.day;
    if (hour)   *hour = dt.hour;
    if (minute) *minute = dt.minute;
    if (second) *second = dt.second;
}

// ===========================================================================
//  Battery / Power backend
//  Path 1 — ACPI Embedded Controller (EC)
//    Primary path on any ACPI-capable platform (QEMU default machine, most
//    laptops).  Uses the standard PC/AT EC port pair (0x62 data, 0x66 cmd).
//    EC command 0x80 (RD_EC) reads a single byte register by index.
//
//    ACPI EC Battery register map (QEMU PNP0C0A / real ACPI DSDT):
//      0x00  Battery Status  bit0=present  bit1=charging  bit2=discharging
//      0x01  Battery Rate    signed 16-bit LSB (mW, 2 bytes)
//      0x02  Remaining Cap.  unsigned 16-bit LE (mWh)
//      0x04  Full Cap.       unsigned 16-bit LE (mWh)
//
//  Path 2 — APM 32-bit Protected-Mode Interface (fallback)
//    Available when Multiboot1 flag bit 10 is set and the BIOS supports the
//    32-bit PM connection (ApmTable.flags bit 1).  GRUB connects the APM PM
//    interface and stores segment info in the Multiboot APM table.  Under a
//    flat-model GDT (base=0), the APM entry is callable as a near procedure
//    at the linear address (cseg_base + offset).  GRUB uses a flat-base 0,
//    so linear_entry = apm_offset.
//
//    APM function 0x530A (Get Power Status), BX=0x8001 (all batteries)
//    returns: BH=AC status, BL=battery status, CL=remaining% (0xFF=unknown)
// ===========================================================================

// ---------------------------------------------------------------------------
// APM state — saved during early boot before our GDT reinit
// ---------------------------------------------------------------------------

// APM BIOS table as laid out by Multiboot1
struct ApmTable {
    uint16_t version;       // BCD: 0x0102 → v1.2
    uint16_t cseg;          // 32-bit PM code segment (GRUB GDT selector)
    uint32_t offset;        // Entry-point offset within cseg
    uint16_t cseg_16;       // 16-bit PM code segment
    uint16_t dseg;          // Data segment (GRUB GDT selector)
    uint16_t flags;         // bit0=16-bit PM, bit1=32-bit PM, bit2=idle slows CPU
    uint16_t cseg_len;
    uint16_t cseg_16_len;
    uint16_t dseg_len;
} __attribute__((packed));

static bool     g_apm_present  = false;
static uint32_t g_apm_entry    = 0;    // linear address; callable after flat-model GDT
static uint16_t g_apm_dseg_sel = 0;    // original GRUB data-segment selector

// sys_init_power — called from kernelMain() with raw Multiboot info.
// Must be called early (after mb.Init() and GDT, but before first battery
// read) so APM state is captured.
extern "C" void sys_init_power(const void* mb_info, uint32_t magic) {
    if (magic != 0x2BADB002u || !mb_info) return;

    // Multiboot1 flags word (first dword of the info struct)
    const uint32_t mb_flags = *(const uint32_t*)mb_info;
    if (!(mb_flags & (1u << 10u))) return;  // APM table absent

    // apm_table field sits at byte offset 0x44 in the Multiboot1 info struct:
    //  flags(4)+mem_lower(4)+mem_upper(4)+boot_device(4)+cmdline(4)
    //  +mods_count(4)+mods_addr(4)+syms[4](16)+mmap_length(4)+mmap_addr(4)
    //  +drives_length(4)+drives_addr(4)+config_table(4)+boot_loader_name(4) = 0x44
    const uint32_t apm_phys = *(const uint32_t*)((uintptr_t)mb_info + 0x44u);
    if (!apm_phys) return;

    const ApmTable* apt = (const ApmTable*)(uintptr_t)apm_phys;

    // Require 32-bit PM interface (flags bit 1)
    if (!(apt->flags & 0x02u)) return;
    // Sanity: version must be ≥ 1.1
    if (apt->version < 0x0101u) return;

    // GRUB sets up APM with a flat (base=0) code segment, so the entry's
    // linear address equals the raw offset field.
    g_apm_entry    = apt->offset;
    g_apm_dseg_sel = apt->dseg;
    g_apm_present  = true;
}

// ---------------------------------------------------------------------------
// APM Get-Power-Status call (32-bit PM, function 0x530A)
// Returns remaining percentage (0–100) or -1 on failure/unsupported.
// ---------------------------------------------------------------------------
static int32_t _apm_get_battery_percent() {
    if (!g_apm_present || !g_apm_entry) return -1;

    // APM 32-bit PM function 0x530A — Get Power Status
    // Input:  AH=0x53, AL=0x0A, BX=0x8001 (all batteries)
    // Output: BH=AC line status, BL=battery status,
    //         CH=battery flags, CL=remaining life % (0xFF=unknown),
    //         DX=remaining life in seconds or minutes
    //         CF set on error (AH=error code)
    //
    // We make a near call to the flat-model entry (base=0 assumed by GRUB).
    // All GPRs may be clobbered by the APM BIOS; we declare them as clobbers.

    uint32_t entry = g_apm_entry;
    uint8_t  cl_out = 0xFFu;
    uint8_t  cf_out = 1u;

        // ESI and EDI are saved/restored by the asm block itself so we can use
        // them as pointer output registers without including them in clobbers.
        // EAX, EBX, ECX, EDX are freely clobbered by the APM BIOS callee.
        uint8_t* p_cf = &cf_out;
        uint8_t* p_cl = &cl_out;
    __asm__ __volatile__(
            "pushl %%esi         \n\t"   // save ESI (will hold p_cf)
            "pushl %%edi         \n\t"   // save EDI (will hold p_cl)
            "movl  %1, %%esi     \n\t"   // ESI = p_cf
            "movl  %2, %%edi     \n\t"   // EDI = p_cl
            "movw  $0x530A, %%ax \n\t"   // AH=0x53 (APM), AL=0x0A (Get Power Status)
            "movw  $0x8001, %%bx \n\t"   // BX=0x8001 (all batteries)
            "call  *%0           \n\t"   // near call to APM PM entry
            "setc  %%al          \n\t"   // CF → AL
            "movb  %%al, (%%esi) \n\t"   // *p_cf = carry
            "movb  %%cl, (%%edi) \n\t"   // *p_cl = remaining %
            "popl  %%edi         \n\t"   // restore EDI
            "popl  %%esi         \n\t"   // restore ESI
            :
            : "m"(entry), "m"(p_cf), "m"(p_cl)
            : "eax", "ebx", "ecx", "edx", "memory"
    );

    if (cf_out) return -1;           // APM returned an error
    if (cl_out == 0xFFu) return -1;  // percentage unknown
    if (cl_out > 100u) return -1;    // bogus value
    return (int32_t)cl_out;
}

// ---------------------------------------------------------------------------
// ACPI EC port helpers
// ---------------------------------------------------------------------------

// Probe EC presence: if status port reads 0xFF the EC hardware is absent.
static bool _ec_present() {
    uint8_t st;
    __asm__ __volatile__("inb %1, %0" : "=a"(st) : "Nd"((uint16_t)0x66));
    return (st != 0xFFu);
}

static inline void _ec_wait_ibf() {
    uint32_t to = 0x10000u;
    while (to--) {
        uint8_t st;
        __asm__ __volatile__("inb %1, %0" : "=a"(st) : "Nd"((uint16_t)0x66));
        if (!(st & 0x02u)) return;
    }
}

static inline bool _ec_wait_obf() {
    uint32_t to = 0x10000u;
    while (to--) {
        uint8_t st;
        __asm__ __volatile__("inb %1, %0" : "=a"(st) : "Nd"((uint16_t)0x66));
        if (st & 0x01u) return true;
    }
    return false; // timed out — EC not responding
}

// Returns 0xFF on timeout (invalid/not-present indicator).
static uint8_t _ec_read(uint8_t reg) {
    _ec_wait_ibf();
    __asm__ __volatile__("outb %0, %1" : : "a"((uint8_t)0x80), "Nd"((uint16_t)0x66)); // RD_EC
    _ec_wait_ibf();
    __asm__ __volatile__("outb %0, %1" : : "a"(reg),           "Nd"((uint16_t)0x62));
    if (!_ec_wait_obf()) return 0xFFu;
    uint8_t val;
    __asm__ __volatile__("inb %1, %0" : "=a"(val) : "Nd"((uint16_t)0x62));
    return val;
}

// ACPI EC battery read. Returns 0–100 or -1.
static int32_t _acpi_ec_battery_percent() {
    if (!_ec_present()) return -1;

    // Read status primarily to validate EC responsiveness.
    // Some firmware exposes different status-bit semantics, so do not reject
    // solely by "present" flag here.
    uint8_t bst = _ec_read(0x00u);
    if (bst == 0xFFu) return -1;        // EC timed out

    // Remaining capacity — 16-bit LE at registers 0x02/0x03
    uint8_t rem_lo = _ec_read(0x02u);
    uint8_t rem_hi = _ec_read(0x03u);
    if (rem_lo == 0xFFu || rem_hi == 0xFFu) return -1;

    // Full charge capacity — 16-bit LE at registers 0x04/0x05
    uint8_t ful_lo = _ec_read(0x04u);
    uint8_t ful_hi = _ec_read(0x05u);
    if (ful_lo == 0xFFu || ful_hi == 0xFFu) return -1;

    uint16_t remaining = (uint16_t)rem_lo | ((uint16_t)rem_hi << 8u);
    uint16_t full      = (uint16_t)ful_lo | ((uint16_t)ful_hi << 8u);
    if (full == 0u) return -1;

    // Sanity: remaining must not exceed full
    if (remaining > full) remaining = full;

    int32_t pct = (int32_t)(((uint32_t)remaining * 100u) / (uint32_t)full);
    if (pct > 100) pct = 100;
    return pct;
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
extern "C" int32_t sys_get_battery_percent() {
    // Try ACPI EC first (reliable on QEMU and most ACPI laptops)
    int32_t pct = _acpi_ec_battery_percent();
    if (pct >= 0) return pct;

    // Fallback: APM 32-bit PM interface (older systems / no ACPI battery)
    return _apm_get_battery_percent();
}
extern "C" void sys_listdir(const int8_t* path) {
    if (!kos::fs::g_fs_ptr) return;
    // Resolve relative path against current working directory and normalize
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    const int8_t* use = path && path[0] ? path : cwd;
    if (!normalize_abs_path(use, cwd, absBuf, (int)sizeof(absBuf))) { TTY::Write("ls: path too long\n"); return; }
    // Treat any form of root ("/" or only slashes) as ListRoot
    bool isRoot = (absBuf[0] == '/') && (absBuf[1] == 0);
    if (isRoot) { kos::fs::g_fs_ptr->ListRoot(); return; }
    // If the path doesn't exist as a directory, report a clear error up-front
    if (!kos::fs::g_fs_ptr->DirExists(absBuf)) {
        // As a safety net, if it somehow normalizes to root but DirExists disagrees, still list root
    if (absBuf[0] == '/' && absBuf[1] == 0) { kos::fs::g_fs_ptr->ListRoot(); return; }
        TTY::Write((const int8_t*)"ls: path not found: ");
        TTY::Write(absBuf);
        TTY::PutChar('\n');
        return;
    }
    kos::fs::g_fs_ptr->ListDir(absBuf);
}

extern "C" void sys_listdir_ex(const int8_t* path, uint32_t flags) {
    if (!kos::fs::g_fs_ptr) return;
    // Unify: -l implies -a, so include ALL when LONG is set
    if (flags & 1u) flags |= (1u<<1);
    g_list_flags = flags;
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    const int8_t* use = path && path[0] ? path : cwd;
    if (!normalize_abs_path(use, cwd, absBuf, (int)sizeof(absBuf))) { TTY::Write("ls: path too long\n"); g_list_flags = 0; return; }
    // Root always lists root
    if (absBuf[0] == '/' && absBuf[1] == 0) { kos::fs::g_fs_ptr->ListRoot(); g_list_flags = 0; return; }
    // Optional safety: if DirExists says no for '/', still list root
    if (!kos::fs::g_fs_ptr->DirExists(absBuf)) {
    if (absBuf[0] == '/' && absBuf[1] == 0) { kos::fs::g_fs_ptr->ListRoot(); g_list_flags = 0; return; }
        TTY::Write((const int8_t*)"ls: path not found: ");
        TTY::Write(absBuf);
        TTY::PutChar('\n');
        g_list_flags = 0;
        return;
    }
    kos::fs::g_fs_ptr->ListDir(absBuf);
    g_list_flags = 0;
}

// What `webserver` may do in the certificate store (#620): parsed from the
// command line the administrator typed, the same way the program reads it
static void webserver_cert_grant(int32_t argc, const char* const* argv,
                                 kos::process::UserProcessContext& context) {
    using C = kos::process::UserProcessContext;
    auto is = [&](int32_t i, const char* word) {
        return i < argc && kos::lib::String::strcmp(argv[i], word) == 0;
    };
    auto take = [&](const char* name, uint8_t grant) {
        uint32_t n = 0;
        while (name[n] && n < sizeof(context.cert_name) - 1) { context.cert_name[n] = char(name[n]); ++n; }
        if (name[n]) return;
        context.cert_name[n] = 0;
        if (!kos_cert_name_ok(context.cert_name)) { context.cert_name[0] = 0; return; }
        context.cert_grant = grant;
    };
    if (is(1, "cert")) {
        if (is(2, "import") && argc == 6) take(argv[3], C::CertImport);
        else if (is(2, "remove") && argc == 4) take(argv[3], C::CertRemove);
        else if (is(2, "list") && argc == 3) context.cert_grant = C::CertList;
        return;
    }
    if (!is(1, "serve")) return;
    bool https = false;
    const char* name = "server";
    for (int32_t i = 2; i < argc; ++i) {
        if (is(i, "--https")) https = true;
        else if (is(i, "--cert") && i + 1 < argc) name = argv[++i];
    }
    if (https) take(name, C::CertLoad);
}

// The certificate store (#620) is the kernel's alone, as /etc/users.cfg is
static bool cert_store_path(const int8_t* abs) {
    return kos::lib::IsCertStorePath(reinterpret_cast<const char*>(abs));
}

// Read a file into buffer; returns bytes read or -1
extern "C" int32_t sys_readfile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) {
    if (!kos::fs::g_fs_ptr || !outBuf || maxLen == 0) return -1;
    // Resolve relative path against current working directory and normalize
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    const int8_t* in = (path && path[0]) ? path : (const int8_t*)"/";
    if (!normalize_abs_path(in, cwd, absBuf, (int)sizeof(absBuf))) return kos::sys::kPathTooLong;
    if (cert_store_path(absBuf)) return -1;
    return kos::fs::g_fs_ptr->ReadFile(absBuf, outBuf, maxLen);
}

// Part of a file from a byte offset; returns bytes read, 0 at the end, or -1
extern "C" int32_t sys_readfile_at(const int8_t* path, uint32_t offset, uint8_t* buf, uint32_t len, uint32_t* size) {
    if (!kos::fs::g_fs_ptr || !buf || !path || !path[0]) return -1;
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    if (!normalize_abs_path(path, cwd, absBuf, (int)sizeof(absBuf))) return -1;
    if (cert_store_path(absBuf)) return -1;
    return kos::fs::g_fs_ptr->ReadAt(absBuf, offset, buf, len, size);
}

// Do not treat old on-disk command aliases as programs, even in LEGACY.
static bool retired_alias_program(const char* command) {
    namespace bin = kos::lib::system_bin;
    if (!command) return false;
    bool path = false;
    for (const char* p = command; *p; ++p) if (*p == '/') path = true;
    if (!path) return bin::RetiredAliasLeaf(command, false);
    char absolute[176];
    return normalize_abs_path(command, table()->cwd, absolute, sizeof(absolute)) &&
           bin::RetiredAliasPath(absolute);
}

// Execute an ELF32 by path with argv; returns 0 on success
extern "C" int32_t sys_exec(const int8_t* path, int32_t argc, const int8_t** argv, const int8_t* cmdline) {
    if (!kos::fs::g_fs_ptr || !path) return -1;
    if (kos::sys::IsIsolatedProgramName(path)) {
        if (argc < 0 || argc > (int32_t)kos::lib::UserElf::kMaxArgs || (argc && !argv)) return -1;
        const int8_t* launch[kos::lib::UserElf::kMaxArgs];
        launch[0] = path;
        for (int32_t i = 1; i < argc; ++i) launch[i] = argv[i];
        return kos::sys::RunIsolatedCommand(argc ? argc : 1, launch);
    }
    if (!kos::kernel::LegacyExecutionEnabled() || retired_alias_program(path)) return -2;
    // Load file
    const uint32_t kElfMax = 256 * 1024;
    uint8_t* elfBuf = (uint8_t*)kos::memory::Heap::Alloc(kElfMax, 16);
    if (!elfBuf) return -1;
    int32_t n = kos::fs::g_fs_ptr->ReadFile(path, elfBuf, kElfMax);
    if (n <= 0) {
        kos::memory::Heap::Free(elfBuf);
        TTY::Write((const int8_t*)"exec: not found: "); TTY::Write(path); TTY::PutChar('\n');
        return -1;
    }
    // Pass args and cmdline into API table
    kos::sys::SetArgs(argc, argv, cmdline ? cmdline : path);
    const bool ok = kos::lib::ELFLoader::LoadAndExecute(elfBuf, (uint32_t)n);
    kos::memory::Heap::Free(elfBuf);
    return ok ? 0 : -1;
}
extern "C" int32_t sys_mkdir(const int8_t* path, int32_t parents) {
    if (kos::fs::g_fs_ptr) {
        // Resolve relative paths against current working directory and normalize (handle ., .., duplicate slashes)
        int8_t absBuf[160];
        const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
        const int8_t* in = path && path[0] ? path : (const int8_t*)"/";
        if (!normalize_abs_path(in, cwd, absBuf, (int)sizeof(absBuf))) return kos::sys::kPathTooLong;
        if (cert_store_path(absBuf)) return -2;
    return kos::fs::g_fs_ptr->Mkdir(absBuf, parents);
    }
    TTY::Write((const int8_t*)"mkdir: no filesystem mounted\n");
    return -1;
}

// A literal "." or ".." must not become a deletable or renameable
// directory simply because path normalization strips it.
static bool has_mutation_leaf(const int8_t* path) {
    if (!path) return false;
    unsigned n=0;
    while (n<=kos::fs::vfat::MaxPathBytes && path[n]) ++n;
    if (n>kos::fs::vfat::MaxPathBytes) return false;
    while (n && path[n-1]=='/') --n;
    unsigned j=n;
    while (j && path[j-1]!='/') --j;
    const auto len=n-j;
    return len && !(len==1 && path[j]=='.') && !(len==2 && path[j]=='.' && path[j+1]=='.');
}

// Rename syscall: absolute, normalized, call into filesystem
extern "C" int32_t sys_rename(const int8_t* src, const int8_t* dst) {
    if (!kos::fs::g_fs_ptr || !has_mutation_leaf(src) || !has_mutation_leaf(dst)) return -1;
    int8_t absSrc[160], absDst[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    if (!normalize_abs_path(src, cwd, absSrc, (int)sizeof(absSrc))) return kos::sys::kPathTooLong;
    if (!normalize_abs_path(dst, cwd, absDst, (int)sizeof(absDst))) return kos::sys::kPathTooLong;
    if (kos::sys::IsProtectedPath(absSrc) || kos::sys::IsProtectedPath(absDst)) return -2;
    if (cert_store_path(absSrc) || cert_store_path(absDst)) return -2;
    return kos::fs::g_fs_ptr->Rename(absSrc, absDst);
}

// Socket enumeration bridging to lib::SocketEnumerate for current kernel sockets
extern "C" int32_t sys_net_list_sockets(void* out, int32_t max, int32_t want_tcp, int32_t want_udp, int32_t listening_only) {
    if (!out || max <= 0) return -1;
    kos_sockinfo_t* arr = reinterpret_cast<kos_sockinfo_t*>(out);
    kos::lib::SocketEnumEntry tmp[64];
    int m = (max < 64) ? max : 64;
    int n = kos::lib::SocketEnumerate(tmp, m);
    int w = 0;
    for (int i = 0; i < n; ++i) {
        const char* p = tmp[i].proto ? tmp[i].proto : "";
        int is_tcp = (p[0]=='t' && p[1]=='c' && p[2]=='p');
        int is_udp = (p[0]=='u' && p[1]=='d' && p[2]=='p');
        // Filter by proto
        if ((want_tcp || want_udp) && !((want_tcp && is_tcp) || (want_udp && is_udp))) continue;
        // Filter listening-only
        if (listening_only) {
            const char* st = tmp[i].state ? tmp[i].state : "";
            if (!(st[0]=='L' && st[1]=='I')) continue;
        }
        arr[w].proto = tmp[i].proto;
        arr[w].state = tmp[i].state;
        arr[w].laddr = tmp[i].laddr;
        arr[w].lport = (uint16_t)tmp[i].lport;
        arr[w].raddr = tmp[i].raddr;
        arr[w].rport = (uint16_t)tmp[i].rport;
        arr[w].pid   = tmp[i].pid;
        arr[w].prog  = tmp[i].prog;
        ++w;
        if (w >= max) break;
    }
    return w;
}

// Directory enumeration syscall - wraps filesystem EnumDir
// The callback signature differs between C app (returns int) and kernel (returns bool)
// We adapt it here

// Static data for enumdir callback adapter
struct EnumdirCallbackData {
    int32_t (*user_cb)(const void*, void*);
    void* user_data;
};

static bool enumdir_adapter(const kos::fs::DirEntry* entry, void* data) {
    EnumdirCallbackData* cd = reinterpret_cast<EnumdirCallbackData*>(data);
    // Call user callback with entry as void*, returns 0 to stop, non-zero to continue
    int32_t result = cd->user_cb(reinterpret_cast<const void*>(entry), cd->user_data);
    return result != 0;
}

extern "C" int32_t sys_enumdir(const int8_t* path, int32_t (*callback)(const void*, void*), void* userdata) {
    if (!kos::fs::g_fs_ptr || !callback) return -1;
    
    // Resolve path
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    const int8_t* use = path && path[0] ? path : cwd;
    if (!normalize_abs_path(use, cwd, absBuf, (int)sizeof(absBuf))) return -1;
    if (cert_store_path(absBuf)) return -1;
    
    EnumdirCallbackData cbData = { callback, userdata };
    return kos::fs::g_fs_ptr->EnumDir(absBuf, enumdir_adapter, &cbData);
}

// --- Arguments and directory of the current program ---
// They live in the API page at 0x0007F000, which every program has a copy of
// (see AddressSpace): programs running at once each see their own.
// Layout: [ApiTable][cmdline 128][cwd 128][ApiArgs]
struct ApiArgs {
    int32_t argc;
    const int8_t* vec[16];
    int8_t storage[512];
};
static_assert(sizeof(kos::sys::ApiTable) + 256 + sizeof(ApiArgs) <= 4096, "API page overflow");

static inline int8_t* api_cmdline_buf() {
    return (int8_t*)((uint32_t)kos::sys::table() + sizeof(kos::sys::ApiTable));
}
static inline int8_t* api_cwd_buf() {
    return api_cmdline_buf() + 128;
}
static inline ApiArgs* api_args() {
    return (ApiArgs*)(api_cwd_buf() + 128);
}

extern "C" int32_t sys_get_argc() { return api_args()->argc; }
extern "C" const int8_t* sys_get_arg(int32_t index) {
    ApiArgs* a = api_args();
    if (index < 0 || index >= a->argc) return nullptr;
    return a->vec[index];
}

// Memory information system calls
extern "C" uint32_t sys_get_total_frames() {
    return kos::memory::PMM::TotalFrames();
}

extern "C" uint32_t sys_get_free_frames() {
    return kos::memory::PMM::FreeFrames();
}

extern "C" uint32_t sys_get_heap_size() {
    // Heap size is the difference between end and base (0x02000000)
    virt_addr_t end = kos::memory::Heap::End();
    const virt_addr_t base = 0x02000000;
    return (end >= base) ? (uint32_t)(end - base) : 0;
}

extern "C" uint32_t sys_get_heap_used() {
    return kos::memory::Heap::Used();
}

// Helper: normalize and make absolute path based on cwd
static bool normalize_abs_path(const int8_t* inPath, const int8_t* cwd, int8_t* out, int cap) {
    if (!inPath || !out || cap < 2) return false;
    int pos = 1;
    out[0] = '/';
    auto consume = [&](const int8_t* path) {
        while (*path) {
            if (*path == '/') { ++path; continue; }
            const int8_t* part = path;
            int n = 0;
            while (*path && *path != '/') {
                if (++n >= cap) return false;
                ++path;
            }
            if (n == 1 && part[0] == '.') continue;
            if (n == 2 && part[0] == '.' && part[1] == '.') {
                while (pos > 1 && out[pos-1] != '/') --pos;
                if (pos > 1) --pos;
                continue;
            }
            const int sep = pos > 1 ? 1 : 0;
            if (pos + sep + n >= cap) return false;
            if (sep) out[pos++] = '/';
            for (int i = 0; i < n; ++i) out[pos++] = part[i];
        }
        return true;
    };
    if ((inPath[0] != '/' && cwd && !consume(cwd)) || !consume(inPath)) {
        out[0] = 0;
        return false;
    }
    out[pos] = 0;
    return true;
}

// /bin holds the system's programs: programs may not write or delete there.
bool kos::sys::IsProtectedPath(const int8_t* abs) {
    auto lower = [](int8_t c) -> int8_t { return (c >= 'A' && c <= 'Z') ? (int8_t)(c + 32) : c; };
    if (abs[0] != '/' || lower(abs[1]) != 'b' || lower(abs[2]) != 'i' || lower(abs[3]) != 'n') return false;
    return abs[4] == 0 || abs[4] == '/';
}

extern "C" int32_t sys_writefile(const int8_t* path, const uint8_t* data, uint32_t len, int32_t append) {
    if (!kos::fs::g_fs_ptr || !path || !path[0] || (len && !data)) return -1;
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    if (!normalize_abs_path(path, cwd, absBuf, (int)sizeof(absBuf))) return -1;
    if (kos::sys::IsProtectedPath(absBuf) || cert_store_path(absBuf)) return -2;
    return kos::fs::g_fs_ptr->WriteFileMode(absBuf,data,len,append != 0);
}

extern "C" int32_t sys_remove(const int8_t* path) {
    if (!kos::fs::g_fs_ptr || !has_mutation_leaf(path)) return -1;
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    if (!normalize_abs_path(path, cwd, absBuf, (int)sizeof(absBuf))) return kos::sys::kPathTooLong;
    if (kos::sys::IsProtectedPath(absBuf) || cert_store_path(absBuf)) return -2;
    const int32_t r = kos::fs::g_fs_ptr->Remove(absBuf);
    return r == -2 ? -3 : r;
}

extern "C" int32_t sys_chdir(const int8_t* path) {
    // Resolve path relative to current cwd
    int8_t absBuf[160];
    const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
    if (!normalize_abs_path(path ? path : (const int8_t*)"/", cwd, absBuf, 128)) return kos::sys::kPathTooLong;
    // Validate directory exists using filesystem if available
    if (kos::fs::g_fs_ptr && !kos::fs::g_fs_ptr->DirExists(absBuf)) {
        // Do not print here; let the caller decide how to report errors
        return -1;
    }
    kos::sys::SetCwd(absBuf);
    return 0;
}

namespace kos { namespace sys {
    int32_t ReadProgram(const int8_t* command, uint8_t* buf, uint32_t maxLen,
                        int8_t* outPath, uint32_t outSize) {
        if (!kos::fs::g_fs_ptr || !command || !command[0] || !outPath || outSize < 8) return -1;
        if (retired_alias_program(command) || kos::lib::system_bin::RetiredAliasLeaf(command, true)) return -1;
        bool hasSlash = false;
        int len = 0;
        for (; command[len]; ++len) if (command[len] == '/') hasSlash = true;
        int8_t path[176];
        if (!hasSlash) {
            if (len >= 151) return kPathTooLong;
            const char* pre = "/bin/";
            int o = 0;
            for (int i = 0; pre[i]; ++i) path[o++] = pre[i];
            for (int i = 0; i < len; ++i) path[o++] = command[i];
            path[o++] = '.'; path[o++] = 'e'; path[o++] = 'l'; path[o++] = 'f'; path[o] = 0;
        } else {
            const int8_t* cwd = table()->cwd ? table()->cwd : (const int8_t*)"/";
            if (!normalize_abs_path(command, cwd, path, 160)) return kPathTooLong;
        }
        int32_t n = kos::fs::g_fs_ptr->ReadFile(path, buf, maxLen);
        if (n <= 0 && hasSlash) {
            int o = 0; while (path[o]) ++o;
            if (o + 4 < 160) {
                path[o] = '.'; path[o+1] = 'e'; path[o+2] = 'l'; path[o+3] = 'f'; path[o+4] = 0;
                n = kos::fs::g_fs_ptr->ReadFile(path, buf, maxLen);
            }
        }
        uint32_t i = 0;
        for (; path[i] && i + 1 < outSize; ++i) outPath[i] = path[i];
        outPath[i] = 0;
        return n;
    }

    bool ProgramExists(const int8_t* command) {
        uint8_t probe[4];
        int8_t path[176];
        if (ReadProgram(command, probe, sizeof(probe), path, sizeof(path)) > 0) return true;
        // A name typed with its extension ("date.elf") is /bin/date.elf, not
        // the /bin/date.elf.elf that ReadProgram looks for.
        if (!kos::fs::g_fs_ptr || !command) return false;
        int len = 0;
        for (; command[len]; ++len) if (command[len] == '/') return false;
        if (len < 5 || len >= 151) return false;
        const int8_t* ext = command + len - 4;
        if (ext[0] != '.' || (ext[1] | 0x20) != 'e' || (ext[2] | 0x20) != 'l' || (ext[3] | 0x20) != 'f')
            return false;
        const char* pre = "/bin/";
        int o = 0;
        for (int i = 0; pre[i]; ++i) path[o++] = pre[i];
        for (int i = 0; i < len; ++i) path[o++] = command[i];
        path[o] = 0;
        return kos::fs::g_fs_ptr->ReadFile(path, probe, sizeof(probe)) > 0;
    }

    void CommandNotFound(const int8_t* command, void (*write)(const int8_t*)) {
        bool isPath = false;
        for (const int8_t* c = command; c && *c; ++c) if (*c == '/') isPath = true;
        write(command);
        write(isPath ? (const int8_t*)": no such program\n"
                     : (const int8_t*)": command not found. Type 'help' to list the commands.\n");
    }

    // Setter utilities for the kernel/shell to populate before launching an app
    void SetArgs(int32_t argc, const int8_t** argv, const int8_t* cmdline) {
        // A thread setting arguments gets a page of its own first, so that
        // other threads launching programs at the same time do not see them.
        kos::lib::ELFLoader::EnsureThreadSpace();
        ApiArgs* a = api_args();
        if (argc < 0) argc = 0;
        if (argc > 16) argc = 16;
        
        // Copy cmdline into API page buffer so apps (even in user mode) can read it
        int8_t* dstCmd = api_cmdline_buf();
        int pos = 0;
        if (cmdline) {
            while (cmdline[pos] && pos < 127) { dstCmd[pos] = cmdline[pos]; ++pos; }
        }
        dstCmd[pos] = 0;
        table()->cmdline = dstCmd;

        // Copy argv strings into a contiguous storage and set pointers
        int storagePos = 0;
        int32_t n = 0;
        for (int32_t i = 0; i < argc; ++i) {
            const int8_t* s = (argv ? argv[i] : nullptr);
            if (!s) { a->vec[n++] = nullptr; continue; }
            // copy token
            int start = storagePos;
            while (*s && storagePos < (int)sizeof(a->storage) - 1) { a->storage[storagePos++] = *s++; }
            if (storagePos >= (int)sizeof(a->storage) - 1) { // out of space
                a->storage[(int)sizeof(a->storage) - 1] = 0;
                break;
            }
            a->storage[storagePos++] = 0;
            a->vec[n++] = &a->storage[start];
        }
        a->argc = n;

        // Ensure table()->cmdline points to the API page buffer
        table()->cmdline = dstCmd;
    }

    void SetCwd(const int8_t* path) {
        kos::lib::ELFLoader::EnsureThreadSpace();
        // Store CWD string inside API page so user apps can read it safely
        int8_t* dst = api_cwd_buf();
        int i = 0;
        if (!path) { dst[0] = '/'; dst[1] = 0; }
        else {
            while (path[i] && i < 127) { dst[i] = path[i]; ++i; }
            dst[i] = 0;
        }
        table()->cwd = dst;
    }
    // Provide a lightweight accessor so fs code can check listing flags
    uint32_t CurrentListFlags() { return g_list_flags; }
}}

// IDE frontends use the same explicit commands through RunCommand. These
// do not consult the legacy loader even on an invalid artifact or a fault.
extern "C" const uint8_t kos_hello_user_begin[], kos_hello_user_end[];
#ifdef KOS_USER_PORTCHECK
extern "C" const uint8_t kos_portcheck_user_begin[], kos_portcheck_user_end[];
extern "C" const uint8_t kos_webserver_user_begin[], kos_webserver_user_end[];
#endif
extern "C" const uint8_t kos_traceroute_user_begin[], kos_traceroute_user_end[];
extern "C" const uint8_t kos_ipinfo_user_begin[], kos_ipinfo_user_end[];
extern "C" const uint8_t kos_kcc_user_begin[], kos_kcc_user_end[];

extern "C" const uint8_t kos_gfxtest_user_begin[], kos_gfxtest_user_end[];
extern "C" const uint8_t kos_gfxdemo_user_begin[], kos_gfxdemo_user_end[];
extern "C" const uint8_t kos_cube3d_user_begin[], kos_cube3d_user_end[];
extern "C" const uint8_t kos_browser_user_begin[], kos_browser_user_end[];
extern "C" const uint8_t kos_kcurses_user_begin[], kos_kcurses_user_end[];
extern "C" const uint8_t kos_help_user_begin[], kos_help_user_end[];
extern "C" const uint8_t kos_run_kcc_user_begin[], kos_run_kcc_user_end[];
extern "C" const uint8_t kos_ps_user_begin[], kos_ps_user_end[];
extern "C" const uint8_t kos_threads_user_begin[], kos_threads_user_end[];
extern "C" const uint8_t kos_kill_user_begin[], kos_kill_user_end[];
extern "C" const uint8_t kos_suspend_user_begin[], kos_suspend_user_end[];
extern "C" const uint8_t kos_resume_user_begin[], kos_resume_user_end[];
extern "C" const uint8_t kos_sleep_user_begin[], kos_sleep_user_end[];
extern "C" const uint8_t kos_yield_user_begin[], kos_yield_user_end[];
extern "C" const uint8_t kos_netstats_user_begin[], kos_netstats_user_end[];
extern "C" const uint8_t kos_rxsnap_user_begin[], kos_rxsnap_user_end[];
extern "C" const uint8_t kos_cpumodel_user_begin[], kos_cpumodel_user_end[];
extern "C" const uint8_t kos_cpustat_user_begin[], kos_cpustat_user_end[];
extern "C" const uint8_t kos_cpuload_user_begin[], kos_cpuload_user_end[];
extern "C" const uint8_t kos_cpuquota_user_begin[], kos_cpuquota_user_end[], kos_cpuadapt_user_begin[], kos_cpuadapt_user_end[];
extern "C" const uint8_t kos_gfxinfo_user_begin[], kos_gfxinfo_user_end[], kos_logo_user_begin[], kos_logo_user_end[], kos_logo32_user_begin[], kos_logo32_user_end[];
extern "C" const uint8_t kos_mousedbg_user_begin[], kos_mousedbg_user_end[], kos_mousespace_user_begin[], kos_mousespace_user_end[];
extern "C" const uint8_t kos_gfxinit_user_begin[], kos_gfxinit_user_end[], kos_gfxclear_user_begin[], kos_gfxclear_user_end[], kos_cursor_user_begin[], kos_cursor_user_end[];
extern "C" const uint8_t kos_gpuinfo_user_begin[], kos_gpuinfo_user_end[], kos_gputri_user_begin[], kos_gputri_user_end[], kos_gpuscene_user_begin[], kos_gpuscene_user_end[], kos_gpucompute_user_begin[], kos_gpucompute_user_end[];

extern "C" const uint8_t kos_ls_user_begin[], kos_ls_user_end[];
extern "C" const uint8_t kos_logs_user_begin[], kos_logs_user_end[];
extern "C" const uint8_t kos_whoami_user_begin[], kos_whoami_user_end[], kos_adduser_user_begin[], kos_adduser_user_end[], kos_passwd_user_begin[], kos_passwd_user_end[], kos_su_user_begin[], kos_su_user_end[], kos_logout_user_begin[], kos_logout_user_end[];
extern "C" const uint8_t kos_pipes_user_begin[], kos_pipes_user_end[], kos_mkpipe_user_begin[], kos_mkpipe_user_end[], kos_rmpipe_user_begin[], kos_rmpipe_user_end[];
extern "C" const uint8_t kos_mqueues_user_begin[], kos_mqueues_user_end[], kos_mkmq_user_begin[], kos_mkmq_user_end[], kos_rmmq_user_begin[], kos_rmmq_user_end[];
extern "C" const uint8_t kos_mqsend_user_begin[], kos_mqsend_user_end[], kos_mqrecv_user_begin[], kos_mqrecv_user_end[];
extern "C" const uint8_t kos_hdainfo_user_begin[], kos_hdainfo_user_end[], kos_hdatone_user_begin[], kos_hdatone_user_end[];
extern "C" const uint8_t kos_audiodemo_user_begin[], kos_audiodemo_user_end[];
extern "C" const uint8_t kos_playwav_user_begin[], kos_playwav_user_end[];
extern "C" const uint8_t kos_playogg_user_begin[], kos_playogg_user_end[];
extern "C" const uint8_t kos_player_user_begin[], kos_player_user_end[];

struct BundledMediaApp { const char* name; const uint8_t* begin; const uint8_t* end; bool keyboard; };
static const BundledMediaApp kBundledMediaApps[] = {
    {"gfxtest", kos_gfxtest_user_begin, kos_gfxtest_user_end, false},
    {"gfxdemo", kos_gfxdemo_user_begin, kos_gfxdemo_user_end, false},
    {"cube3d", kos_cube3d_user_begin, kos_cube3d_user_end, false},
    {"audiodemo", kos_audiodemo_user_begin, kos_audiodemo_user_end, true},
    {"playwav", kos_playwav_user_begin, kos_playwav_user_end, true},
    {"playogg", kos_playogg_user_begin, kos_playogg_user_end, true},
    {"player", kos_player_user_begin, kos_player_user_end, false},
};
static const BundledMediaApp* bundled_media_app(const char* command) {
    for (const auto& demo : kBundledMediaApps)
        if (!kos::lib::String::strcmp(command, demo.name)) return &demo;
    return nullptr;
}
static bool is_read_applet(const char* name) {
    return kos::lib::String::strcmp(name, "cat") == 0 ||
           kos::lib::String::strcmp(name, "tree") == 0;
}

static bool is_file_applet(const char* name) {
    return is_read_applet(name) ||
           kos::lib::String::strcmp(name, "mkdir") == 0 ||
           kos::lib::String::strcmp(name, "mv") == 0 ||
           kos::lib::String::strcmp(name, "rm") == 0;
}

static bool is_monitor_applet(const char* name) {
    return kos::lib::String::strcmp(name, "top") == 0 ||
           kos::lib::String::strcmp(name, "process_monitor_app") == 0;
}

// Exact names of the applets RunIsolatedCommand starts in protected mode
static const char* const kBundledApplets[] = {
    "echo", "lscpu", "lshw", "hardware_info_app", "date", "free", "memtest",
    "fputest", "pwd", "ping", "ss", "mac", "ifconfig",
    "top", "process_monitor_app",                       // is_monitor_applet
    "cat", "tree", "mkdir", "mv", "rm",     // is_file_applet
};
static bool is_bundled_applet(const char* name) {
    for (const char* applet : kBundledApplets)
        if (kos::lib::String::strcmp(name, applet) == 0) return true;
    return false;
}

// Read exactly the same bytes and immutable reference used in the launcher.
struct VerifiedSystemImage {
    uint8_t* raw = nullptr;
    uint32_t bytes = 0;
    ~VerifiedSystemImage() { if (raw) kos::memory::Heap::Free(raw); }
};
static char read_system_image(const kos::lib::system_bin::Entry& entry,
                              VerifiedSystemImage& verified) {
    namespace bin = kos::lib::system_bin;
    const uint8_t* reference = nullptr;
    const uint8_t* end = nullptr;
    switch (entry.image) {
        case bin::Image::Portcheck:
#ifdef KOS_USER_PORTCHECK
            reference = kos_portcheck_user_begin; end = kos_portcheck_user_end;
#endif
            break;
        case bin::Image::Webserver:
#ifdef KOS_USER_PORTCHECK
            reference = kos_webserver_user_begin; end = kos_webserver_user_end;
#endif
            break;
        case bin::Image::HelloUser: reference = kos_hello_user_begin; end = kos_hello_user_end; break;
        case bin::Image::Traceroute: reference = kos_traceroute_user_begin; end = kos_traceroute_user_end; break;
        case bin::Image::Ipinfo: reference = kos_ipinfo_user_begin; end = kos_ipinfo_user_end; break;
        case bin::Image::Browser: reference = kos_browser_user_begin; end = kos_browser_user_end; break;
        case bin::Image::KCurses: reference = kos_kcurses_user_begin; end = kos_kcurses_user_end; break;
        case bin::Image::Help: reference = kos_help_user_begin; end = kos_help_user_end; break;
        case bin::Image::KccUser: reference = kos_kcc_user_begin; end = kos_kcc_user_end; break;
        case bin::Image::RunKcc: reference = kos_run_kcc_user_begin; end = kos_run_kcc_user_end; break;
        case bin::Image::Ps: reference = kos_ps_user_begin; end = kos_ps_user_end; break;
        case bin::Image::Threads: reference = kos_threads_user_begin; end = kos_threads_user_end; break;
        case bin::Image::Kill: reference = kos_kill_user_begin; end = kos_kill_user_end; break;
        case bin::Image::Suspend: reference = kos_suspend_user_begin; end = kos_suspend_user_end; break;
        case bin::Image::Resume: reference = kos_resume_user_begin; end = kos_resume_user_end; break;
        case bin::Image::Sleep: reference = kos_sleep_user_begin; end = kos_sleep_user_end; break;
        case bin::Image::Yield: reference = kos_yield_user_begin; end = kos_yield_user_end; break;
        case bin::Image::Netstats: reference = kos_netstats_user_begin; end = kos_netstats_user_end; break;
        case bin::Image::Rxsnap: reference = kos_rxsnap_user_begin; end = kos_rxsnap_user_end; break;
        case bin::Image::Cpustat: reference = kos_cpustat_user_begin; end = kos_cpustat_user_end; break;
        case bin::Image::Cpumodel: reference = kos_cpumodel_user_begin; end = kos_cpumodel_user_end; break;
        case bin::Image::Gfxinfo: reference = kos_gfxinfo_user_begin; end = kos_gfxinfo_user_end; break;
        case bin::Image::Logo: reference = kos_logo_user_begin; end = kos_logo_user_end; break;
        case bin::Image::LogoWindow: reference = kos_logo32_user_begin; end = kos_logo32_user_end; break;
        case bin::Image::Gfxinit: reference = kos_gfxinit_user_begin; end = kos_gfxinit_user_end; break;
        case bin::Image::Gfxclear: reference = kos_gfxclear_user_begin; end = kos_gfxclear_user_end; break;
        case bin::Image::Cursor: reference = kos_cursor_user_begin; end = kos_cursor_user_end; break;
        case bin::Image::Mousedbg: reference = kos_mousedbg_user_begin; end = kos_mousedbg_user_end; break;
        case bin::Image::Mousespace: reference = kos_mousespace_user_begin; end = kos_mousespace_user_end; break;
        case bin::Image::HdaInfo: reference = kos_hdainfo_user_begin; end = kos_hdainfo_user_end; break;
        case bin::Image::HdaTone: reference = kos_hdatone_user_begin; end = kos_hdatone_user_end; break;
        case bin::Image::Pipes: reference = kos_pipes_user_begin; end = kos_pipes_user_end; break;
        case bin::Image::Mkpipe: reference = kos_mkpipe_user_begin; end = kos_mkpipe_user_end; break;
        case bin::Image::Rmpipe: reference = kos_rmpipe_user_begin; end = kos_rmpipe_user_end; break;
        case bin::Image::Mqueues: reference = kos_mqueues_user_begin; end = kos_mqueues_user_end; break;
        case bin::Image::Mkmq: reference = kos_mkmq_user_begin; end = kos_mkmq_user_end; break;
        case bin::Image::Rmmq: reference = kos_rmmq_user_begin; end = kos_rmmq_user_end; break;
        case bin::Image::Mqsend: reference = kos_mqsend_user_begin; end = kos_mqsend_user_end; break;
        case bin::Image::Mqrecv: reference = kos_mqrecv_user_begin; end = kos_mqrecv_user_end; break;
        case bin::Image::Ls: reference = kos_ls_user_begin; end = kos_ls_user_end; break;
        case bin::Image::Logs: reference = kos_logs_user_begin; end = kos_logs_user_end; break;
        case bin::Image::Whoami: reference = kos_whoami_user_begin; end = kos_whoami_user_end; break;
        case bin::Image::Adduser: reference = kos_adduser_user_begin; end = kos_adduser_user_end; break;
        case bin::Image::Passwd: reference = kos_passwd_user_begin; end = kos_passwd_user_end; break;
        case bin::Image::Su: reference = kos_su_user_begin; end = kos_su_user_end; break;
        case bin::Image::Logout: reference = kos_logout_user_begin; end = kos_logout_user_end; break;
        case bin::Image::Gpuinfo: reference = kos_gpuinfo_user_begin; end = kos_gpuinfo_user_end; break;
        case bin::Image::Gpuscene: reference = kos_gpuscene_user_begin; end = kos_gpuscene_user_end; break;
        case bin::Image::Gpucompute: reference = kos_gpucompute_user_begin; end = kos_gpucompute_user_end; break;
        case bin::Image::Gputri: reference = kos_gputri_user_begin; end = kos_gputri_user_end; break;
        case bin::Image::Cpuquota: reference = kos_cpuquota_user_begin; end = kos_cpuquota_user_end; break;
        case bin::Image::Cpuadapt: reference = kos_cpuadapt_user_begin; end = kos_cpuadapt_user_end; break;
        case bin::Image::Cpuload: reference = kos_cpuload_user_begin; end = kos_cpuload_user_end; break;
    }
    const auto bytes = uint32_t((uintptr_t)end - (uintptr_t)reference);
    if (!reference || !bytes || bytes > KOS_KCC_USER_IMAGE_MAX) return KOS_HELP_INVALID;
    if (!kos::fs::g_fs_ptr) return KOS_HELP_MISSING;
    verified.raw = static_cast<uint8_t*>(kos::memory::Heap::Alloc(bytes));
    verified.bytes = bytes;
    if (!verified.raw) return KOS_HELP_UNKNOWN;
    uint32_t size = 0;
    const auto n = kos::fs::g_fs_ptr->ReadAt(entry.path, 0, verified.raw, bytes, &size);
    if (n < 0) return KOS_HELP_MISSING;
    if (uint32_t(n) != bytes || size != bytes ||
        !bin::TrustedBytes(verified.raw, size, reference, bytes)) return KOS_HELP_INVALID;
    return KOS_HELP_INSTALLED;
}

#ifndef KOS_BUILD_APPS
// A fixed manifest-verified image performs all load in CPL3. The shell broker
// snapshots credentials, bounded parameters and a common deadline. It creates
// no kernel load thread and does not wait for the detached children.
static int32_t run_cpu_load(const kos::lib::system_bin::Entry& entry,int32_t argc,
                            const char* const* argv,char* out,uint32_t capacity,
                            int32_t* code,bool foreground) {
    auto reply=[&](const char* msg,int32_t rc) {
        if (code) *code=rc;
        if (out && capacity) {
            uint32_t n=0; while(n+1<capacity && msg[n]) { out[n]=msg[n]; ++n; } out[n]=0;
        } else TTY::Write(msg);
        return rc ? -2 : 0;
    };
    if (!foreground || out || capacity) return reply("cpuload: use an authenticated terminal\n",1);
    kos::process::Cpu0Scope cpu0;
    auto* scheduler=kos::process::g_scheduler;
    const auto* service=kos::services::GetUserService();
    const auto* user=service ? service->CurrentUser() : nullptr;
    if (!scheduler || !scheduler->IsSchedulingEnabled() || !user) return reply("cpuload: session unavailable\n",1);
    VerifiedSystemImage image;
    if (read_system_image(entry,image)!=KOS_HELP_INSTALLED)
        return reply("cpuload: install matching /bin/cpuload.uelf from the new seed image\n",1);
    constexpr char usage[]="Usage: cpuload THREADS SECONDS [BURST] [fg] | cpuload stop\n"
        "1..16 workers total; 1..3600 seconds; burst 0..600 s. fg bypasses background quota.\n";
    if (argc==2 && (kos_load_equal(argv[1],"--help") || kos_load_equal(argv[1],"-h"))) return reply(usage,0);
    kos_cpuload_options_t options{};
    if (!kos_cpuload_parse(argc,argv,&options)) return reply(usage,1);
    char line[128];
    if (options.stop) {
        uint32_t stopped=scheduler->CancelCpuLoads(user->uid);
        kos::sys::snprintf(line,sizeof(line),"cpuload: stopped %u Ring 3 workers\n",stopped);
        return reply(line,0);
    }
    kos::process::UserProcessContext context{};
    context.BindIdentity(user->uid,user->gid,user->name);
    context.session_epoch=kos::process::g_message_queue_manager?kos::process::g_message_queue_manager->ProtectedEpoch(context.uid):0;
    context.load_duration=options.seconds*KOS_CPULOAD_HZ;
    context.load_burst=options.burst*KOS_CPULOAD_HZ;
    context.load_background=options.background;
    const auto cpus=kos::arch::x86::smp::OnlineCount();
    if (!cpus) return reply("cpuload: no online CPU\n",1);
    kos::lib::UserElf workers[KOS_CPULOAD_MAX_WORKERS];
    const char* worker_args[]={"cpuload"};
    for (uint32_t i=0;i<options.workers;++i)
        if (workers[i].Prepare(image.raw,image.bytes,1,worker_args)!=kos::lib::UserElfResult::Ok)
            return reply("cpuload: cannot allocate workers\n",1);
    context.load_start=scheduler->GetCurrentTick();
    uint32_t ids[KOS_CPULOAD_MAX_WORKERS]{},started=0;
    for (;started<options.workers;++started) {
        // Its only syscalls (load step, sleep, exit) are safe on any CPU:
        // placed at start on the least loaded CPU (#322), and free to move
        // between CPUs at user-mode boundaries (#324)
        ids[started]=workers[started].Start("cpuload",false,kos::process::affinity::kMigrate,&context);
        if (!ids[started]) break;
    }
    if (started!=options.workers) {
        for (uint32_t i=0;i<started;++i) scheduler->KillTask(ids[i]);
        return reply("cpuload: worker limit or resources unavailable; start rolled back\n",1);
    }
    char bursts[32]="";
    if (options.burst) kos::sys::snprintf(bursts,sizeof(bursts),", in bursts of %u s",options.burst);
    kos::sys::snprintf(line,sizeof(line),"cpuload: %u %s threads for %u s%s (Ring 3)\n",
                        started,options.background?"background":"foreground",options.seconds,bursts);
    kos::lib::serial_write(line);
    return reply(line,0);
}
#endif

// Fallback route metadata is kept beside the human-facing command sheet.
// Manifest entries always take precedence, so migrating a utility needs no
// independent status edit. The remaining AUTO routes use the actual launcher.
enum class HelpRoute { AUTO, SHELL_BOTH, SHELL_TEXT, SHELL_GUI, LEGACY,
                       EMBEDDED, STUB, PRIVATE, ROOT_SHELL };
struct HelpRouteEntry { const char* name; HelpRoute route; };
static constexpr HelpRouteEntry kHelpRoutes[] = {
#define KOS_HELP_ENTRY(name, category, requirements, purpose, usage, example, route) {name, HelpRoute::route},
#include "../../user/help_catalog.inc"
#undef KOS_HELP_ENTRY
};
static constexpr unsigned kHelpCatalogCount = sizeof(kHelpRoutes) / sizeof(kHelpRoutes[0]);
static_assert(sizeof(KOS_HELP_SNAPSHOT_PREFIX) + kHelpCatalogCount <= kos::lib::UserElf::kMaxArgBytes,
              "Help catalog snapshot exceeds the bounded argv slot");

static void build_help_snapshot(char* snapshot, uint32_t uid, bool graphical) {
    namespace bin = kos::lib::system_bin;
    // At most one read per registered executable, including aliases.
    char states[bin::Count]{};
    const char* prefix = KOS_HELP_SNAPSHOT_PREFIX;
    while (*prefix) *snapshot++ = *prefix++;
    for (unsigned i = 0; i < kHelpCatalogCount; ++i) {
        const auto& row = kHelpRoutes[i];
        const auto installed = bin::Resolve(row.name, false);
        char state = KOS_HELP_UNKNOWN;
        if (installed.match == bin::Match::Found) {
            const auto& e = *installed.entry;
            const auto index = unsigned(installed.entry - bin::Manifest);
            if (!states[index]) {
                if (!e.enabled) states[index] = KOS_HELP_DISABLED;
                else {
                    VerifiedSystemImage image;
                    states[index] = read_system_image(e, image);
                }
            }
            state = states[index];
            if (state == KOS_HELP_INSTALLED) {
                if (e.capability == bin::Capability::SessionControl && graphical) state = KOS_HELP_OTHER_CONSOLE;
                else if (uid != 0 && (e.capability == bin::Capability::RootTcpDiagnostic ||
                                       e.capability == bin::Capability::LogRead)) state = KOS_HELP_ROOT;
                else if (!bin::Equal(row.name, e.name)) state = KOS_HELP_ALIAS;
            }
        } else if (installed.match == bin::Match::Missing) {
            switch (row.route) {
                case HelpRoute::STUB: state = KOS_HELP_STUB; break;
                case HelpRoute::LEGACY: state = KOS_HELP_LEGACY; break;
                case HelpRoute::PRIVATE: state = KOS_HELP_PRIVATE; break;
                case HelpRoute::EMBEDDED: state = KOS_HELP_EMBEDDED; break;
                case HelpRoute::ROOT_SHELL: state = uid == 0 ? KOS_HELP_SHELL : KOS_HELP_ROOT; break;
                case HelpRoute::SHELL_BOTH: state = bin::IsShellAlias(row.name) ? KOS_HELP_SHELL_ALIAS : KOS_HELP_SHELL; break;
                case HelpRoute::SHELL_TEXT:
                    state = graphical ? KOS_HELP_OTHER_CONSOLE :
                            (uid != 0 && bin::Equal(row.name, "adduser") ? KOS_HELP_ROOT : KOS_HELP_SHELL);
                    break;
                case HelpRoute::SHELL_GUI: state = graphical ? KOS_HELP_SHELL : KOS_HELP_OTHER_CONSOLE; break;
                case HelpRoute::AUTO:
                    if (is_bundled_applet(row.name) || bundled_media_app(row.name)) state = KOS_HELP_EMBEDDED;
                    break;
            }
        }
        *snapshot++ = state;
    }
    *snapshot = 0;
}

#ifndef KOS_BUILD_APPS
static bool diagnostic_hostname(const char* name) {
    unsigned length = 0, label = 0;
    bool letter = false;
    for (; name[length] && length < 253; ++length) {
        const char c = name[length];
        if (c == '.') {
            if (!label || name[length - 1] == '-') return false;
            label = 0;
            continue;
        }
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!(alpha || (c >= '0' && c <= '9') || (c == '-' && label))) return false;
        letter |= alpha;
        if (++label > 63) return false;
    }
    return !name[length] && length && letter && name[length - 1] != '-';
}
#endif

#ifdef KOS_USER_NET_PRIVATE
#ifdef KOS_USER_NET_WEB
static constexpr char kRunCombinedNet[] = "run-net-user";
#else
static constexpr char kRunCombinedNet[] = "run-net-private-user";
#endif
#endif
#ifdef KOS_USER_TCP_CLIENT
#ifdef KOS_USER_NET_WEB
static constexpr char kRunTcpClient[] = "run-tcp-web-user";
#else
static constexpr char kRunTcpClient[] = "run-tcp-private-client";
#endif
#endif

struct PrivateExecDispatch {
    kos_user_exec_request_t request{};
    kos::process::UserProcessContext caller{};
};

static int32_t run_isolated_program(bool build, bool direct, int32_t argc, const char* const* argv,
                                char* out, uint32_t capacity, int32_t* code, bool bundled = false,
                                bool foreground = false,

                                const BundledMediaApp* media_app = nullptr,
                                [[maybe_unused]] uint8_t tcp_local_role = 0xff,
                                const kos::lib::system_bin::Entry* system_bin = nullptr,
                                PrivateExecDispatch* exec_dispatch = nullptr,
                                const kos::process::UserProcessContext* exec_caller = nullptr,
                                uint32_t* session_change = nullptr) {
    auto output = [&](const char* text, uint32_t n) {
        if (out && capacity) {
            if (n >= capacity) n = capacity - 1;
            for (uint32_t i = 0; i < n; ++i) out[i] = text[i];
            out[n] = 0;
        } else for (uint32_t i = 0; i < n; ++i) TTY::PutChar(text[i]);
    };
    auto failure = [&](const char* text) -> int32_t {
        uint32_t n = 0;
        while (text[n]) ++n;
        output(text, n);
        if (code) *code = 1;
        return -2;
    };
    // A build grant is possible only for the compiled manifest's compiler,
    // never from argv[0], the target file's basename, or a private ELF.
    const bool trusted_compiler = system_bin &&
        system_bin->capability == kos::lib::system_bin::Capability::ProjectCompiler &&
        system_bin->image == kos::lib::system_bin::Image::KccUser;
    if (build != trusted_compiler) return failure("Ring 3: invalid compiler launch role\n");
    const bool exec_frontend = system_bin &&
        system_bin->capability == kos::lib::system_bin::Capability::PrivateExec &&
        system_bin->image == kos::lib::system_bin::Image::RunKcc;
    if (exec_frontend != bool(exec_dispatch) ||
        (exec_caller && (build || bundled || system_bin || !direct || media_app || tcp_local_role != 0xff)))
        return failure("Ring 3: invalid execution broker role\n");
    if (!kos::fs::g_fs_ptr) return failure("Ring 3: no mounted filesystem\n");
    kos::process::Cpu0Scope cpu0;
    const auto* user_service = kos::services::GetUserService();
    const auto* user = user_service ? user_service->CurrentUser() : nullptr;
    auto* scheduler = kos::process::g_scheduler;
    if (!user || !scheduler || !scheduler->IsSchedulingEnabled())
        return failure("Ring 3: an authenticated session and scheduler are required\n");
    if (build ? (argc != 5 || kos::lib::String::strcmp(argv[1], "--project") ||
                            kos::lib::String::strcmp(argv[2], "-o")) : argc < (direct ? 1 : 2))
        return failure("Ring 3: invalid isolated project command\n");

    // The verified frontend may request only a private marked executable.
    // Use the immutable authenticated caller snapshot, not credentials from
    // a child, and fail if the signed-in session has changed in the meantime.
    if (exec_caller && (user->uid != exec_caller->uid || user->gid != exec_caller->gid))
        return failure("Ring 3: session changed during execution request\n");
    const auto* cwd = exec_caller ? exec_caller->cwd : kos::sys::table()->cwd;
    if (!cwd || !*cwd) cwd = "/";
    kos::process::UserProcessContext context{};
    if (exec_caller) {
        context.uid = exec_caller->uid;
        context.gid = exec_caller->gid;
        for (uint32_t i=0;i<sizeof(context.user_name);++i)
            context.user_name[i]=exec_caller->user_name[i];
    } else {
        context.BindIdentity(user->uid,user->gid,user->name);
    }
    context.pipe_epoch=exec_caller?exec_caller->pipe_epoch:(kos::process::g_pipe_manager?kos::process::g_pipe_manager->ProtectedEpoch(context.uid):0);
    context.mq_epoch=exec_caller?exec_caller->mq_epoch:(kos::process::g_message_queue_manager?kos::process::g_message_queue_manager->ProtectedEpoch(context.uid):0);
    context.session_epoch=exec_caller?exec_caller->session_epoch:context.mq_epoch;
#ifdef KOS_USER_DNS_PRIVATE
    if (kos::lib::String::strcmp(argv[0], "run-dns-user") == 0
#ifdef KOS_USER_NET_PRIVATE
        || kos::lib::String::strcmp(argv[0], kRunCombinedNet) == 0
#endif
    ) {
        if (!foreground || out || capacity || build || direct || bundled || user->uid != 0 ||
            kos::kernel::LegacyExecutionEnabled())
            return failure("DNS private: root foreground protected shell required\n");
        context.grant_dns_fixture = true; // kernel-only grant; never inferred from ELF or arguments
    }
#endif
#if defined(KOS_USER_TCP_LOCAL) || defined(KOS_USER_TCP_E1000) || defined(KOS_USER_TCP_CLIENT)
    if (tcp_local_role != 0xff) {
#ifdef KOS_USER_PORTCHECK
        return failure("TCP application: portcheck-only diagnostic image\n");
#endif
        if (!foreground || out || capacity || build || direct || bundled || user->uid != 0 ||
            kos::kernel::LegacyExecutionEnabled())
            return failure("TCP application: root foreground protected shell required\n");
        context.tcp_fixture_peer = tcp_local_role;
    }
#endif
    // Previous embedded applets keep their own launcher policy. Installed
    // utilities never inherit those name-based roles; capabilities come only
    // from their compiled manifest and successful image verification.
    const bool embedded_applet = bundled && !system_bin;
    const bool directory_read = system_bin && system_bin->image == kos::lib::system_bin::Image::Ls &&
        system_bin->capability == kos::lib::system_bin::Capability::DirectoryRead;
    // logs (kernel/docs/logs.md): reads /var/log as root. Its window or
    // kcurses panel stays until the user closes it; --text, --summary,
    // --help and captured output print and keep the time limit.
    const bool log_read = system_bin && system_bin->image == kos::lib::system_bin::Image::Logs &&
        system_bin->capability == kos::lib::system_bin::Capability::LogRead;
    const bool log_view = log_read &&
        kos_logs_view_allowed(argc, argv, foreground, out || capacity);
    context.grant_admin_file_read = embedded_applet && user->uid == 0 && is_read_applet(argv[0]);
    if (!normalize_abs_path(cwd, "/", context.cwd, sizeof(context.cwd)))
        return failure("Ring 3: working directory does not fit\n");
#ifndef KOS_BUILD_APPS
    const auto term = kos::gfx::Terminal::ThreadTerminal(scheduler->GetCurrentTask()->task_id);
    const auto window = kos::gfx::Terminal::WindowOf(term);
    if (exec_caller && (term != exec_caller->terminal ||
        (term >= 0 && window != exec_caller->terminal_window)))
        return failure("Ring 3: terminal changed during execution request\n");
    if (term >= 0 && window) { context.terminal = term; context.terminal_window = window; }
#endif
    const bool monitor = embedded_applet && is_monitor_applet(argv[0]);
    const bool ping = embedded_applet && kos::lib::String::strcmp(argv[0], "ping") == 0;
    const bool trace = system_bin &&
        system_bin->capability == kos::lib::system_bin::Capability::TraceDiagnostic;
    const bool portcheck = system_bin &&
        system_bin->capability == kos::lib::system_bin::Capability::RootTcpDiagnostic;
    // webserver (#615, kernel/docs/tcp-server-listen.md): the TcpWebServer
    // role, its listener serving until it is done or Ctrl+C stops it
    const bool webserver = system_bin &&
        system_bin->capability == kos::lib::system_bin::Capability::TcpServer;
    const bool webserver_serving = webserver && foreground && !out && !capacity && argc >= 2 &&
        (kos::lib::String::strcmp(argv[1], "listen") == 0 || kos::lib::String::strcmp(argv[1], "selftest") == 0 ||
         kos::lib::String::strcmp(argv[1], "serve") == 0 || kos::lib::String::strcmp(argv[1], "cert") == 0);
    // The offline browser uses the ordinary per-process graphics ABI.
    // Its manifest grants no file, network, terminal input or other role.
    const bool browser = system_bin && system_bin->image == kos::lib::system_bin::Image::Browser;
    const bool sleeping = system_bin && system_bin->image == kos::lib::system_bin::Image::Sleep;
    const bool cpumodel = system_bin && system_bin->image == kos::lib::system_bin::Image::Cpumodel;
    const bool gpuinfo = system_bin && system_bin->capability == kos::lib::system_bin::Capability::GpuInventory;
    const bool gpucompute = system_bin && system_bin->capability == kos::lib::system_bin::Capability::GpuCompute;
    const bool private_graphics = system_bin && (system_bin->image == kos::lib::system_bin::Image::Gputri || system_bin->image == kos::lib::system_bin::Image::Gpuscene || system_bin->image == kos::lib::system_bin::Image::LogoWindow || system_bin->image == kos::lib::system_bin::Image::Gfxinit || system_bin->image == kos::lib::system_bin::Image::Gfxclear);
    const bool cpuadmin = system_bin && system_bin->capability == kos::lib::system_bin::Capability::CpuAdmin;
    const bool cpustat = system_bin && system_bin->image == kos::lib::system_bin::Image::Cpustat &&
                         system_bin->capability == kos::lib::system_bin::Capability::CpuTelemetry;
    kos_cpustat_options_t cpu_options{};
    const bool cpu_options_ok = cpustat && kos_cpustat_parse(argc, argv, &cpu_options);
    // ipinfo (#444): its own verified image, since it links TLS for RDAP
    const bool ipinfo = system_bin && system_bin->capability == kos::lib::system_bin::Capability::Ipinfo;
    // Its report stays in a window or a panel until the user closes it;
    // ipinfo --text and captured output keep the time limit
    const bool ipinfo_view = ipinfo && argc == 2 && foreground && !out && !capacity;
    context.grant_ping = ping;
    context.grant_mac_status = embedded_applet && kos::lib::String::strcmp(argv[0], "mac") == 0;
    const bool help = system_bin && system_bin->image == kos::lib::system_bin::Image::Help;
    const bool hdatone = system_bin && system_bin->image == kos::lib::system_bin::Image::HdaTone;
    const bool session_control = system_bin && system_bin->capability == kos::lib::system_bin::Capability::SessionControl;
    const bool account_admin = session_control || (system_bin && system_bin->capability == kos::lib::system_bin::Capability::AccountAdmin);
    const bool mqrecv = system_bin && system_bin->image == kos::lib::system_bin::Image::Mqrecv;
    const bool curses = system_bin && !help &&
        system_bin->capability == kos::lib::system_bin::Capability::ForegroundConsole;
    // Only the foreground shell lends its terminal to a user program.
    // IDE builds and callers capturing output retain their non-interactive ABI.
    const bool interactive = foreground && !build && (!bundled || curses || hdatone || mqrecv || account_admin || (help && argc == 1) || (media_app && media_app->keyboard)) && !(out && capacity);
    context.stream_stdout = interactive || (bundled && (media_app || hdatone || mqrecv || account_admin || browser || help || directory_read || log_read || is_file_applet(argv[0]) || monitor || ping || trace || ipinfo || portcheck || webserver || cpustat || cpumodel || cpuadmin || gpuinfo || private_graphics || gpucompute ||
        kos::lib::String::strcmp(argv[0], "lshw") == 0 ||
        kos::lib::String::strcmp(argv[0], "hardware_info_app") == 0));
    context.grant_stdin = (interactive && !curses && !help) || ((monitor || ping || trace || portcheck || ipinfo) && !(out && capacity)) || log_view;
    context.grant_mq_escape = mqrecv && context.grant_stdin;
#ifndef KOS_BUILD_APPS
    // Desktop launchers queue the installed applet into a dedicated shell.
    // Captured output and unattached GUI contexts cannot draw a panel.
    // ipinfo's report panel (a text console); on the desktop it opens a window
    // logs: the same panel in a text console, a window on the desktop
    context.grant_top_panel = (monitor || ((portcheck || ipinfo || log_view) && !kos::gfx::IsAvailable())) &&
        context.grant_stdin && (context.terminal >= 0 || (foreground && !kos::gfx::IsAvailable()));
#endif
    char path[KOS_SC_CWD_CAPACITY];
    if ((build || !bundled) && (!normalize_abs_path(argv[build ? 3 : (direct ? 0 : 1)], context.cwd, path, sizeof(path)) ||
        !kos::lib::UserBuildPathAllowed(path, context.uid)))
        return failure("Ring 3: choose a .uelf output under /home/users/<UID>\n");

    VerifiedSystemImage verified;
    if (system_bin) {
        const auto status = read_system_image(*system_bin, verified);
        if (status != KOS_HELP_INSTALLED) {
            char msg[160];
            kos::sys::snprintf(msg, sizeof(msg), "%s: install matching %s from the new seed image\n",
                               system_bin->name, system_bin->path);
            return failure(msg);
        }
    }

    // Capture full GPU diagnostics once in the launcher (ordinary thread
    // context, not an IRQ), then permit only the verified reader to copy them.
    static_assert(sizeof(kos_gpu_report_t)<=4096, "GPU report exceeds uaccess");
    struct Inventory {
        kos_gpu_report_t* report=nullptr;
        ~Inventory(){ if(report)kos::memory::Heap::Free(report); }
    } inventory;
    if(gpuinfo && context.uid!=0xffffffffu && argc==1) {
        inventory.report=static_cast<kos_gpu_report_t*>(kos::memory::Heap::Alloc(sizeof(kos_gpu_report_t)));
        if(!inventory.report)return failure("gpuinfo: out of memory\n");
        *inventory.report={};
        inventory.report->info.struct_size=sizeof(kos_gpu_info_t);
        namespace gpu=kos::drivers::gpu::virtio_gpu;
        if(gpu::VirtioGpuDriver::Query(&inventory.report->info)!=0)
            return failure("gpuinfo: inventory unavailable\n");
        kos::drivers::gpu::gfx3d_device::DescribeSelection([](void* ptr,const char* line){
            kos_gpu_report_append(static_cast<kos_gpu_report_t*>(ptr),line);
        },inventory.report);
        kos::gfx::gpu::DescribePciInventory([](void* ptr,const char* line){
            kos_gpu_report_append(static_cast<kos_gpu_report_t*>(ptr),line);
        },inventory.report);
        gpu::VirtioGpuDriver::Describe([](void* ptr,const char* line){
            kos_gpu_report_append(static_cast<kos_gpu_report_t*>(ptr),line);
        },inventory.report);
        context.gpu_report=inventory.report;
    }

    // Only the verified image receives the exact bounded recipe; no grant
    // for a malformed command, capture invocation, or missing identity.
    if(gpucompute && context.uid!=0xffffffffu && foreground && !out && !capacity) {
        kos_gpu_compute_request_t req{};
        if(kos_gpu_compute_parse(argc,argv,&req))context.gpu_compute=req;
    }
    // Cursor changes are never granted to arbitrary executables, captured
    // output, queued desktop launchers or a text-only shell.
    if (system_bin && system_bin->capability == kos::lib::system_bin::Capability::CursorAdmin &&
        context.uid == 0 && foreground && !out && !capacity &&
        context.terminal >= 0 && context.terminal_window) {
        const auto op=kos_cursor_parse(argc,argc>1?argv[1]:nullptr,argc>2?argv[2]:nullptr);
        if(kos_cursor_mutation(op))context.cursor_change=op;
    }

    if (system_bin && system_bin->capability == kos::lib::system_bin::Capability::MouseAdmin &&
        context.uid == 0 && foreground && !out && !capacity &&
        context.terminal >= 0 && context.terminal_window) {
        auto r=kos_mouse_parse(argc,argc>1?argv[1]:nullptr,argc>2?argv[2]:nullptr,argc>3?argv[3]:nullptr);
        if(kos_mouse_mutation(r)) {
            context.mouse_epoch=kos::ui::MouseSessionEpoch(context.uid);
            if(context.mouse_epoch)context.mouse_request=r;
        }
    }

    // Only the integrity-verified applet gets an exact, kernel-parsed
    // request. No raw action, target or quota value is accepted by the ABI.
    if (cpuadmin && context.uid != 0xffffffffu) {
        kos_cpu_admin_request_t req{};
        kos_cpu_admin_parse(system_bin->image == kos::lib::system_bin::Image::Cpuadapt,
                            argc, argv, &req);
        if (!kos_cpu_admin_mutates(req.op) || (context.uid == 0 && foreground && !out && !capacity))
            context.cpu_admin = req;
    }

    // Same root-only read policy as the former embedded ls. Only the verified
    // directory listing image gets this read-only grant.
    if (directory_read && user->uid == 0) context.grant_admin_file_read = true;
    // The system log is root's to read, as with cat; only this verified image
    if (log_read && user->uid == 0) context.grant_admin_file_read = true;

    // Same root-only read policy as cat; the image has already been verified.
    if (cpumodel && user->uid == 0 && argc == 3 && kos::lib::String::strcmp(argv[1], "file") == 0)
        context.grant_admin_file_read = true;

    // Only the verified help ELF receives this bounded read-only launch snapshot.
    char help_snapshot[sizeof(KOS_HELP_SNAPSHOT_PREFIX) + kHelpCatalogCount];
    const char* help_argv[4];
    uint32_t help_argc = 0;
    if (help) {
        build_help_snapshot(help_snapshot, context.uid, context.terminal >= 0);
        help_argv[help_argc++] = argv[0];
        if (argc == 2) help_argv[help_argc++] = argv[1];
        else if (argc > 2) { help_argv[help_argc++] = "--invalid"; help_argv[help_argc++] = "--invalid"; }
        // An invalid command uses a marker argument instead of an unbounded
        // user-supplied list; help still emits its usual usage error.
        help_argv[help_argc++] = help_snapshot;
    }

    // Resolve only the destination of the trusted applet, before entering
    // Ring 3. No new resolver syscall, privileges, or results from the child.
#ifndef KOS_BUILD_APPS
    const char* trace_host = nullptr;
    uint32_t destination_ip = 0;
    char resolved_address[16];
    const char* resolved_argv[kos::lib::command_line::MaxArgs];
    kos_trace_options_t trace_options{};
    struct TracePresentation {
        uint32_t token = 0;
        ~TracePresentation() { if (token) kos::ui::routemap::FinishTracked(token); }
    } presentation;
    if (trace && kos_trace_parse(argc, argv, &trace_options)) trace_host = trace_options.host;
    unsigned ping_count = 0;
    const char* host = ping ? kos_ping_target(argc, argv, &ping_count) : trace_host;
    if (host) {
        if (!kos::net::stack::ParseIp(host, &destination_ip)) {
            if (!diagnostic_hostname(host))
                return failure(ping ? "ping: invalid hostname or IPv4 address\n"
                                    : "traceroute: invalid hostname or IPv4 address\n");
            if (!kos::net::stack::Resolve(host, &destination_ip, 1500))
                return failure(ping ? "ping: could not resolve hostname (DNS A)\n"
                                    : "traceroute: could not resolve hostname (DNS A)\n");
        }
        if (trace_host) context.trace_ip = destination_ip;
        kos::net::stack::FormatIp(destination_ip, resolved_address);
        for (int32_t i = 0; i < argc; ++i) resolved_argv[i] = argv[i];
        resolved_argv[argc - 1] = resolved_address;
    }
    // ipinfo: the launcher asks every question about the target itself; the
    // applet only reads the report of this launch (KOS_SC_IPINFO_REPORT)
    struct IpinfoReport {
        kos_ipinfo_t* report = nullptr;
        ~IpinfoReport() { if (report) kos::memory::Heap::Free(report); }
    } ipinfo_report;
    // ipinfo HOST, or ipinfo --text HOST (plain lines, no window or panel)
    const char* ipinfo_target = ipinfo && (argc == 2 || (argc == 3 && kos::lib::String::strcmp(argv[1], "--text") == 0))
                                ? argv[argc - 1] : nullptr;
    if (ipinfo_target && kos::net::ipinfo::Valid(ipinfo_target)) {
        ipinfo_report.report = static_cast<kos_ipinfo_t*>(kos::memory::Heap::Alloc(sizeof(kos_ipinfo_t)));
        if (!ipinfo_report.report) return failure("ipinfo: out of memory\n");
        if (!(out && capacity)) {
#ifdef KOS_USER_PORTCHECK
            constexpr char asking[] = "ipinfo: asking DNS, RDAP and WHOIS...\n";
#else
            constexpr char asking[] = "ipinfo: asking DNS...\n";
#endif
            output(asking, sizeof(asking) - 1);
        }
        kos::net::ipinfo::Asker asker{
            [](void*, const char* name, uint16_t qtype, uint16_t* id, uint8_t* answer, uint32_t cap) {
                return kos::net::stack::QueryDns(name, qtype, id, answer, cap, 1500);
            },
            nullptr,
            [] { return (uint32_t)(kos::net::stack::NowUs() / 1000u); },
            [](const char* cc) -> const char* {
                for (uint32_t i = 0; i < kos::ui::worldmap::kCountryCount; ++i)
                    if (kos::ui::worldmap::kCountries[i].code[0] == cc[0] && kos::ui::worldmap::kCountries[i].code[1] == cc[1])
                        return kos::ui::worldmap::kCountries[i].name;
                return nullptr;
            },
            12000,
        };
        const bool network = kos::net::stack::IsReady();
        // WHOIS (#444): this launcher's own TCP to port 43 of public servers,
        // never the applet's. TCP needs a trusted entropy source (random
        // ports and sequence numbers): without one, say so instead of trying.
        uint32_t whois_flags = KOS_IPINFO_WHOIS_OFF;
        struct WhoisBuffer {
            uint8_t* bytes = nullptr;
            ~WhoisBuffer() { if (bytes) kos::memory::Heap::Free(bytes); }
        } whois_buffer;
#ifdef KOS_USER_PORTCHECK
        constexpr uint32_t kWhoisCapacity = 16 * 1024;
        uint32_t probe = 0;
        if (kos::kernel::entropy::ReadSeed(reinterpret_cast<uint8_t*>(&probe), sizeof probe) != KOS_SC_OK) {
            whois_flags = KOS_IPINFO_WHOIS_NO_ENTROPY;
        } else if ((whois_buffer.bytes = static_cast<uint8_t*>(kos::memory::Heap::Alloc(kWhoisCapacity)))) {
            whois_flags = 0;
            asker.whois = [](void* ctx, uint32_t server, const char* query, uint8_t* answer, uint32_t cap,
                             uint32_t timeout_ms) {
                return kos::net::tcp_ipv4::WhoisExchange(*static_cast<uint32_t*>(ctx), server, query, answer,
                                                         cap, timeout_ms);
            };
            asker.whois_buffer = whois_buffer.bytes;
            asker.whois_capacity = kWhoisCapacity;
            asker.whois_budget_ms = 15000;
            asker.rdap = true;               // the applet's own RDAP, to the servers chosen here
        }
        kos::kernel::entropy::Wipe(&probe, sizeof probe);
        uint32_t caller = scheduler->GetCurrentTask()->task_id;
        asker.ctx = &caller;                   // the DNS query ignores it
#endif
        kos::net::ipinfo::Collect(ipinfo_target, asker, *ipinfo_report.report);     // without a network nothing answers
        ipinfo_report.report->have |= whois_flags;
        if (!network) ipinfo_report.report->have |= KOS_IPINFO_NO_NETWORK;
        context.ipinfo = ipinfo_report.report;
#ifdef KOS_USER_PORTCHECK
        // RDAP (#444) and the target's certificate (#445): the applet may
        // connect to the servers chosen above and to the target's first
        // address, port 443, and nowhere else (user_syscall.cpp, OpenMailboxIpinfo)
        const kos_ipinfo_t& planned = *ipinfo_report.report;
        const uint32_t target = planned.address_count && !(planned.have & KOS_IPINFO_PRIVATE) &&
                                !kos::net::ipinfo::IsPrivate(planned.addresses[0]) ? planned.addresses[0] : 0;
        if (!kos::kernel::LegacyExecutionEnabled() && network &&
            (planned.rdap_domain.server || planned.rdap_network.server || target)) {
            context.ipinfo_servers[0] = planned.rdap_domain.server;
            context.ipinfo_servers[1] = planned.rdap_network.server;
            context.ipinfo_servers[2] = target;
            context.tcp_fixture_peer = kos::process::UserProcessContext::TcpIpinfo;
        }
#else
        ipinfo_report.report->have |= KOS_IPINFO_RDAP_OFF;
#endif
    }
#endif
    kos::lib::UserElf program;
    kos::lib::UserElfResult prepared;
    if (help) {
        prepared = program.Prepare(verified.raw, verified.bytes, help_argc, help_argv);
        kos::memory::Heap::Free(verified.raw);
        verified.raw = nullptr;
    } else if (system_bin && log_read && !log_view) {
        const char* plain_argv[kos::lib::command_line::MaxArgs];
        kos_logs_plain_args(argc, argv, plain_argv);
        prepared = program.Prepare(verified.raw, verified.bytes, argc, plain_argv);
        kos::memory::Heap::Free(verified.raw);
        verified.raw = nullptr;
    } else if (system_bin) {
#ifndef KOS_BUILD_APPS
        prepared = program.Prepare(verified.raw, verified.bytes, argc, host ? resolved_argv : argv);
#else
        prepared = program.Prepare(verified.raw, verified.bytes, argc, argv);
#endif
        kos::memory::Heap::Free(verified.raw);
        verified.raw = nullptr;
    } else if (media_app) {
        prepared = program.Prepare(media_app->begin, (uint32_t)((uintptr_t)media_app->end - (uintptr_t)media_app->begin), argc, argv);
    } else if (bundled) {
        const uint32_t bytes = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
#ifndef KOS_BUILD_APPS
        prepared = program.Prepare(kos_hello_user_begin, bytes, argc, host ? resolved_argv : argv);
#else
        prepared = program.Prepare(kos_hello_user_begin, bytes, argc, argv);
#endif
    } else {
        auto* raw = static_cast<uint8_t*>(kos::memory::Heap::Alloc(KOS_KCC_USER_IMAGE_MAX));
        if (!raw) return failure("Ring 3: out of memory\n");
        uint32_t file_size = 0;
        const auto read = kos::fs::g_fs_ptr->ReadAt(path, 0, raw, KOS_KCC_USER_IMAGE_MAX, &file_size);
        if (read <= 0 || uint32_t(read) != file_size || !kos::lib::UserElf::HasKccMarker(raw, file_size)) {
            kos::memory::Heap::Free(raw);
            return failure("Ring 3: missing or unmarked KCC build; rebuild with F5\n");
        }
        prepared = program.Prepare(raw, file_size, direct ? argc : argc - 1, direct ? argv : argv + 1);
        kos::memory::Heap::Free(raw);
    }
    if (prepared != kos::lib::UserElfResult::Ok)
        return failure("Ring 3: isolated ELF preparation failed\n");
    // Only the verified and prepared compiler gets the original, normalized
    // per-process publication target. The syscall still validates UID and
    // ELF marker and refuses any other file or an unmarked existing output.
    if (build)
        for (uint32_t i = 0; (context.build_target[i] = path[i]); ++i) {}
    // A verified, prepared demo may borrow only its own foreground terminal.
    // Output capture and background/programmatic launch cannot obtain a panel.
    if ((curses || help) && interactive && !out && !capacity) {
        context.grant_stdin = true;
#ifndef KOS_BUILD_APPS
        context.grant_top_panel = context.terminal >= 0 || !kos::gfx::IsAvailable();
#endif
    }
    // No interpreter/compiler/system role can be inherited by the requested
    // user program. Only the verified frontend gets a one-shot exec request.
    context.grant_exec_request = exec_frontend;
    // A foreground sleeper borrows cancellation only, not terminal input.
    // WaitUser blocks until exit/reaping or the bounded deadline, without
    // polling screen output on every tick.
    context.grant_cancel = (sleeping || cpustat || cpumodel || cpuadmin || private_graphics || gpucompute || webserver) && foreground && !out && !capacity;
    if (cpu_options_ok && cpu_options.mode == KOS_CPUSTAT_RECORD && foreground && !out && !capacity &&
        user->uid == 0) {
        context.grant_cpu_record = true;
        context.cpu_record_seconds = cpu_options.value;
    }
    // Grant precisely the parsed target and operation, only after preparing
    // the corresponding verified installed image from the current session.
    if (system_bin && system_bin->capability == kos::lib::system_bin::Capability::ProcessControl &&
        foreground && !out && !capacity && argc == 2) {
        const auto pid = kos_control_parse_pid(argv[1]);
        if (pid) {
            using kos::lib::system_bin::Image;
            context.control_pid = pid;
            context.control_operation = system_bin->image == Image::Kill ? KOS_SC_CONTROL_KILL :
                system_bin->image == Image::Suspend ? KOS_SC_CONTROL_SUSPEND : KOS_SC_CONTROL_RESUME;
        }
    }
    context.grant_trace = trace;
    // KOs Browser (#171): only the verified image may ask for renderers,
    // which this launcher starts while it waits (web_ipc::Pump)
    context.grant_web_renderer = browser && !kos::kernel::LegacyExecutionEnabled();
#ifdef KOS_USER_PORTCHECK
    // Only the successfully verified system image receives the role.
    if (portcheck && foreground && !out && !capacity && user->uid == 0 &&
        !kos::kernel::LegacyExecutionEnabled())
        context.tcp_fixture_peer = kos::process::UserProcessContext::TcpPortcheck;
    // KOs Browser (#171): the verified system image only, from any user, a
    // desktop or terminal launch: its own DNS and ports 80/443 of public
    // addresses (BrowserEndpoint), nothing on the local network
    if (system_bin && system_bin->image == kos::lib::system_bin::Image::Browser &&
        !kos::kernel::LegacyExecutionEnabled())
        context.tcp_fixture_peer = kos::process::UserProcessContext::TcpBrowser;
    // The web server (#615): the verified image only, from any user. The
    // kernel still decides each listen by address, port and UID
    // (tcp_server::AuthorizeListen): loopback for everyone, LAN, every
    // interface and ports 80/443 for root. The grant ends with the process.
    if (webserver && !kos::kernel::LegacyExecutionEnabled())
        context.tcp_fixture_peer = kos::process::UserProcessContext::TcpWebServer;
#endif
    // The certificate store (#620, kos/cert_store.h): root, typing the
    // command in the foreground, gets exactly the store operation the
    // command names, for that one name. The program decides nothing here.
    if (webserver && foreground && !out && !capacity && user->uid == 0 &&
        !kos::kernel::LegacyExecutionEnabled())
        webserver_cert_grant(argc, argv, context);
#ifndef KOS_BUILD_APPS
    if (trace_host && context.terminal >= 0 && !(out && capacity) && (destination_ip >> 24) > 0 &&
        (destination_ip >> 24) < 224) {
        presentation.token = kos::ui::routemap::OpenTracked(trace_host, destination_ip, trace_options.geo);
        context.trace_map = presentation.token;
    }
#endif
    if(account_admin) {
        const bool add=system_bin->image==kos::lib::system_bin::Image::Adduser;
        const bool su=system_bin->image==kos::lib::system_bin::Image::Su;
        if(session_control && (!session_change || context.terminal>=0 || kos::gfx::IsAvailable()))
            return failure("Session control: authenticated text shell required; use desktop login/logout for the desktop session\n");
        if(!interactive || !foreground || out || capacity || !context.mq_epoch)
            return failure("Account administration: foreground authenticated console required\n");
        if(session_control ? (su ? argc!=2 : argc!=1) : ((add&&argc!=2)||(!add&&(argc<1||argc>2))))
            return failure(session_control?(su?"Usage: su NAME (password entered privately)\n":"Usage: logout\n"):(add?"Usage: adduser NAME\n":"Usage: passwd [NAME]\n"));
        const auto* name=argc==2?argv[1]:context.user_name;
        uint32_t i=0;
        while(i+1<sizeof(context.account_admin_name)&&name[i]){context.account_admin_name[i]=name[i];++i;}
        if(name[i]||!kos_account_string(context.account_admin_name,sizeof(context.account_admin_name),1,0))
            return failure("Invalid account name\n");
        if(!session_control&&((add&&context.uid!=0)||(context.uid!=0&&kos::lib::String::strcmp(context.account_admin_name,context.user_name))))
            return failure("Account administration: permission denied\n");
        context.account_admin_op=session_control?(su?KOS_ACCOUNT_SU:KOS_ACCOUNT_LOGOUT):(add?KOS_ACCOUNT_ADD:KOS_ACCOUNT_PASSWD);
    }
    // Every /bin program and kcc-user: placed at start, then free to move
    // between CPUs at user mode boundaries (#324). A syscall that only CPU 0
    // serves (files, terminals, windows, network...) made on another CPU
    // moves it back to CPU 0 first (RunsOnAnyCpu, user_syscall.cpp).
    const auto child = program.Start(bundled ? argv[0] : (build ? "kcc-user" : "kcc-program"), true,
                                     kos::process::affinity::kMigrate, &context);
    if (!child) return failure("Ring 3: could not start the isolated process\n");
    char captured[kos::process::kUserConsoleCapacity + 1];
    kos::process::ChildStatus done{};
    struct Stream {
        const kos::process::UserProcessContext& context;
        kos::process::Scheduler& scheduler;
        char* dest;
        uint32_t capacity, used;
        bool truncated;
        bool telemetry;
        char serial_line[512]{};
        uint32_t serial_used = 0;
        bool serial_discard = false;
    } stream{context, *scheduler, out, capacity, 0, false, (cpustat || cpumodel || gpuinfo || private_graphics || gpucompute) && foreground && !out && !capacity};
    if (context.stream_stdout && out && capacity) out[0] = 0;
    const auto consume = [](void* opaque, const char* text, uint32_t n) -> bool {
        auto& dst = *static_cast<Stream*>(opaque);
        if (dst.context.terminal >= 0 &&
            (kos::gfx::Terminal::WindowOf(dst.context.terminal) != dst.context.terminal_window ||
             kos::gfx::Terminal::ThreadTerminal(dst.scheduler.GetCurrentTask()->task_id) != dst.context.terminal))
            return false;
        if (!dst.dest || !dst.capacity) {
            if (dst.context.terminal >= 0) {
                if (!kos::gfx::Terminal::WriteForWindow(dst.context.terminal,
                    dst.context.terminal_window, text, n)) return false;
            } else for (uint32_t i = 0; i < n; ++i) TTY::PutChar(text[i]);
        } else {
            const uint32_t left = dst.capacity - 1 - dst.used;
            const uint32_t count = n < left ? n : left;
            for (uint32_t i = 0; i < count; ++i) dst.dest[dst.used++] = text[i];
            dst.dest[dst.used] = 0;
            dst.truncated |= count != n;
        }
        // Mirror only complete known diagnostic lines from the verified
        // cpustat frontend, not arbitrary Ring 3 stdout or partial serial
        // chunks. Existing offline measurement tools retain their format.
        if (dst.telemetry) for (uint32_t i=0; i<n; ++i) {
            const char ch = text[i];
            if (ch == '\n') {
                if (!dst.serial_discard && dst.serial_used + 2 <= sizeof(dst.serial_line)) {
                    dst.serial_line[dst.serial_used++] = '\n';
                    dst.serial_line[dst.serial_used] = 0;
                    const auto* line = dst.serial_line;
                    if (kos::lib::String::strcmp(line, "cpustat: seq=", 13)==0 ||
                        kos::lib::String::strcmp(line, "cpustat-core: seq=", 18)==0 ||
                        kos::lib::String::strcmp(line, "cpustat-stream: ", 16)==0 ||
                        kos::lib::String::strcmp(line, "cpumodel: ", 10)==0 ||
                        kos::lib::String::strcmp(line, "Usage: cpumodel ", 16)==0 ||
                        kos::lib::String::strcmp(line, "gpuinfo: ", 9)==0 ||
                        kos::lib::String::strcmp(line, "gputri: ", 8)==0 ||
                        kos::lib::String::strcmp(line, "gpuscene: ", 10)==0 ||
                        kos::lib::String::strcmp(line, "logo32: ", 8)==0 ||
                        kos::lib::String::strcmp(line, "gfxinit: ", 9)==0 ||
                        kos::lib::String::strcmp(line, "gfxclear: ", 10)==0 ||
                        kos::lib::String::strcmp(line, "gpucompute: ", 12)==0)
                        kos::lib::serial_write(line);
                }
                dst.serial_used = 0;
                dst.serial_discard = false;
            } else if (dst.serial_used + 2 < sizeof(dst.serial_line))
                dst.serial_line[dst.serial_used++] = ch;
            else dst.serial_discard = true;
        }
        return true;
    };
    // A build may take a while (a big program in QEMU); a program of the
    // user runs until it ends, its window closes or Ctrl+C in its terminal
    // stops it. Bundled applets keep their limits.
    const uint32_t limit = mqrecv ? 3500u : hdatone ? 7000u : gpucompute ? 6000u : cpumodel ? 9000u : cpustat ? (cpu_options_ok && cpu_options.mode == KOS_CPUSTAT_STREAM ? cpu_options.value*100u+1000u : 9000u) : sleeping ? (KOS_SLEEP_MAX_MS / 10u + 500u) : build ? 100u * 300u : (!bundled || interactive || media_app || browser || private_graphics || (portcheck && foreground && !out && !capacity) || webserver_serving || ipinfo_view || log_view || context.grant_top_panel) ? 0x7FFFFFFFu : monitor ? 3400u : trace ? 4600u : 1800u;
    struct SecretRequest {
        kos_account_request_t value{};
        ~SecretRequest(){kos_account_wipe(&value,sizeof(value));}
    } secret;
    const auto result = scheduler->WaitUser(child, limit, captured, sizeof(captured), done,
        context.stream_stdout ? +consume : nullptr, &stream,
        exec_dispatch ? &exec_dispatch->request : nullptr,
        gpucompute ? kos::ui::PumpProtectedGpuCompute :
        context.grant_web_renderer ? kos::process::web_ipc::Pump : nullptr,
        account_admin ? &secret.value : nullptr);
    // Whatever the browser's end, its renderer ends with it
    if (context.grant_web_renderer) kos::process::web_ipc::Close(*scheduler, child, done.end_tick);
#ifndef KOS_BUILD_APPS
    if (context.grant_top_panel) {
        const auto owner = scheduler->GetCurrentTask()->task_id;
        if (context.terminal >= 0)
            kos::gfx::Terminal::HideTopPanel(context.terminal, context.terminal_window, owner);
        else kos::drivers::vga::VGA::HideTopPanel(owner);
    }
#endif
    if (result == kos::process::ChildWait::OutputClosed) {
        scheduler->KillTask(child);
        scheduler->AbandonUserCompletion(child);
        if (code) *code = 1;
        return -2;
    }
    if (result == kos::process::ChildWait::TimedOut) {
        scheduler->KillTask(child);
        scheduler->AbandonUserCompletion(child);
        return failure("Ring 3: time limit reached; process stopped\n");
    }
    if (result == kos::process::ChildWait::Faulted)
        return failure("Ring 3: isolated process faulted\n");
    if (result == kos::process::ChildWait::Cancelled)
        return failure("Ring 3: stopped (Ctrl+C)\n");
    if (result != kos::process::ChildWait::Exited)
        return failure("Ring 3: isolated process did not complete\n");
    if (context.terminal >= 0 &&
        (kos::gfx::Terminal::WindowOf(context.terminal) != context.terminal_window ||
         kos::gfx::Terminal::ThreadTerminal(scheduler->GetCurrentTask()->task_id) != context.terminal))
        return -2;
#ifdef KOS_RING3_KCC_TEST
    if (!build && !bundled) {
        char status[48];
        captured[done.written] = 0;
        kos::lib::serial_write(captured);
        kos::sys::snprintf(status, sizeof(status), "kcc-test: run exit %u\n", done.code);
        kos::lib::serial_write(status);
    }
#endif
    if(account_admin&&done.code==0) {
        auto* accounts=kos::services::GetUserService();
        const auto* current=accounts?accounts->CurrentUser():nullptr;
        auto* queues=kos::process::g_message_queue_manager;
        if(!current||current->uid!=context.uid||current->gid!=context.gid||
           kos::lib::String::strcmp(current->name,context.user_name)||!queues||
           queues->ProtectedEpoch(context.uid)!=context.mq_epoch||
           !kos_account_request_valid(&secret.value)||secret.value.op!=context.account_admin_op)
            return failure("Account administration: authorization changed\n");
        const auto& request=secret.value;
        bool ok=false;
        if(session_control) {
            if(request.op==KOS_ACCOUNT_SU) ok=accounts->Login(request.name,request.password);
            else if(request.op==KOS_ACCOUNT_LOGOUT) {
                scheduler->RetireSessionChildren(context.uid,context.mq_epoch);
                accounts->Logout(); ok=true;
            }
            if(ok) *session_change=request.op;
            const char* message=ok?(request.op==KOS_ACCOUNT_SU?"Login successful\n":"Logged out.\n"):"Authentication failed\n";
            output(message,kos::lib::String::strlen(message));
            if(code)*code=ok?0:1;
            return ok?0:-2;
        }
        if(request.op==KOS_ACCOUNT_ADD&&context.uid==0)
            ok=accounts->AddUser(request.name,request.password,false);
        else if(request.op==KOS_ACCOUNT_PASSWD&&
                (context.uid==0||(!kos::lib::String::strcmp(request.name,context.user_name)&&accounts->Authenticate(request.name,request.current))))
            ok=accounts->SetPassword(request.name,request.password);
        const char* message=ok?(request.op==KOS_ACCOUNT_ADD?"User added\n":"Password updated\n"):
                                     "Account administration: operation failed\n";
        output(message,kos::lib::String::strlen(message));
        if(code)*code=ok?0:1;
        return ok?0:-2;
    }
    if (cpuadmin && done.code == 0) {
        if (!done.cpu_admin_requested || !context.cpu_admin.op)
            return failure("CPU administration: no authorized request\n");
        // Apply only after successful exit/reaping. The syscall itself only
        // records the request; service/device calls run in ordinary thread context.
        const auto& req=context.cpu_admin;
        if (kos_cpu_admin_mutates(req.op)) {
            const auto* current=user_service ? user_service->CurrentUser() : nullptr;
            if (!current || current->uid!=0 || !foreground || out || capacity)
                return failure("CPU administration: authorization changed\n");
        }
        struct CpuAdminLog {
            kos::process::adaptive::Record* records=nullptr;
            ~CpuAdminLog(){ if(records)kos::memory::Heap::Free(records); }
        } log;
        uint32_t count=0;
        if(req.op==CPU_ADAPT_LOG) {
            log.records=static_cast<kos::process::adaptive::Record*>(
                kos::memory::Heap::Alloc(req.seconds*sizeof(kos::process::adaptive::Record)));
            if(!log.records)return failure("cpuadapt: log unavailable\n");
            count=kos::process::adaptive::Copy(log.records,req.seconds);
        }
        for(uint32_t i=0;i<(count?count:1);++i) {
            char line[KOS_CPU_ADMIN_LINE]{};
            kos::process::adaptive::Record empty{};
            int32_t n=kos::process::FormatCpuAdmin(req,count?log.records[i]:empty,count!=0,i,context.uid==0,line);
            if(n<0)return failure("CPU administration: formatting failed\n");
            if(n&&!consume(&stream,line,(uint32_t)n))return failure("CPU administration: terminal closed\n");
            if(n&&foreground&&!out&&!capacity)kos::lib::serial_write(line);
        }
        if(code)*code=req.op==CPU_QUOTA_INVALID||req.op==CPU_ADAPT_INVALID?1:0;
        return stream.truncated?-2:0;
    }
    if (exec_frontend && done.code == 0) {
        if (!exec_dispatch->request.argc)
            return failure("run-kcc-user: no execution request\n");
        exec_dispatch->caller = context; // Only identity, cwd and terminal are consumed.
        return 0;
    }
    if (!context.stream_stdout) output(captured, done.written);
    if (stream.truncated) {
        if (code) *code = 1;
        return -2;
    }
    if (code) *code = int32_t(done.code);
    else if (!build && (!bundled || done.code != 0) && !(out && capacity)) {
        char line[52];
        kos::sys::snprintf(line, sizeof(line), "[Ring 3 program finished with code %u]\n", done.code);
        TTY::Write(line);
    }
    return 0;
}

#ifndef KOS_BUILD_APPS
int32_t kos::sys::RunBundledPowerCommand(int32_t argc, const int8_t* const* argv, int32_t* code) {
    if (argc < 1 || (kos::lib::String::strcmp(argv[0], "reboot") != 0 &&
                     kos::lib::String::strcmp(argv[0], "shutdown") != 0))
        return kNotIsolatedCommand;
    return run_isolated_program(false, true, argc, argv, nullptr, 0, code, true);
}
#endif

// Fixed-function launcher: all benchmark arithmetic lives in private Ring 3
// children; this coordinator grants only a bounded console result.
static int32_t run_isolated_smpbench(int32_t argc, const char* const* argv,
                                    char* out, uint32_t capacity, int32_t* code) {
    auto output = [&](const char* line) {
        if (out && capacity) {
            uint32_t i = 0;
            while (i + 1 < capacity && line[i]) { out[i] = line[i]; ++i; }
            out[i] = 0;
        } else TTY::Write(line);
    };
    constexpr uint32_t max_workers = 4;
    constexpr uint32_t max_n = 1000000;
    constexpr uint32_t deadline_ticks = 600;
    const char* const usage = "Usage: smpbench [N] [-t workers]\n"
        "N: 1000..1000000; up to 4 online CPUs; no stress mode.\n";
    auto fail = [&](const char* line) -> int32_t {
        output(line);
        if (code) *code = 1;
        return -2;
    };
    auto same = [](const char* a, const char* b) { return !kos::lib::String::strcmp(a, b); };
    if (argc == 2 && (same(argv[1], "--help") || same(argv[1], "-h"))) {
        output(usage);
        if (code) *code = 0;
        return 0;
    }
    auto parse = [](const char* arg, uint32_t limit, uint32_t& result) {
        result = 0;
        if (!*arg) return false;
        while (*arg) {
            const auto digit = uint32_t(*arg++ - '0');
            if (digit > 9 || result > (limit - digit) / 10u) return false;
            result = result * 10u + digit;
        }
        return true;
    };
    uint32_t limit = 200000, requested = 0;
    bool got_limit = false;
    for (int32_t i = 1; i < argc; ++i) {
        if (same(argv[i], "-t")) {
            if (requested || ++i == argc || !parse(argv[i], max_n, requested) ||
                !requested || requested > max_workers) return fail(usage);
        } else {
            if (got_limit || !parse(argv[i], max_n, limit) || limit < 1000) return fail(usage);
            got_limit = true;
        }
    }
    kos::process::Cpu0Scope cpu0;
    auto* scheduler = kos::process::g_scheduler;
    const auto* users = kos::services::GetUserService();
    if (!scheduler || !scheduler->IsSchedulingEnabled() || !users || !users->CurrentUser())
        return fail("smpbench: an authenticated session and scheduler are required\n");
    const auto online = kos::arch::x86::smp::OnlineCount();
    if (!online || requested > online) return fail("smpbench: not enough online CPUs\n");
    const uint32_t workers = requested ? requested : (online < max_workers ? online : max_workers);

    auto measure = [&](uint32_t count, uint32_t& sum, uint32_t& ticks) {
        uint32_t children[max_workers]{};
        auto cleanup = [&] {
            for (auto child : children) if (child) {
                scheduler->KillTask(child);
                scheduler->AbandonUserCompletion(child);
            }
        };
        sum = 0;
        const auto start = scheduler->GetCurrentTick();
        for (uint32_t i = 0; i < count; ++i) {
            const auto first = 2 + (limit - 2) * i / count;
            const auto end = 2 + (limit - 2) * (i + 1) / count;
            char a[12], b[12];
            kos::sys::snprintf(a, sizeof(a), "%u", first);
            kos::sys::snprintf(b, sizeof(b), "%u", end);
            const char* args[] = {"smpbench-worker", a, b};
            kos::lib::UserElf elf;
            const uint32_t size = (uint32_t)kos_hello_user_end - (uint32_t)kos_hello_user_begin;
            if (elf.Prepare(kos_hello_user_begin, size, 3, args) != kos::lib::UserElfResult::Ok ||
                !(children[i] = elf.Start("smpbench", true, i))) { cleanup(); return false; }
        }
        for (uint32_t i = 0; i < count; ++i) {
            char answer[12]{};
            kos::process::ChildStatus done{};
            const auto elapsed = scheduler->GetCurrentTick() - start;
            if (elapsed >= deadline_ticks) { cleanup(); return false; }
            const auto status = scheduler->WaitUser(children[i], deadline_ticks - elapsed,
                                                      answer, sizeof(answer) - 1, done);
            if (status == kos::process::ChildWait::Exited ||
                status == kos::process::ChildWait::Faulted ||
                status == kos::process::ChildWait::Cancelled) children[i] = 0;
            uint32_t primes = 0;
            if (status != kos::process::ChildWait::Exited || done.code || done.cpu != i ||
                done.written < 2 || answer[done.written - 1] != '\n') { cleanup(); return false; }
            answer[done.written - 1] = 0;
            if (!parse(answer, max_n, primes) ||
                primes > (limit - 2) * (i + 1) / count - (limit - 2) * i / count) {
                cleanup(); return false;
            }
            sum += primes;
        }
        ticks = scheduler->GetCurrentTick() - start;
        return true;
    };

    uint32_t serial = 0, serial_ticks = 0, parallel = 0, parallel_ticks = 0;
    if (!measure(1, serial, serial_ticks) ||
        (workers > 1 && !measure(workers, parallel, parallel_ticks)))
        return fail("smpbench: isolated worker failed or timed out\n");
    if (workers > 1 && parallel != serial)
        return fail("smpbench: isolated worker results differ\n");
    char report[350];
    if (workers == 1) {
        kos::sys::snprintf(report, sizeof(report),
            "smpbench (Ring 3): primes below %u, %u CPUs online\n"
            "Serial: %u primes, %u tick(s)\nParallel comparison needs at least 2 workers.\n",
            limit, online, serial, serial_ticks);
    } else {
        const auto ratio = parallel_ticks ? serial_ticks * 100u / parallel_ticks : 0u;
        if (serial_ticks && parallel_ticks) {
            kos::sys::snprintf(report, sizeof(report),
                "smpbench (Ring 3): primes below %u, %u CPUs online\n"
                "Serial: %u primes, %u tick(s)\nParallel: %u primes, %u worker CPUs, %u tick(s)\n"
                "Matched; wall time incl. startup, speed-up x%u.%u%u\n",
                limit, online, serial, serial_ticks, parallel, workers, parallel_ticks,
                ratio / 100u, ratio / 10u % 10u, ratio % 10u);
        } else {
            kos::sys::snprintf(report, sizeof(report),
                "smpbench (Ring 3): primes below %u, %u CPUs online\n"
                "Serial: %u primes, %u tick(s)\nParallel: %u primes, %u worker CPUs, %u tick(s)\n"
                "Matched; too short for a speed-up estimate.\n",
                limit, online, serial, serial_ticks, parallel, workers, parallel_ticks);
        }
    }
    output(report);
    if (code) *code = 0;
    return 0;
}

const char* kos::sys::BundledCommand(const int8_t* name) {
    if (!name || !name[0]) return nullptr;
    const char* n = reinterpret_cast<const char*>(name);
    static const char* const others[] = {"smpbench"};
    uint32_t length = 0;
    while (n[length]) ++length;
    // Disk images keep /bin in 8.3: HARDWARE.ELF is hardware_info_app
    const char* truncated = nullptr;
    auto check = [&](const char* command) {
        if (kos::lib::String::strcmp(n, command) == 0) return true;
        if (length == 8 && !truncated) {
            uint32_t i = 0;
            while (i < 8 && command[i] == n[i]) ++i;
            if (i == 8 && command[8]) truncated = command;
        }
        return false;
    };
    for (const char* command : kBundledApplets) if (check(command)) return command;
    for (const auto& app : kBundledMediaApps) if (check(app.name)) return app.name;
    for (const char* command : others) if (check(command)) return command;
    return truncated;
}

bool kos::sys::IsIsolatedProgramName(const int8_t* path) {
    if (!path) return false;
    uint32_t n = 0;
    while (n < 176 && path[n]) ++n;
    if (n < 5 || n == 176 || path[n - 5] != '.') return false;
    const char* suffix = "uelf";
    for (uint32_t i = 0; i < 4; ++i) {
        auto c = path[n - 4 + i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != suffix[i]) return false;
    }
    return true;
}

#ifdef KOS_WEB_RENDERER_LAB
#include <kos/web_renderer.h>
extern "C" const uint8_t kos_web_renderer_lab_user_begin[], kos_web_renderer_lab_user_end[];

static bool run_web_renderer_lab() {
    auto* scheduler = kos::process::g_scheduler;
    if (!scheduler || !scheduler->IsSchedulingEnabled()) return false;
    kos::process::Cpu0Scope cpu0;
    auto start = [&](const char* mode, const char* doc, const char* origin, const char* html) {
        kos::lib::UserElf elf;
        const char* args[] = {"web-renderer", mode, doc, origin, html};
        kos::process::UserProcessContext context{};
        // No UID, terminal, file, graphics or network grants. These two IDs
        // are assigned by this broker, not by HTML or the child executable.
        context.web_document = doc[0] - '0';
        context.web_origin = origin[0] - '0';
        const auto size = (uint32_t)((uintptr_t)kos_web_renderer_lab_user_end -
                                    (uintptr_t)kos_web_renderer_lab_user_begin);
        if (elf.Prepare(kos_web_renderer_lab_user_begin, size, 5, args) != kos::lib::UserElfResult::Ok)
            return uint32_t(0);
        return elf.Start("web-renderer", false, kos::process::affinity::kCpu0, &context);
    };
    auto collect = [&](uint32_t child, uint32_t ticks, kos_web_render_reply_t& reply,
                       kos::process::ChildStatus& status) {
        return scheduler->WaitUser(child, ticks, reinterpret_cast<char*>(&reply), sizeof(reply), status);
    };
    auto discard = [&](uint32_t child) {
        if (child) { scheduler->KillTask(child); scheduler->AbandonUserCompletion(child); }
    };
    auto normal = [&](uint32_t child, uint32_t doc, uint32_t origin, kos_web_render_reply_t& reply) {
        kos::process::ChildStatus status{};
        if (!child) return false;
        const auto result = collect(child, 1500, reply, status);
        if (result != kos::process::ChildWait::Exited) { discard(child); return false; }
        return !status.code && status.written == sizeof(reply) &&
            kos_web_render_reply_valid(&reply, doc, origin) && reply.status == KOS_WEB_RENDER_OK;
    };
    // Two live documents with separate address spaces and different origins.
    const auto a = start("render", "1", "1", "<p>alpha</p>");
    const auto b = start("render", "2", "2", "<h1>beta</h1><p>longer document</p>");
    kos_web_render_reply_t ra{}, rb{};
    const bool good_a = normal(a, 1, 1, ra), good_b = normal(b, 2, 2, rb);
    if (!good_a || !good_b || ra.nodes == rb.nodes || ra.text_bytes == rb.text_bytes) return false;
    // Fault and timeout must return to the owning broker without a result.
    auto child = start("fault", "3", "1", "");
    if (!child) return false;
    kos::process::ChildStatus status{};
    auto result = collect(child, 1500, ra, status);
    if (result != kos::process::ChildWait::Faulted || status.code != 14) {
        discard(child); return false;
    }
    child = start("timeout", "4", "2", "");
    if (!child) return false;
    result = collect(child, 50, ra, status);
    if (result != kos::process::ChildWait::TimedOut) { discard(child); return false; }
    discard(child);
    // New document after fault/cancellation; neither old response nor
    // mutable renderer globals are reused.
    child = start("render", "5", "1", "<p>fresh</p>");
    if (!normal(child, 5, 1, ra)) return false;
    return true;
}
#endif

int32_t kos::sys::RunIsolatedCommand(int32_t argc, const int8_t* const* argv,
                                      int8_t* out, uint32_t capacity, int32_t* code, bool foreground, uint32_t* session_change) {
    if(session_change)*session_change=0;
    if (argc <= 0 || !argv || !argv[0] || !argv[0][0]) return kNotIsolatedCommand;
#ifdef KOS_WEB_RENDERER_LAB
    if (kos::lib::String::strcmp(argv[0], "web-render-lab") == 0) {
        const bool ok = argc == 1 && foreground && !out && !capacity &&
            !kos::kernel::LegacyExecutionEnabled() && run_web_renderer_lab();
        if (code) *code = ok ? 0 : 1;
        if (!out && !capacity) TTY::Write(ok ? "WEB RENDER ISOLATION PASS\n" : "WEB RENDER ISOLATION FAIL\n");
        return ok ? 0 : -2;
    }
#endif
    namespace bin = kos::lib::system_bin;
    auto installed = bin::Resolve(argv[0], false);
    if (installed.match == bin::Match::Missing && IsIsolatedProgramName(argv[0])) {
        char absolute[KOS_SC_CWD_CAPACITY];
        if (normalize_abs_path(argv[0], table()->cwd, absolute, sizeof(absolute)))
            installed = bin::Resolve(absolute, true);
    }
    if (kos::kernel::LegacyExecutionEnabled() && installed.match == bin::Match::Found &&
        installed.entry->image == bin::Image::Help && bin::Equal(argv[0], "help"))
        return kNotIsolatedCommand;
    if (installed.match != bin::Match::Missing) {
        if (installed.match != bin::Match::Found || !installed.entry->enabled ||
            argc > kos::lib::command_line::MaxArgs ||
            (kos::kernel::LegacyExecutionEnabled() && installed.entry->capability != bin::Capability::TraceDiagnostic &&
                installed.entry->capability != bin::Capability::ProjectCompiler &&
                installed.entry->capability != bin::Capability::RunUserDemo &&
                installed.entry->capability != bin::Capability::PrivateExec &&
                installed.entry->image != bin::Image::Ps && installed.entry->image != bin::Image::Threads &&
                installed.entry->capability != bin::Capability::ProcessControl &&
                installed.entry->image != bin::Image::Sleep && installed.entry->image != bin::Image::Yield &&
                installed.entry->image != bin::Image::Netstats && installed.entry->image != bin::Image::Rxsnap &&
                installed.entry->image != bin::Image::Cpustat && installed.entry->image != bin::Image::Cpuload && installed.entry->image != bin::Image::Cpumodel && installed.entry->capability != bin::Capability::CpuAdmin && installed.entry->image != bin::Image::Gpuinfo && installed.entry->image != bin::Image::Gputri && installed.entry->image != bin::Image::Gpuscene && installed.entry->image != bin::Image::Gpucompute && installed.entry->image != bin::Image::Gfxinfo && installed.entry->image != bin::Image::Logo && installed.entry->image != bin::Image::LogoWindow && installed.entry->image != bin::Image::Gfxinit && installed.entry->image != bin::Image::Gfxclear && installed.entry->image != bin::Image::Cursor && installed.entry->image != bin::Image::Mousedbg && installed.entry->image != bin::Image::Mousespace && installed.entry->image != bin::Image::HdaInfo && installed.entry->image != bin::Image::HdaTone && installed.entry->image != bin::Image::Pipes && installed.entry->image != bin::Image::Mkpipe && installed.entry->image != bin::Image::Rmpipe && installed.entry->image != bin::Image::Mqueues && installed.entry->image != bin::Image::Mkmq && installed.entry->image != bin::Image::Rmmq && installed.entry->image != bin::Image::Mqsend && installed.entry->image != bin::Image::Mqrecv && installed.entry->image != bin::Image::Whoami && installed.entry->image != bin::Image::Ls && installed.entry->image != bin::Image::Logs && installed.entry->image != bin::Image::Webserver && installed.entry->capability != bin::Capability::AccountAdmin && installed.entry->capability != bin::Capability::SessionControl)) {
            constexpr char msg[] = "System /bin: ambiguous or unavailable protected command\n";
            if (code) *code = 1;
            if (out && capacity) {
                uint32_t n = 0;
                while (n + 1 < capacity && msg[n]) { out[n] = msg[n]; ++n; }
                out[n] = 0;
            } else TTY::Write(msg);
            return -2;
        }
        const int8_t* launch[kos::lib::command_line::MaxArgs];
        launch[0] = installed.entry->name;
        for (int32_t i = 1; i < argc; ++i) launch[i] = argv[i];
#ifndef KOS_BUILD_APPS
        if (installed.entry->capability == bin::Capability::CpuLoad)
            return run_cpu_load(*installed.entry,argc,launch,out,capacity,code,foreground);
        if (installed.entry->capability == bin::Capability::RunUserDemo) {
            kos::process::Cpu0Scope cpu0;
            VerifiedSystemImage image;
            if (read_system_image(*installed.entry, image) != KOS_HELP_INSTALLED) {
                constexpr char msg[] = "runuser: install matching /bin/runuser.uelf from the new seed image\n";
                if (code) *code = 1;
                if (out && capacity) {
                    unsigned n = 0;
                    while (n + 1 < capacity && msg[n]) { out[n] = msg[n]; ++n; }
                    out[n] = 0;
                } else TTY::Write(msg);
                return -2;
            }
            const auto* task = kos::process::g_scheduler ? kos::process::g_scheduler->GetCurrentTask() : nullptr;
            const auto term = task ? kos::gfx::Terminal::ThreadTerminal(task->task_id) : -1;
            return kos::console::RunInstalledUserHello(image.raw, image.bytes, argc, launch,
                                                       term, out, capacity, code, foreground);
        }
#endif
        if (installed.entry->capability == bin::Capability::PrivateExec) {
            // Complete the facade first, without a nested call on the small
            // kernel stack. The broker executes only a marked private ELF.
            PrivateExecDispatch dispatch{};
            int32_t frontend_code = 0;
            const auto rc = run_isolated_program(false, true, argc, launch, out, capacity,
                &frontend_code, true, foreground, nullptr, 0xff, installed.entry, &dispatch);
            if (rc != 0 || frontend_code != 0) {
                if (code) *code = frontend_code ? frontend_code : 1;
                return rc;
            }
            const char* child_argv[KOS_SC_EXEC_MAX_ARGS];
            if (!kos::lib::user_exec::Decode(dispatch.request, child_argv)) {
                if (code) *code = 1;
                return -2;
            }
            return run_isolated_program(false, true, dispatch.request.argc, child_argv, out,
                capacity, code, false, foreground, nullptr, 0xff, nullptr, nullptr, &dispatch.caller);
        }
        const bool compiler = installed.entry->capability == bin::Capability::ProjectCompiler;
        // Keep the IDE's captured diagnostics, private output validation and
        // existing build timeout. Both spellings use the same verified file.
        return run_isolated_program(compiler, !compiler, argc, launch, out, capacity, code, !compiler,
                                    foreground, nullptr, 0xff, installed.entry, nullptr, nullptr, session_change);
    }
    if (retired_alias_program(argv[0])) {
        constexpr char msg[] = "Ring 0 programs are disabled for retired aliases; use clear/cls, ls/dir or hello/neofetch without .elf\n";
        if (code) *code = 1;
        if (out && capacity) {
            uint32_t n = 0;
            while (n + 1 < capacity && msg[n]) { out[n] = msg[n]; ++n; }
            out[n] = 0;
        } else TTY::Write(msg);
        return -2;
    }
    // Existing FAT disks can still have the retired executable or its
    // short FAT alias. Refuse those names rather than loading it in LEGACY.
    const int8_t* leaf = argv[0];
    for (const int8_t* p = leaf; *p; ++p) if (*p == '/') leaf = p + 1;
    auto old_trace_name = [leaf](const char* name) {
        const auto* p = leaf;
        while (*p && *name) {
            const auto c = *p++;
            if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != *name++) return false;
        }
        return !*p && !*name;
    };
    if (old_trace_name("traceroute.elf") || old_trace_name("tracerou.elf")) {
        constexpr char msg[] = "Legacy traceroute retired; use traceroute without .elf\n";
        if (code) *code = 1;
        if (out && capacity) {
            uint32_t n = 0;
            while (n + 1 < capacity && msg[n]) { out[n] = msg[n]; ++n; }
            out[n] = 0;
        } else TTY::Write(msg);
        return -2;
    }
#ifdef KOS_USER_DNS_PRIVATE
    if (kos::lib::String::strcmp(argv[0], "run-dns-user") == 0)
        return run_isolated_program(false, false, argc, argv, out, capacity, code, false, foreground);
#endif
#ifdef KOS_USER_NET_PRIVATE
    if (kos::lib::String::strcmp(argv[0], kRunCombinedNet) == 0)
        return run_isolated_program(false, false, argc, argv, out, capacity, code, false, foreground,
                                    nullptr, kos::process::UserProcessContext::TcpPrivateClient);
#endif
#ifdef KOS_USER_TCP_CLIENT
    if (kos::lib::String::strcmp(argv[0], kRunTcpClient) == 0)
        return run_isolated_program(false, false, argc, argv, out, capacity, code, false, foreground,
                                    nullptr, kos::process::UserProcessContext::TcpPrivateClient);
#endif
#ifdef KOS_USER_TCP_E1000
    if (kos::lib::String::strcmp(argv[0], "run-tcp-private-server") == 0)
        return run_isolated_program(false, false, argc, argv, out, capacity, code, false, foreground,
                                    nullptr, kos::process::UserProcessContext::TcpPrivateServer);
#endif
#ifdef KOS_USER_TCP_LOCAL
    if (kos::lib::String::strcmp(argv[0], "run-tcp-local-server") == 0 ||
        kos::lib::String::strcmp(argv[0], "run-tcp-local-client") == 0) {
        const auto role = kos::lib::String::strcmp(argv[0], "run-tcp-local-server") == 0 ?
            kos::process::UserProcessContext::TcpLocalServer : kos::process::UserProcessContext::TcpLocalClient;
        return run_isolated_program(false, false, argc, argv, out, capacity, code,
                                    false, foreground, nullptr, role);
    }
#endif
    if (!kos::kernel::LegacyExecutionEnabled() && kos::lib::String::strcmp(argv[0], "sshd") == 0) {
        // Compatibility diagnostic, not an applet: no process or socket.
        constexpr char message[] = "sshd: SSH server not implemented in KOs; no port opened.\n";
        if (code) *code = 1;
        if (out && capacity) {
            uint32_t i = 0;
            while (i + 1 < capacity && message[i]) { out[i] = message[i]; ++i; }
            out[i] = 0;
        } else {
            for (const char* p = message; *p; ++p) TTY::PutChar(*p);
        }
        return 0;
    }
    if (!kos::kernel::LegacyExecutionEnabled() && kos::lib::String::strcmp(argv[0], "smpbench") == 0)
        return run_isolated_smpbench(argc, argv, out, capacity, code);
    if (!kos::kernel::LegacyExecutionEnabled())
        if (const auto* demo = bundled_media_app(argv[0]))
            return run_isolated_program(false, true, argc, argv, out, capacity, code, true, foreground, demo);
    // Exact names of bundled applets. Do not treat arbitrary paths as applets
    // and do not load a similarly named legacy executable on failure.
    if (!kos::kernel::LegacyExecutionEnabled() && is_bundled_applet(argv[0]))
        return run_isolated_program(false, true, argc, argv, out, capacity, code, true, foreground);
    if (IsIsolatedProgramName(argv[0]))
        return run_isolated_program(false, true, argc, argv, out, capacity, code, false, foreground);
    return kNotIsolatedCommand;
}

// Run a command line from a program and return to it (see ApiTable::run).
extern "C" int32_t sys_run(const int8_t* cmdline, int8_t* out, uint32_t out_size, int32_t* exit_code) {
    return kos::sys::RunCommand(cmdline, out, out_size, exit_code);
}

int32_t kos::sys::RunCommand(const int8_t* cmdline, int8_t* out, uint32_t out_size, int32_t* exit_code) {
    if (exit_code) *exit_code = -1;
    if (!kos::fs::g_fs_ptr || !cmdline) return -1;
    int8_t words[kos::lib::command_line::Capacity];
    const int8_t* argv[kos::lib::command_line::MaxArgs];
    // Keep the IDE/programmatic run ABI's double-quote-only interpretation
    // of literal apostrophes and backslashes, but enforce bounded input.
    const int32_t argc = kos::lib::command_line::Parse(cmdline, words, argv, nullptr,
        kos::lib::command_line::Syntax::LegacyRun);
    if (argc <= 0 || !argv[0][0]) return -1;
    const auto isolated = RunIsolatedCommand(argc, argv, out, out_size, exit_code);
    if (isolated != kNotIsolatedCommand) return isolated;
    if (!kos::kernel::LegacyExecutionEnabled()) {
        constexpr char message[] = "Protected mode: choose an isolated .uelf; Ring 0 programs are disabled\n";
        if (out && out_size) {
            const uint32_t n = out_size - 1 < sizeof(message) - 1 ? out_size - 1 : sizeof(message) - 1;
            for (uint32_t i = 0; i < n; ++i) out[i] = message[i];
            out[n] = 0;
        } else TTY::Write(message);
        return -2;
    }

    // The caller keeps its arguments and directory (the program starts with
    // a copy of them, then they are put back)
    kos::lib::ELFLoader::EnsureThreadSpace();
    struct Saved { ApiArgs args; int8_t cmd[128]; int8_t cwd[128]; };
    const uint32_t kElfMax = 256 * 1024;
    const uint32_t kCaptureMax = 32 * 1024;
    Saved* saved = (Saved*)kos::memory::Heap::Alloc(sizeof(Saved), 4);
    uint8_t* elfBuf = (uint8_t*)kos::memory::Heap::Alloc(kElfMax, 16);
    int8_t* captured = (out && out_size) ? (int8_t*)kos::memory::Heap::Alloc(kCaptureMax, 4) : nullptr;
    if (!saved || !elfBuf || (out && out_size && !captured)) {
        if (saved) kos::memory::Heap::Free(saved);
        if (elfBuf) kos::memory::Heap::Free(elfBuf);
        if (captured) kos::memory::Heap::Free(captured);
        return -1;
    }
    kos::lib::String::memmove(&saved->args, api_args(), sizeof(ApiArgs));
    kos::lib::String::memmove(saved->cmd, api_cmdline_buf(), 128);
    kos::lib::String::memmove(saved->cwd, api_cwd_buf(), 128);

    int8_t path[176];
    int32_t n = kos::sys::ReadProgram(argv[0], elfBuf, kElfMax, path, sizeof(path));
    int32_t rc = -1;
    if (n > 0) {
        kos::sys::SetArgs(argc, argv, cmdline);
        // The program cannot see the caller's memory, so output is collected
        // in the kernel and copied to `out` once it is back.
        if (captured) TTY::BeginCapture(captured, kCaptureMax);
        const bool ok = kos::lib::ELFLoader::LoadAndExecute(elfBuf, (uint32_t)n);
        if (captured) {
            uint32_t len = TTY::EndCapture();
            if (len >= out_size) len = out_size - 1;
            kos::lib::String::memmove(out, captured, len);
            out[len] = 0;
        }
        if (ok) { rc = 0; if (exit_code) *exit_code = kos::lib::ELFLoader::LastExitCode(); }
        else rc = -2;
    }

    kos::lib::String::memmove(api_args(), &saved->args, sizeof(ApiArgs));
    kos::lib::String::memmove(api_cmdline_buf(), saved->cmd, 128);
    kos::lib::String::memmove(api_cwd_buf(), saved->cwd, 128);
    table()->cmdline = api_cmdline_buf();
    table()->cwd = api_cwd_buf();
    kos::memory::Heap::Free(saved);
    kos::memory::Heap::Free(elfBuf);
    if (captured) kos::memory::Heap::Free(captured);
    return rc;
}

extern "C" void InitSysApi() {
    ApiTable* t = table();
    using kos::process::OnCpu0;   // services only safe on CPU 0 (process/cpu0.hpp)
    t->putc = &OnCpu0<&sys_putc>::Call;
    t->puts = &OnCpu0<&sys_puts>::Call;
    t->hex = &OnCpu0<&sys_hex>::Call;
    t->listroot = &OnCpu0<&sys_listroot>::Call;
    t->listdir = &OnCpu0<&sys_listdir>::Call;
    t->listdir_ex = &OnCpu0<&sys_listdir_ex>::Call;
    t->clear = &OnCpu0<&sys_clear>::Call;
    // IMPORTANT: follow the exact struct field order declared in headers
    // After 'clear', expose color controls, then args and paths
    t->set_attr = &OnCpu0<&sys_set_attr>::Call;
    t->set_color = &OnCpu0<&sys_set_color>::Call;
    // Then: get_argc, get_arg, cmdline, mkdir, chdir, cwd
    t->get_argc = &sys_get_argc;
    t->get_arg  = &sys_get_arg;
    // Initialize cmdline and cwd buffers within API page
    int8_t* cmdBuf = api_cmdline_buf(); cmdBuf[0] = 0;
    int8_t* cwdBuf = api_cwd_buf(); cwdBuf[0] = '/'; cwdBuf[1] = 0; cwdBuf[2] = 0;
    api_args()->argc = 0;
    t->cmdline  = cmdBuf;
    t->mkdir = &OnCpu0<&sys_mkdir>::Call;
    t->chdir = &OnCpu0<&sys_chdir>::Call;
    t->cwd      = cwdBuf;
    // Memory information functions
    t->get_total_frames = &sys_get_total_frames;
    t->get_free_frames = &sys_get_free_frames;
    t->get_heap_size = &sys_get_heap_size;
    t->get_heap_used = &sys_get_heap_used;
    // Hardware helpers
    t->pci_cfg_read = &OnCpu0<&sys_pci_cfg_read>::Call;
    // New APIs
    t->readfile = &OnCpu0<&sys_readfile>::Call;
    t->exec = &OnCpu0<&sys_exec>::Call;
    // Process info provider for tools like 'top'
    t->get_process_info = &OnCpu0<&sys_get_process_info>::Call;
    // App key polling
    t->key_poll = &OnCpu0<&sys_key_poll>::Call;
    // Date/time API
    t->get_datetime = &OnCpu0<&sys_get_datetime>::Call;
    // Battery API
    t->get_battery_percent = &OnCpu0<&sys_get_battery_percent>::Call;
    // File rename/move
    t->rename = &OnCpu0<&sys_rename>::Call;
    // Networking: socket enumeration (stub)
    t->net_list_sockets = &OnCpu0<&sys_net_list_sockets>::Call;
    // Directory enumeration
    t->enumdir = &OnCpu0<&sys_enumdir>::Call;
    // Writing and deleting files (refused under /bin)
    t->writefile = &OnCpu0<&sys_writefile>::Call;
    t->remove = &OnCpu0<&sys_remove>::Call;
    t->run = &OnCpu0<&sys_run>::Call;
    t->readfile_at = &OnCpu0<&sys_readfile_at>::Call;
}