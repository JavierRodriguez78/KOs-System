#include <hwinfo/smbios_store.hpp>
#include <memory/paging.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

using namespace kos::common;
using kos::memory::Paging;

namespace kos::hwinfo {
namespace {

constexpr uint32_t kIdentityEnd = 64u * 1024u * 1024u;   // mapped by Paging::Init
constexpr uint32_t kPage = 4096;

uint8_t s_table[smbios::kMaxTable];
smbios::Result s_result;
smbios::Inventory s_inventory;

const char* Value(const smbios::Text& t) {
    return t.state == smbios::Field::Reported ? t.value : smbios::FieldName(t.state);
}

// One summary line: models and sizes only, never serials, asset tags or UUIDs.
void LogInventory() {
    const auto& inv = s_inventory;
    uint32_t installed = 0, empty = 0, unknown = 0, soldered = 0;
    for (uint32_t i = 0; i < inv.memory; ++i) {
        const auto& m = inv.slot[i];
        if (m.slot == smbios::Slot::Installed) { ++installed; soldered += m.soldered; }
        else if (m.slot == smbios::Slot::Empty) ++empty;
        else ++unknown;
    }
    const char* chassis = inv.chassis_count ? smbios::ChassisTypeName(inv.chassis[0].type) : nullptr;
    char line[200];
    kos::sys::snprintf(line, sizeof line,
        "SMBIOS: system %s / %s; %u board(s); chassis %s; memory devices %u: %u installed (%u soldered), %u empty, %u unknown, %u MiB",
        inv.has_system ? Value(inv.system.manufacturer) : "not reported",
        inv.has_system ? Value(inv.system.product) : "not reported",
        unsigned(inv.boards), chassis ? chassis : "not reported", unsigned(inv.memory),
        unsigned(installed), unsigned(soldered), unsigned(empty), unsigned(unknown),
        unsigned(inv.installed_kib / 1024));
    kos::console::Logger::Log(line);
}

// Reads physical memory through the identity map. Pages above the boot
// identity map are mapped Present-only (read-only, supervisor) for the
// copy and removed straight after; a page already mapped elsewhere is
// refused rather than overwritten.
struct PhysReader final : smbios::Reader {
    bool Read(uint64_t phys, void* out, uint32_t len) override {
        if (!len) return true;
        if (phys >= smbios::kLimit || len > smbios::kLimit - phys) return false;
        const uint32_t first = uint32_t(phys) & ~(kPage - 1);
        const uint32_t last = uint32_t(phys + len - 1) & ~(kPage - 1);
        constexpr uint32_t kMaxTemp = smbios::kMaxTable / kPage + 2;
        uint32_t temp[kMaxTemp];
        uint32_t ntemp = 0;
        bool ok = true;
        for (uint32_t p = first;; p += kPage) {
            if (p >= kIdentityEnd) {
                const uint32_t got = uint32_t(Paging::GetPhys(virt_addr_t(p)));
                if (!got) {
                    if (ntemp == kMaxTemp) { ok = false; break; }
                    Paging::MapPage(virt_addr_t(p), phys_addr_t(p), Paging::Present);
                    // MapPage refuses reserved windows silently: check it took.
                    if ((uint32_t(Paging::GetPhys(virt_addr_t(p))) & ~(kPage - 1)) != p) { ok = false; break; }
                    temp[ntemp++] = p;
                } else if ((got & ~(kPage - 1)) != p) {
                    ok = false;
                    break;
                }
            }
            if (p == last) break;
        }
        if (ok) {
            const auto* src = reinterpret_cast<const volatile uint8_t*>(uint32_t(phys));
            auto* dst = static_cast<uint8_t*>(out);
            for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
        }
        for (uint32_t i = 0; i < ntemp; ++i) Paging::UnmapPage(virt_addr_t(temp[i]));
        return ok;
    }
};

}  // namespace

void CaptureSmbios(const void* multiboot_info, uint32_t multiboot_magic) {
    PhysReader mem;
    const auto boot = smbios::ReadBoot(static_cast<const uint8_t*>(multiboot_info), multiboot_magic);
    s_result = smbios::Discover(mem, boot, s_table, sizeof s_table);
    const auto& r = s_result;
    char line[160];
    if (r.status == smbios::Status::Valid) {
        kos::sys::snprintf(line, sizeof line, "SMBIOS: %u.%u (%s, %s, entry 0x%x), table 0x%x %u bytes, %u structures%s",
                 unsigned(r.major), unsigned(r.minor), smbios::FirmwareName(r.firmware), smbios::SourceName(r.source),
                 unsigned(r.entry), unsigned(r.table), unsigned(r.length), unsigned(r.structures),
                 r.end_marker ? "" : ", no end-of-table");
    } else {
        kos::sys::snprintf(line, sizeof line, "SMBIOS: %s (%s, %s)", smbios::StatusName(r.status),
                 smbios::FirmwareName(r.firmware), smbios::SourceName(r.source));
    }
    kos::console::Logger::Log(line);
    if (r.status == smbios::Status::Valid) {
        smbios::Decode(s_table, r.length, r.major, r.minor, s_inventory);
        LogInventory();
    }
}

const smbios::Result& SmbiosResult() { return s_result; }
const smbios::Inventory* SmbiosInventory() {
    return s_result.status == smbios::Status::Valid ? &s_inventory : nullptr;
}
const uint8_t* SmbiosTable() { return s_result.status == smbios::Status::Valid ? s_table : nullptr; }

}  // namespace kos::hwinfo
