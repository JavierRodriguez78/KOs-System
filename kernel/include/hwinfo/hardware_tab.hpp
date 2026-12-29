#pragma once
#include <kos/hw_inventory_format.h>

// System Info's Hardware tab (#334). Pure: the lines of each view, the summary
// copied to the clipboard and the identifiers an administrator may copy, all
// from inventory records (#333). The caller supplies the query, so the kernel
// passes its authorized one and the host tests a fake.
namespace kos::hwinfo::tab {

// Fills `record` (size, version, section, index and flags already set) and
// returns a KOS_SC_* code, as KOS_SC_HW_INVENTORY does.
using QueryFn = int32_t (*)(kos_hw_record_t& record, void* ctx);

enum class View : uint8_t { System, Board, Firmware, Memory, Disks, Pci, Count };
constexpr uint32_t kViews = uint32_t(View::Count);

inline const char* ViewName(View v) {
    static const char* const k[kViews] = {"Computer", "Board", "BIOS/UEFI", "Memory", "Disks", "PCI"};
    return uint32_t(v) < kViews ? k[uint32_t(v)] : "?";
}

constexpr uint32_t kLines = 160, kWidth = 112;
struct Lines {
    char text[kLines][kWidth];
    uint32_t count = 0;
    bool truncated = false;
};

inline void Put(Lines& out, const char* label, const char* value) {
    if (out.count >= kLines) { out.truncated = true; return; }
    kos_hw_out_t o;
    kos_hw_out_init(&o, out.text[out.count++], kWidth);
    kos_hw_put(&o, label);
    if (value) { kos_hw_put(&o, "\t"); kos_hw_put(&o, value); }
}

inline int EmitLine(void* ctx, const char* label, const char* value) {
    Put(*static_cast<Lines*>(ctx), label, value);
    return 1;
}

inline int32_t Ask(QueryFn q, void* ctx, kos_hw_record_t& r, uint32_t section, uint32_t index, bool ids) {
    uint8_t* p = reinterpret_cast<uint8_t*>(&r);
    for (uint32_t i = 0; i < sizeof r; ++i) p[i] = 0;
    r.size = sizeof r;
    r.version = KOS_HW_INVENTORY_VERSION;
    r.section = section;
    r.index = index;
    r.flags = ids ? KOS_HW_WANT_IDENTIFIERS : 0;
    return q(r, ctx);
}

inline void Sources(uint32_t s, char* out, uint32_t cap) {
    static const struct { uint32_t bit; const char* name; } k[] = {
        {KOS_HW_FROM_SMBIOS, "SMBIOS"}, {KOS_HW_FROM_LOADER, "boot loader"}, {KOS_HW_FROM_CPUID, "CPUID"},
        {KOS_HW_FROM_PCI, "PCI configuration"}, {KOS_HW_FROM_DRIVER, "drivers"}, {KOS_HW_FROM_ATA, "ATA IDENTIFY"},
        {KOS_HW_FROM_SECTOR0, "partition table"}, {KOS_HW_FROM_MOUNT, "file system"},
    };
    kos_hw_out_t o;
    kos_hw_out_init(&o, out, cap);
    bool first = true;
    for (const auto& e : k) {
        if (!(s & e.bit)) continue;
        if (!first) kos_hw_put(&o, ", ");
        kos_hw_put(&o, e.name);
        first = false;
    }
    if (first) kos_hw_put(&o, "none");
}

// What the user may do about identifiers, as one line; none when the
// section reported no identifier at all (nothing is hidden then).
inline const char* Access(bool any, bool revealed, uint32_t result) {
    if (!any || !(result & (KOS_HW_IDS_INCLUDED | KOS_HW_IDS_WITHHELD))) return nullptr;
    if (result & KOS_HW_IDS_INCLUDED) return "shown (revealed by an administrator)";
    if (revealed && (result & KOS_HW_IDS_DENIED)) return "hidden: only an administrator can reveal them";
    if (result & KOS_HW_CALLER_ADMIN) return "hidden: press Reveal IDs to show them";
    return "hidden: only an administrator can reveal them";
}

struct Section { uint32_t id; bool ids; };

inline uint32_t SectionsOf(View v, Section (&s)[3]) {
    switch (v) {
    case View::System: s[0] = {KOS_HW_SYSTEM, true}; s[1] = {KOS_HW_CHASSIS, true}; return 2;
    case View::Board: s[0] = {KOS_HW_BOARD, true}; return 1;
    case View::Firmware: s[0] = {KOS_HW_FIRMWARE, false}; return 1;
    case View::Memory: s[0] = {KOS_HW_MEMORY, true}; return 1;
    case View::Disks: s[0] = {KOS_HW_DISK, true}; s[1] = {KOS_HW_VOLUME, false}; s[2] = {KOS_HW_STORAGE_GAP, false};
        return 3;
    case View::Pci: s[0] = {KOS_HW_PCI, false}; return 1;
    default: return 0;
    }
}

// The lines of one view. `reveal` asks for identifiers; the query decides.
// Never fails: a missing inventory or section becomes an explanation.
inline void Build(QueryFn q, void* ctx, View v, bool reveal, Lines& out) {
    out.count = 0;
    out.truncated = false;
    kos_hw_record_t r;
    if (Ask(q, ctx, r, KOS_HW_SUMMARY, 0, false) != KOS_SC_OK) {
        Put(out, "Inventory", "not available from the kernel");
        return;
    }
    const kos_hw_summary_t summary = r.u.summary;
    Section sec[3];
    const uint32_t n = SectionsOf(v, sec);
    char scratch[96];
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t id = sec[k].id, count = summary.count[id];
        if (n > 1 && (count || id == KOS_HW_DISK || id == KOS_HW_SYSTEM)) Put(out, kos_hw_section_name(id), nullptr);
        if (!count) {
            if (id == KOS_HW_VOLUME || id == KOS_HW_STORAGE_GAP) continue;   // nothing to explain
            Put(out, "Status", kos_hw_absent(&summary, id));
            continue;
        }
        uint32_t sources = 0, partial = 0, result = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (Ask(q, ctx, r, id, i, reveal && sec[k].ids) != KOS_SC_OK) {
                Put(out, "Status", "record not available");
                continue;
            }
            sources |= r.sources;
            partial += r.status == KOS_HW_PARTIAL;
            result |= r.result;
            kos_hw_format(&r, EmitLine, &out);
        }
        Sources(sources, scratch, sizeof scratch);
        Put(out, "Source", scratch);
        if (summary.state[id] == KOS_HW_SECTION_TRUNCATED) Put(out, "Status", "more items than the inventory keeps");
        else if (partial && id == KOS_HW_FIRMWARE) Put(out, "Status", "partial: see the fields marked not verified");
        else if (partial) Put(out, "Status", "partial: a source answered only in part");
        if (const char* a = Access(sec[k].ids, reveal, result)) Put(out, "Identifiers", a);
    }
}

// ---- text for the clipboard

struct Text {
    char* buf; uint32_t cap; uint32_t n;
};
inline void Append(Text& t, const char* s) {
    while (s && *s && t.n + 1 < t.cap) t.buf[t.n++] = *s++;
    if (t.cap) t.buf[t.n] = 0;
}
inline bool Hidden(const char* v) {
    const char* h = "hidden (";
    for (uint32_t i = 0; h[i]; ++i) if (v[i] != h[i]) return false;
    return true;
}
inline int EmitSummary(void* ctx, const char* label, const char* value) {
    Text& t = *static_cast<Text*>(ctx);
    if (value && Hidden(value)) return 1;          // the summary has no identifier lines at all
    Append(t, label);
    if (value) { Append(t, ": "); Append(t, value); }
    Append(t, "\n");
    return 1;
}

// Every view, without identifiers: the query is never asked for them.
inline uint32_t Summary(QueryFn q, void* ctx, char* out, uint32_t cap) {
    Text t{out, cap, 0};
    if (cap) out[0] = 0;
    kos_hw_record_t r;
    Append(t, "KOs hardware summary (no serial numbers or UUIDs)\n");
    if (Ask(q, ctx, r, KOS_HW_SUMMARY, 0, false) != KOS_SC_OK) { Append(t, "Inventory not available\n"); return t.n; }
    const kos_hw_summary_t summary = r.u.summary;
    for (uint32_t v = 0; v < kViews; ++v) {
        Section sec[3];
        const uint32_t n = SectionsOf(View(v), sec);
        Append(t, "\n== ");
        Append(t, ViewName(View(v)));
        Append(t, " ==\n");
        for (uint32_t k = 0; k < n; ++k) {
            const uint32_t id = sec[k].id, count = summary.count[id];
            if (!count) {
                if (id != KOS_HW_VOLUME && id != KOS_HW_STORAGE_GAP) { EmitSummary(&t, "Status", kos_hw_absent(&summary, id)); }
                continue;
            }
            for (uint32_t i = 0; i < count; ++i)
                if (Ask(q, ctx, r, id, i, false) == KOS_SC_OK) kos_hw_format(&r, EmitSummary, &t);
        }
    }
    return t.n;
}

// The identifiers the query grants, one per line; 0 bytes when none was
// included (not an administrator, or nothing reported).
inline uint32_t Identifiers(QueryFn q, void* ctx, char* out, uint32_t cap) {
    Text t{out, cap, 0};
    if (cap) out[0] = 0;
    kos_hw_record_t r;
    if (Ask(q, ctx, r, KOS_HW_SUMMARY, 0, false) != KOS_SC_OK) return 0;
    const kos_hw_summary_t summary = r.u.summary;
    bool any = false;
    auto line = [&](const char* label, const kos_hw_text_t& f) {
        if (f.state != KOS_HW_REPORTED || !f.value[0]) return;
        Append(t, label); Append(t, ": "); Append(t, f.value); Append(t, "\n");
        any = true;
    };
    char label[64];
    const uint32_t ids[] = {KOS_HW_SYSTEM, KOS_HW_BOARD, KOS_HW_CHASSIS, KOS_HW_MEMORY, KOS_HW_DISK};
    for (uint32_t id : ids) {
        for (uint32_t i = 0; i < summary.count[id]; ++i) {
            if (Ask(q, ctx, r, id, i, true) != KOS_SC_OK || !(r.result & KOS_HW_IDS_INCLUDED)) continue;
            kos_hw_out_t o;
            switch (id) {
            case KOS_HW_SYSTEM: line("System serial number", r.u.system.serial); line("System UUID", r.u.system.uuid); break;
            case KOS_HW_BOARD: line("Board serial number", r.u.board.serial); line("Board asset tag", r.u.board.asset); break;
            case KOS_HW_CHASSIS: line("Chassis serial number", r.u.chassis.serial); line("Chassis asset tag", r.u.chassis.asset); break;
            case KOS_HW_MEMORY:
                kos_hw_out_init(&o, label, sizeof label);
                kos_hw_put(&o, "Memory ");
                if (r.u.memory.locator.state == KOS_HW_REPORTED) kos_hw_put(&o, r.u.memory.locator.value);
                else { kos_hw_put(&o, "slot "); kos_hw_put_u(&o, i + 1); }
                kos_hw_put(&o, " serial number");
                line(label, r.u.memory.serial);
                break;
            case KOS_HW_DISK:
                kos_hw_out_init(&o, label, sizeof label);
                kos_hw_put(&o, "Disk "); kos_hw_put(&o, r.u.disk.location); kos_hw_put(&o, " serial number");
                line(label, r.u.disk.serial);
                break;
            }
        }
    }
    if (!any) { t.n = 0; if (cap) out[0] = 0; }
    return t.n;
}

}  // namespace kos::hwinfo::tab
