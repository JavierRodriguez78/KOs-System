#include <net/tcp_ipv4.hpp>
#include <ui/route_map.hpp>
#include <services/user_service.hpp>
#include <services/network_manager.hpp>
#include <console/logger.hpp>
#include <kernel/time_zone_config.hpp>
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

bool NetworkManagerService::runDhcp(bool recovery) {
    // The stack runs unconfigured (accepting any destination) during the exchange.
    kos::net::stack::Init(0, 0, 0, 0);
    kos::net::stack::DhcpLease lease{};
    dhcp_lease_ = {};
    if (!kos::net::stack::Dhcp(&lease, 6000)) {
        Logger::Log(recovery ? "NetworkManager: DHCP recovery did not get a lease" :
                               "NetworkManager: DHCP: no answer, using defaults");
        return false;
    }
    dhcp_lease_ = lease;
    ip_to_str(lease.ip, cfg_.ip, sizeof(cfg_.ip));
    ip_to_str(lease.mask, cfg_.mask, sizeof(cfg_.mask));
    cfg_.gw[0] = 0;
    String::strncpy((int8_t*)cfg_.dns, (const int8_t*)configured_dns_, sizeof(cfg_.dns) - 1);
    if (lease.gateway) ip_to_str(lease.gateway, cfg_.gw, sizeof(cfg_.gw));
    if (lease.dns && cfg_.dns[0] == 0) ip_to_str(lease.dns, cfg_.dns, sizeof(cfg_.dns));
    rememberDhcpMac();
    char srv[16];
    kos::net::stack::FormatIp(lease.server, srv);
    Logger::LogKV("NetworkManager: DHCP lease from", srv);
    return true;
}

namespace {
bool same_mac(const uint8_t* a, const uint8_t* b) {
    for (unsigned i = 0; i < 6; ++i) if (a[i] != b[i]) return false;
    return true;
}
}

void NetworkManagerService::rememberDhcpMac() {
    if (known_server_ != dhcp_lease_.server) {
        known_server_ = dhcp_lease_.server;
        known_mac_count_ = known_mac_next_ = 0;
    }
    uint8_t active[6], original[6];
    if (!known_server_ || !kos_nic_get_mac(active) || !kos_nic_get_original_mac(original) ||
        same_mac(active, original) || (active[0] & 3u) != 2u) return;
    for (unsigned i = 0; i < known_mac_count_; ++i)
        if (same_mac(active, known_macs_[i])) return;
    for (unsigned i = 0; i < 6; ++i) known_macs_[known_mac_next_][i] = active[i];
    known_mac_next_ = (known_mac_next_ + 1) % kKnownMacs;
    if (known_mac_count_ < kKnownMacs) ++known_mac_count_;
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
    // Replace these generated files rather than appending each DHCP lease.
    auto write_line = [fs](const int8_t* path, const char* prefix, const char* value) {
        char buf[64];
        uint32_t n = 0;
        fs->Remove(path);
        if (!value[0]) return;
        for (; *prefix && n + 1 < sizeof(buf); ++prefix) buf[n++] = *prefix;
        for (; *value && n + 1 < sizeof(buf); ++value) buf[n++] = *value;
        buf[n++] = '\n';
        fs->WriteFile(path, reinterpret_cast<const uint8_t*>(buf), n);
    };
    write_line(ipPath, "", cfg_.ip);
    write_line(gwPath, "", cfg_.gw);
    write_line(dnsPath, "", cfg_.dns);
    write_line((const int8_t*)"/etc/resolv.conf", "nameserver ", cfg_.dns);
}

bool NetworkManagerService::Start() {
    Logger::Log("NetworkManager: starting");
    loadConfig();
    String::strncpy((int8_t*)configured_dns_, (const int8_t*)cfg_.dns, sizeof(configured_dns_) - 1);
    // DHCP: ask the network; without an answer fall back to QEMU user-mode defaults.
    bool leased = false;
    dhcp_configured_ = cfg_.mode[0] == 0 ||
        String::strcmp((const uint8_t*)cfg_.mode, (const uint8_t*)"dhcp") == 0;
    if (dhcp_configured_) leased = runDhcp();
    tryDhcpStub();
    if (!leased && dhcp_configured_)
        String::strncpy((int8_t*)cfg_.mode, (const int8_t*)"default", sizeof(cfg_.mode));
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

    publishConfig();

    // Worker thread: NIC polling and the public address lookup. Before
    // multitasking the kernel calls StartWorker() later.
    StartWorker();
    return true;
}

void NetworkManagerService::publishConfig() {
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
    Interface ifc = GetInterface();
    kos::lib::String::strncpy((int8_t*)ifc.name, (const int8_t*)cfg_.ifname, sizeof(ifc.name)-1);
    uint8_t mac[6]{};
    kos_nic_get_mac(mac);
    kos_nic_format_mac(mac, ifc.mac);
    ifc.mtu = 1500;
    ifc.up = cfg_.ip[0] != 0;
    kos::drivers::net::e1000::E1000Driver::Health health{};
    ifc.running = kos::drivers::net::e1000::ReadHealth(health) ? health.online : kos_nic_get_mac(mac);
    SetInterface(ifc);

    // Bring up the IPv4 stack (ARP/IP/ICMP/UDP/DNS) on the active NIC.
    kos::net::stack::Init(parse_ipv4_be(cfg_.ip), parse_ipv4_be(cfg_.mask),
                          parse_ipv4_be(cfg_.gw), parse_ipv4_be(cfg_.dns));
    Logger::LogStatus("NetworkManager: IPv4 stack ready", kos::net::stack::IsReady());

}

namespace {
bool network_config_busy{};
class ConfigLease {
    bool owns_;
public:
    ConfigLease() : owns_(!__atomic_test_and_set(&network_config_busy, __ATOMIC_ACQUIRE)) {}
    ~ConfigLease() { if (owns_) __atomic_clear(&network_config_busy, __ATOMIC_RELEASE); }
    explicit operator bool() const { return owns_; }
};
}

const char* NetworkManagerService::ChangeMac(const uint8_t mac[6], bool* reused) {
    if (reused) *reused = false;
    const auto* actor = GetUserService();
    if (!actor || !actor->IsSuperuser()) return "Changing the address requires root.";
    auto* self = s_self;
    if (!self) return "Enable the NETWORK service first.";
    ConfigLease lease;
    if (!lease) return "A network configuration change is already running.";

    uint8_t previous[6];
    if (!kos_nic_get_mac(previous)) return "No supported Ethernet adapter.";
    if (same_mac(mac, previous)) return nullptr;

    // An address DHCP did not lease keeps working: a static one, or the
    // defaults used when no server answered at boot (Docker NET=tap has no
    // DHCP server). Only the MAC changes, and neighbours learn it. Releasing
    // and asking again would leave such a network without any address.
    if (!self->dhcp_configured_ || !self->dhcp_lease_.ip) {
        if (!kos::net::stack::ChangeLinkMac(mac, false)) return "The adapter could not apply the MAC.";
        self->publishConfig();
        self->writeStateFiles();
        kos::net::stack::AnnounceAddress();
        return nullptr;
    }

    // DHCPRELEASE must be sent before changing the MAC or discarding the IP.
    // It is unacknowledged; some virtual DHCP servers ignore it. In either
    // case the previous IP must not be blindly restored after this point.
    if (self->dhcp_lease_.ip) {
        if (!kos::net::stack::ReleaseDhcp(self->dhcp_lease_))
            Logger::Log("NetworkManager: could not transmit DHCP RELEASE");
        self->dhcp_lease_ = {};
    }

    auto cfg = GetInterface();
    cfg.up = false;
    SetInterface(cfg);
    self->cfg_.ip[0] = self->cfg_.mask[0] = self->cfg_.gw[0] = 0;
    String::strncpy((int8_t*)self->cfg_.dns, (const int8_t*)self->configured_dns_,
                    sizeof(self->cfg_.dns) - 1);

    auto apply = [](const uint8_t candidate[6]) {
        uint8_t current[6];
        return kos_nic_get_mac(current) &&
            (same_mac(candidate, current) || kos::net::stack::ChangeLinkMac(candidate, true));
    };
    auto publish_lease = [self]() {
        String::strncpy((int8_t*)self->cfg_.mode, (const int8_t*)"dhcp", sizeof(self->cfg_.mode)-1);
        __atomic_store_n(&self->dhcp_retry_requested_, false, __ATOMIC_RELEASE);
        self->publishConfig();
        self->writeStateFiles();
        kos::net::stack::AnnounceAddress();
    };

    const bool applied = apply(mac);
    if (applied && self->runDhcp()) {
        publish_lease();
        return nullptr;
    }

    // QEMU user-mode NAT, for example, has a fixed lease pool and may ignore
    // RELEASE. For "random" only, sample previously accepted session MACs
    // in the order selected by the new random bits. Reacquire from the server,
    // never claim or assign an IP on our own. Do not substitute on "restore".
    if (applied && reused && self->known_mac_count_) {
        const unsigned count = self->known_mac_count_;
        const uint32_t mix = (uint32_t(mac[1]) << 24) | (uint32_t(mac[2]) << 16) |
                             (uint32_t(mac[3]) << 8) | uint32_t(mac[4]);
        unsigned tries = 0;
        for (unsigned i = 0; i < count && tries < 2; ++i) {
            uint8_t candidate[6];
            const unsigned index = (mix % count + i) % count;
            for (unsigned j = 0; j < 6; ++j) candidate[j] = self->known_macs_[index][j];
            if (same_mac(candidate, previous) || same_mac(candidate, mac)) continue;
            ++tries;
            if (apply(candidate) && self->runDhcp()) {
                publish_lease();
                *reused = true;
                return nullptr;
            }
        }
    }

    // No alternative worked. Restore the exact previous MAC and obtain a new
    // ACK for it, because the old lease may have been released. If that fails,
    // leave the interface unconfigured and allow networkd to keep retrying.
    const bool restored = apply(previous);
    if (restored && self->runDhcp(true)) {
        publish_lease();
        return applied ? "DHCP did not respond for the new MAC; previous MAC restored and DHCP lease reacquired."
                       : "The adapter could not apply the MAC; previous DHCP lease reacquired.";
    }
    self->dhcp_lease_ = {};
    self->cfg_.ip[0] = self->cfg_.mask[0] = self->cfg_.gw[0] = self->cfg_.dns[0] = 0;
    self->publishConfig();
    self->writeStateFiles();
    __atomic_store_n(&self->dhcp_retry_requested_, true, __ATOMIC_RELEASE);
    return restored ? "DHCP did not respond; previous MAC restored without an IP. DHCP recovery pending."
                    : "Could not restore the previous MAC or obtain a lease. DHCP recovery pending.";
}

// Static members
NetworkManagerService* NetworkManagerService::s_self = nullptr;

void NetworkManagerService::StartWorker() {
    NetworkManagerService* self = s_self;
    if (!self || self->threadId_ != 0 || !kos::process::g_thread_manager) return;
    self->threadId_ = kos::process::ThreadManagerAPI::CreateSystemThread((void*)worker_trampoline,
                    kos::process::THREAD_SYSTEM_SERVICE, 8192, kos::process::PRIORITY_LOW, "networkd");
    if (self->threadId_) Logger::LogKV("NetworkManager: worker thread", "started");
#ifdef KOS_TCP_LWIP
    kos::net::tcp_ipv4::StartWorker();
#endif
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
        // The clocks' zone, when the host gave none (kernel/docs/date_time.md)
        if (info.cc[0] && info.cc[1]) kos::kernel::tz::NoteCountry(info.cc);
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
    using namespace kos::drivers::net::e1000;
    auto* self = s_self;
    uint64_t next_lookup = 0, dhcp_retry_at = 0;
    uint32_t link_generation = 0;
    bool dhcp_pending = false;
    for (;;) {
        Service();
        if (__atomic_exchange_n(&self->dhcp_retry_requested_, false, __ATOMIC_ACQ_REL)) {
            dhcp_pending = true;
            dhcp_retry_at = 0;
        }
        E1000Driver::Health health{};
        const bool present = ReadHealth(health);
        if (present && health.generation != link_generation) {
            ConfigLease lease;
            if (lease) {
                link_generation = health.generation;
                // Only a DHCP lease is given up and asked for again; the
                // defaults used without a server stay, as a static address does
                const bool recovering = self->dhcp_configured_ && self->dhcp_lease_.ip;
                kos::net::stack::InvalidateNeighbors();
                auto iface = GetInterface();
                iface.running = health.online;
                if (recovering) iface.up = false;
                SetInterface(iface);
                {
                    uint32_t flags;
                    asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
                    s_public = {};
                    if (flags & 0x200) asm volatile("sti" ::: "memory");
                }
                next_lookup = 0;
                if (recovering) {
                    self->dhcp_lease_ = {};
                    self->known_server_ = 0;
                    self->known_mac_count_ = self->known_mac_next_ = 0;
                    self->cfg_.ip[0] = self->cfg_.mask[0] = self->cfg_.gw[0] = 0;
                    String::strncpy((int8_t*)self->cfg_.dns, (const int8_t*)self->configured_dns_,
                                    sizeof(self->cfg_.dns) - 1);
                    self->publishConfig();
                    self->writeStateFiles();
                    dhcp_pending = true;
                    dhcp_retry_at = 0;
                } else if (health.online) {
                    kos::net::stack::AnnounceAddress();
                }
            }
        }
        if (present && health.online && dhcp_pending && kos::net::stack::NowUs() >= dhcp_retry_at) {
            ConfigLease lease;
            if (lease) {
                if (self->dhcp_lease_.ip && self->cfg_.ip[0]) {
                    // A serialized manual MAC change already obtained a lease.
                    dhcp_pending = false;
                } else if (self->runDhcp(true)) {
                    String::strncpy((int8_t*)self->cfg_.mode, (const int8_t*)"dhcp",
                                    sizeof(self->cfg_.mode)-1);
                    self->publishConfig();
                    self->writeStateFiles();
                    kos::net::stack::AnnounceAddress();
                    dhcp_pending = false;
                } else {
                    dhcp_retry_at = kos::net::stack::NowUs() + 5000000ull;
                }
            }
        }
        kos::net::stack::Poll();
        if (present && health.online && health.generation == link_generation &&
            !dhcp_pending && kos::net::stack::IsReady() && kos::net::stack::NowUs() >= next_lookup) {
            const bool ok = refresh_public();
            // Every 10 minutes once known; retry after 30 s while it fails.
            next_lookup = kos::net::stack::NowUs() + (ok ? 600ull : 30ull) * 1000000ull;
        }
        kos::ui::routemap::ServiceGeo();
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


