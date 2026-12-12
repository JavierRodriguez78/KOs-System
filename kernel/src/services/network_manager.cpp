#include <services/network_manager.hpp>
#include <console/logger.hpp>
#include <fs/filesystem.hpp>
#include <lib/string.hpp>
#include <net/netstack.hpp>
#include <memory/heap.hpp>
#include <process/thread_manager.hpp>
#include <net/ipv4.hpp>
#include <net/interface.hpp>
#include "include/net/nic.hpp"
#include <drivers/net/e1000/e1000_poll.h>

using namespace kos::console;
using namespace kos::memory;
using namespace kos::lib;
using namespace kos::services;
using namespace kos::process;   
using namespace kos::net::ipv4;
using namespace kos::net::iface;



// Helper at global scope to access the filesystem pointer defined in kernel.cpp
extern kos::fs::Filesystem* get_fs();

static void lc(char* s) { while (*s) { if (*s>='A' && *s<='Z') *s = char(*s - 'A' + 'a'); ++s; } }
static void trimr(char* s) { int l = (int)String::strlen((const int8_t*)s); while (l>0 && (s[l-1]==' '||s[l-1]=='\t'||s[l-1]=='\r')) s[--l]=0; }

static uint32_t parse_ipv4_be(const char* s) {
    unsigned parts[4] = {0,0,0,0};
    int pi = 0;
    unsigned val = 0;
    if (!s) return 0;
    for (int i = 0; s[i] != 0; ++i) {
        char ch = s[i];
        if (ch >= '0' && ch <= '9') {
            val = val * 10 + (unsigned)(ch - '0');
            if (val > 255) return 0;
        } else if (ch == '.') {
            if (pi > 2) return 0;
            parts[pi++] = val;
            val = 0;
        } else {
            return 0;
        }
    }
    if (pi != 3) return 0;
    parts[3] = val;
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
}

bool NetworkManagerService::loadConfig() {
    // Defaults
    cfg_.ifname[0] = 0; cfg_.mode[0] = 0; cfg_.ip[0] = 0; cfg_.mask[0] = 0; cfg_.gw[0] = 0; cfg_.dns[0] = 0;
    String::strncpy((int8_t*)cfg_.ifname, (const int8_t*)"eth0", sizeof(cfg_.ifname)-1);
    String::strncpy((int8_t*)cfg_.mode, (const int8_t*)"dhcp", sizeof(cfg_.mode)-1);

    auto fs = get_fs();
    if (!fs) return true; // no FS: keep defaults

    const int8_t* paths[] = {
        (const int8_t*)"/etc/network.cfg",
        (const int8_t*)"/ETC/NETWORK.CFG",
    };

    const uint32_t MAX_CFG = 2048;
    uint8_t* buf = (uint8_t*)Heap::Alloc(MAX_CFG);
    if (!buf) return true;
    int32_t n = -1; const int8_t* used = nullptr;
    for (unsigned i = 0; i < sizeof(paths)/sizeof(paths[0]); ++i) {
        n = fs->ReadFile(paths[i], buf, MAX_CFG-1);
        if (n > 0) { used = paths[i]; break; }
    }
    if (n <= 0) { Heap::Free(buf); return true; }
    buf[n] = 0;

    Logger::LogKV("Network: using config", (const char*)used);

    char* cur = (char*)buf;
    while (*cur) {
        char* line = cur;
        char* nl = (char*)String::memchr((uint8_t*)cur, '\n', (uint32_t)((buf + n) - (uint8_t*)cur));
        if (nl) { *nl = 0; cur = nl + 1; } else { cur += String::strlen((const int8_t*)cur); }

        // skip spaces and comments
        char* p = line; while (*p==' '||*p=='\t'||*p=='\r') ++p; if (*p==0 || *p=='#') continue;
        char* eq = (char*)String::memchr((uint8_t*)p, '=', (uint32_t)String::strlen((const int8_t*)p));
        if (!eq) continue; *eq = 0; char* key = p; char* val = eq + 1; trimr(key); while (*val==' '||*val=='\t') ++val; trimr(val);
        lc(key); lc(val);
        if (String::strcmp((const uint8_t*)key, (const uint8_t*)"ifname") == 0) {
            String::strncpy((int8_t*)cfg_.ifname, (const int8_t*)val, sizeof(cfg_.ifname)-1);
        } else if (String::strcmp((const uint8_t*)key, (const uint8_t*)"mode") == 0) {
            String::strncpy((int8_t*)cfg_.mode, (const int8_t*)val, sizeof(cfg_.mode)-1);
        } else if (String::strcmp((const uint8_t*)key, (const uint8_t*)"ip") == 0) {
            String::strncpy((int8_t*)cfg_.ip, (const int8_t*)val, sizeof(cfg_.ip)-1);
        } else if (String::strcmp((const uint8_t*)key, (const uint8_t*)"mask") == 0 || String::strcmp((const uint8_t*)key, (const uint8_t*)"netmask") == 0) {
            String::strncpy((int8_t*)cfg_.mask, (const int8_t*)val, sizeof(cfg_.mask)-1);
        } else if (String::strcmp((const uint8_t*)key, (const uint8_t*)"gw") == 0 || String::strcmp((const uint8_t*)key, (const uint8_t*)"gateway") == 0) {
            String::strncpy((int8_t*)cfg_.gw, (const int8_t*)val, sizeof(cfg_.gw)-1);
        } else if (String::strcmp((const uint8_t*)key, (const uint8_t*)"dns") == 0) {
            String::strncpy((int8_t*)cfg_.dns, (const int8_t*)val, sizeof(cfg_.dns)-1);
        }
    }

    Heap::Free(buf);
    return true;
}

static void ip_to_str(uint32_t ip, char* out, uint32_t size) {
    char t[16];
    kos::net::stack::FormatIp(ip, t);
    String::strncpy((int8_t*)out, (const int8_t*)t, size - 1);
    out[size - 1] = 0;
}

bool NetworkManagerService::runDhcp() {
    // The stack runs unconfigured (accepting any destination) during the exchange.
    kos::net::stack::Init(0, 0, 0, 0);
    kos::net::stack::DhcpLease lease{};
    if (!kos::net::stack::Dhcp(&lease, 6000)) {
        Logger::Log("NetworkManager: DHCP: no answer, using defaults");
        return false;
    }
    ip_to_str(lease.ip, cfg_.ip, sizeof(cfg_.ip));
    ip_to_str(lease.mask, cfg_.mask, sizeof(cfg_.mask));
    if (lease.gateway) ip_to_str(lease.gateway, cfg_.gw, sizeof(cfg_.gw));
    if (lease.dns && cfg_.dns[0] == 0) ip_to_str(lease.dns, cfg_.dns, sizeof(cfg_.dns));
    char srv[16];
    kos::net::stack::FormatIp(lease.server, srv);
    Logger::LogKV("NetworkManager: DHCP lease from", srv);
    return true;
}

bool NetworkManagerService::tryDhcpStub() {
    // This is a placeholder that assumes QEMU user-mode defaults.
    // If mode=dhcp or no static IP provided, fill with common NAT defaults.
    if (cfg_.mode[0] == 0) String::strncpy((int8_t*)cfg_.mode, (const int8_t*)"dhcp", sizeof(cfg_.mode)-1);
    if (String::strcmp((const uint8_t*)cfg_.mode, (const uint8_t*)"dhcp") != 0) return true; // not DHCP

    bool missing = (cfg_.ip[0]==0) || (cfg_.mask[0]==0) || (cfg_.gw[0]==0) || (cfg_.dns[0]==0);
    if (!missing) return true;

    // Fill in defaults only if missing
    if (cfg_.ip[0]==0)   String::strncpy((int8_t*)cfg_.ip,   (const int8_t*)"10.0.2.15", sizeof(cfg_.ip)-1);
    if (cfg_.mask[0]==0) String::strncpy((int8_t*)cfg_.mask, (const int8_t*)"255.255.255.0", sizeof(cfg_.mask)-1);
    if (cfg_.gw[0]==0)   String::strncpy((int8_t*)cfg_.gw,   (const int8_t*)"10.0.2.2", sizeof(cfg_.gw)-1);
    if (cfg_.dns[0]==0)  String::strncpy((int8_t*)cfg_.dns,  (const int8_t*)"10.0.2.3", sizeof(cfg_.dns)-1);
    return true;
}

void NetworkManagerService::logConfig(const char* prefix) {
    Logger::Log(prefix);
    Logger::LogKV("net.if", cfg_.ifname);
    Logger::LogKV("net.mode", cfg_.mode);
    Logger::LogKV("net.ip", cfg_.ip);
    Logger::LogKV("net.mask", cfg_.mask);
    Logger::LogKV("net.gw", cfg_.gw);
    Logger::LogKV("net.dns", cfg_.dns);
}

void NetworkManagerService::writeStateFiles() {
    auto fs = get_fs(); if (!fs) return;
    // Ensure directories exist (best effort)
    fs->Mkdir((const int8_t*)"/VAR/RUN", 1);
    fs->Mkdir((const int8_t*)"/VAR/RUN/NET", 1);

    const int8_t* ipPath = (const int8_t*)"/var/run/net/if0.addr";
    const int8_t* gwPath = (const int8_t*)"/var/run/net/gw";
    const int8_t* dnsPath = (const int8_t*)"/var/run/net/dns";
    // Write content (each followed by \n)
    if (cfg_.ip[0])  { fs->WriteFile(ipPath,  (const uint8_t*)cfg_.ip,  kos::lib::String::strlen((const int8_t*)cfg_.ip)); fs->WriteFile(ipPath, (const uint8_t*)"\n", 1); }
    if (cfg_.gw[0])  { fs->WriteFile(gwPath,  (const uint8_t*)cfg_.gw,  kos::lib::String::strlen((const int8_t*)cfg_.gw)); fs->WriteFile(gwPath, (const uint8_t*)"\n", 1); }
    if (cfg_.dns[0]) { fs->WriteFile(dnsPath, (const uint8_t*)cfg_.dns, kos::lib::String::strlen((const int8_t*)cfg_.dns)); fs->WriteFile(dnsPath,(const uint8_t*)"\n", 1); }

    // Also create a minimal resolv.conf
    const int8_t* resolv = (const int8_t*)"/etc/resolv.conf";
    if (cfg_.dns[0]) {
        const char* head = "nameserver ";
        fs->WriteFile(resolv, (const uint8_t*)head, (uint32_t)kos::lib::String::strlen((const int8_t*)head));
        fs->WriteFile(resolv, (const uint8_t*)cfg_.dns, (uint32_t)kos::lib::String::strlen((const int8_t*)cfg_.dns));
        fs->WriteFile(resolv, (const uint8_t*)"\n", 1);
    }
}

bool NetworkManagerService::Start() {
    Logger::Log("NetworkManager: starting");
    loadConfig();
    // DHCP: ask the network; without an answer fall back to QEMU user-mode defaults.
    bool leased = false;
    if (cfg_.mode[0] == 0 || String::strcmp((const uint8_t*)cfg_.mode, (const uint8_t*)"dhcp") == 0)
        leased = runDhcp();
    tryDhcpStub();
    if (!leased && String::strcmp((const uint8_t*)cfg_.mode, (const uint8_t*)"dhcp") == 0)
        String::strncpy((int8_t*)cfg_.mode, (const int8_t*)"default", sizeof(cfg_.mode)-1);
    // If still missing configuration, apply a simple static default suitable for bridged networks
    if (cfg_.ip[0] == 0 || cfg_.mask[0] == 0 || cfg_.gw[0] == 0) {
        kos::lib::String::strncpy((int8_t*)cfg_.ip,   (const int8_t*)"192.168.1.50", sizeof(cfg_.ip)-1);
        kos::lib::String::strncpy((int8_t*)cfg_.mask, (const int8_t*)"255.255.255.0", sizeof(cfg_.mask)-1);
        kos::lib::String::strncpy((int8_t*)cfg_.gw,   (const int8_t*)"192.168.1.1", sizeof(cfg_.gw)-1);
        if (cfg_.dns[0] == 0) {
            kos::lib::String::strncpy((int8_t*)cfg_.dns,  (const int8_t*)"8.8.8.8", sizeof(cfg_.dns)-1);
        }
        kos::lib::String::strncpy((int8_t*)cfg_.mode, (const int8_t*)"static", sizeof(cfg_.mode)-1);
        Logger::Log("NetworkManager: applied static defaults");
    }
    s_self = this; // configuration is final: expose it (desktop network widget)
    logConfig("NetworkManager: configured");
    writeStateFiles();

    // Publish config into in-kernel IPv4 stub so future stack can read it
    Config ipcfg{};
    String::strncpy((int8_t*)ipcfg.ip,   (const int8_t*)cfg_.ip,   sizeof(ipcfg.ip)-1);
    String::strncpy((int8_t*)ipcfg.mask, (const int8_t*)cfg_.mask, sizeof(ipcfg.mask)-1);
    String::strncpy((int8_t*)ipcfg.gw,   (const int8_t*)cfg_.gw,   sizeof(ipcfg.gw)-1);
    String::strncpy((int8_t*)ipcfg.dns,  (const int8_t*)cfg_.dns,  sizeof(ipcfg.dns)-1);
    
    // Debug: Verify what we're setting
    Logger::Log("NetworkManager: Publishing IPv4 config to network stack:");
    Logger::LogKV("  IP", (const char*)ipcfg.ip);
    Logger::LogKV("  Mask", (const char*)ipcfg.mask);
    Logger::LogKV("  Gateway", (const char*)ipcfg.gw);
    Logger::LogKV("  DNS", (const char*)ipcfg.dns);
    
    SetConfig(ipcfg);

    // Publish a minimal interface state for eth0
    Interface ifc{};
    kos::lib::String::strncpy((int8_t*)ifc.name, (const int8_t*)cfg_.ifname, sizeof(ifc.name)-1);
    // Try to read MAC from NIC layer if available
    {
        uint8_t macb[6];
        if (kos_nic_get_mac(macb)) {
            char macstr[18];
            // Manually format MAC as xx:xx:xx:xx:xx:xx
            const char hexchars[] = "0123456789abcdef";
            int pos = 0;
            for (int i = 0; i < 6; ++i) {
                uint8_t b = macb[i];
                macstr[pos++] = hexchars[(b >> 4) & 0xF];
                macstr[pos++] = hexchars[b & 0xF];
                if (i != 5) macstr[pos++] = ':';
            }
            macstr[pos] = '\0';
            kos::lib::String::strncpy((int8_t*)ifc.mac, (const int8_t*)macstr, sizeof(ifc.mac)-1);
        } else {
            kos::lib::String::strncpy((int8_t*)ifc.mac, (const int8_t*)"00:00:00:00:00:00", sizeof(ifc.mac)-1);
        }
    }
    ifc.mtu = 1500;
    ifc.up = true;        // configuration applied
    ifc.running = true;   // mark running once NIC is present; will reflect link later
    ifc.rx_packets = 0;
    ifc.rx_bytes = 0;
    ifc.tx_packets = 0;
    ifc.tx_bytes = 0;
    SetInterface(ifc);

    // Bring up the IPv4 stack (ARP/IP/ICMP/UDP/DNS) on the active NIC.
    kos::net::stack::Init(parse_ipv4_be(cfg_.ip), parse_ipv4_be(cfg_.mask),
                          parse_ipv4_be(cfg_.gw), parse_ipv4_be(cfg_.dns));
    Logger::LogStatus("NetworkManager: IPv4 stack ready", kos::net::stack::IsReady());

    // Worker thread: NIC polling and the public address lookup. Before
    // multitasking the kernel calls StartWorker() later.
    StartWorker();
    return true;
}

// Static members
NetworkManagerService* NetworkManagerService::s_self = nullptr;

void NetworkManagerService::StartWorker() {
    NetworkManagerService* self = s_self;
    if (!self || self->threadId_ != 0 || !kos::process::g_thread_manager) return;
    self->threadId_ = kos::process::ThreadManagerAPI::CreateSystemThread((void*)worker_trampoline,
                    kos::process::THREAD_SYSTEM_SERVICE, 8192, kos::process::PRIORITY_LOW, "networkd");
    if (self->threadId_) Logger::LogKV("NetworkManager: worker thread", "started");
}

static PublicNetInfo s_public = {0, 0, 0, {0}, {0}};

bool NetworkManagerService::PublicInfo(PublicNetInfo& out) {
    if (!s_self) return false;
    uint32_t flags;
    asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
    out = *const_cast<const PublicNetInfo*>(&s_public);
    if (flags & 0x200) asm volatile("sti" ::: "memory");
    return true;
}

// Public address, then the provider's AS, country and name (all over DNS).
static bool refresh_public() {
    PublicNetInfo info = {2, 0, 0, {0}, {0}};
    uint32_t ip = 0;
    if (kos::net::stack::PublicAddress(&ip)) {
        info.ip = ip;
        kos_geo_t geo;
        kos::net::stack::GeoLookup(ip, &geo);
        info.asn = geo.asn;
        for (int i = 0; i < 3; ++i) info.cc[i] = geo.cc[i];
        if (geo.asn) kos::net::stack::AsName(geo.asn, info.isp, sizeof(info.isp));
        info.state = 1;
    }
    // Keep the last good answer through a failed refresh.
    if (info.state != 1 && s_public.state == 1) return false;
    uint32_t flags;
    asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
    s_public = info;
    if (flags & 0x200) asm volatile("sti" ::: "memory");
    if (info.state == 1) {
        char a[16];
        kos::net::stack::FormatIp(info.ip, a);
        Logger::LogKV("NetworkManager: public IP", a);
        if (info.isp[0]) Logger::LogKV("NetworkManager: provider", info.isp);
    }
    return info.state == 1;
}

void NetworkManagerService::worker_trampoline() {
    // Network service worker: drains the NIC and keeps the public address fresh.
    uint64_t next_lookup = 0;
    for (;;) {
        kos::net::stack::Poll();
        if (kos::net::stack::IsReady() && kos::net::stack::NowUs() >= next_lookup) {
            const bool ok = refresh_public();
            // Every 10 minutes once known; retry after 30 s while it fails.
            next_lookup = kos::net::stack::NowUs() + (ok ? 600ull : 30ull) * 1000000ull;
        }
        SchedulerAPI::SleepThread(10); // Poll every 10ms
    }
}



// --- Minimal interface storage ---
namespace {
    kos::net::iface::Interface g_ifc{};
}

namespace kos { namespace net { namespace iface {
    void SetInterface(const Interface& ifc) { g_ifc = ifc; }
    const Interface& GetInterface() { return g_ifc; }
}}}


