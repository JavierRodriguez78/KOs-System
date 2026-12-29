#ifndef KOS_HW_INVENTORY_FORMAT_H
#define KOS_HW_INVENTORY_FORMAT_H
#include <kos/hw_inventory.h>

/* Text of the hardware inventory (#334, #335): turns kos_hw_record_t records
   into label/value lines. One wording for System Info's Hardware tab, its
   copied summary and lshw. Plain C, no libc: Ring 3 programs and the kernel
   both include it.

   Values are only what the record holds. An identifier the record withheld
   is printed as hidden, never filled in: what the kernel left out cannot be
   put back by formatting. */

typedef int (*kos_hw_emit_fn)(void* ctx, const char* label, const char* value);

/* How a withheld identifier reads, depending on the record's result flags */
#define KOS_HW_HIDDEN_ADMIN   "hidden (administrator only)"
#define KOS_HW_HIDDEN_REVEAL  "hidden (reveal to show)"

typedef struct kos_hw_out {
    char* buf;
    unsigned cap, n;
} kos_hw_out_t;

static inline void kos_hw_out_init(kos_hw_out_t* o, char* buf, unsigned cap) {
    o->buf = buf; o->cap = cap; o->n = 0;
    if (cap) buf[0] = 0;
}
static inline void kos_hw_put(kos_hw_out_t* o, const char* s) {
    while (s && *s && o->n + 1 < o->cap) o->buf[o->n++] = *s++;
    if (o->cap) o->buf[o->n] = 0;
}
static inline void kos_hw_put_u(kos_hw_out_t* o, unsigned v) {
    char t[11];
    int i = 0;
    do { t[i++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (i && o->n + 1 < o->cap) o->buf[o->n++] = t[--i];
    if (o->cap) o->buf[o->n] = 0;
}
static inline void kos_hw_put_hex(kos_hw_out_t* o, unsigned v, int digits) {
    while (digits-- > 0) {
        const unsigned x = (v >> (4 * digits)) & 15u;
        if (o->n + 1 < o->cap) o->buf[o->n++] = (char)(x < 10u ? '0' + x : 'a' + x - 10u);
    }
    if (o->cap) o->buf[o->n] = 0;
}
/* Binary units with one decimal, from a size in KiB given as two halves
   (no 64-bit division needed): "8.0 GiB", "640 KiB" */
static inline void kos_hw_put_kib(kos_hw_out_t* o, unsigned lo, unsigned hi) {
    static const char* const unit[] = {"KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    unsigned k = 0, rest = 0;
    while ((hi || lo >= 1024u) && k < 5u) {
        rest = lo & 1023u;
        lo = (lo >> 10) | (hi << 22);
        hi >>= 10;
        ++k;
    }
    kos_hw_put_u(o, lo);
    if (k) { kos_hw_put(o, "."); kos_hw_put_u(o, rest * 10u / 1024u); }
    kos_hw_put(o, " ");
    kos_hw_put(o, unit[k]);
}
/* Sectors (two halves) times a sector size in bytes, as KiB */
static inline void kos_hw_put_sectors(kos_hw_out_t* o, unsigned lo, unsigned hi, unsigned bytes) {
    /* sectors * (bytes / 512) / 2 KiB, in 32-bit pieces (bytes is 512..65536) */
    unsigned per = bytes / 512u, a, b, rlo, rhi;
    if (!per) per = 1;
    a = (lo & 0xFFFFu) * per;
    b = (lo >> 16) * per;
    rlo = a + (b << 16);
    rhi = hi * per + (b >> 16) + (rlo < a ? 1u : 0u);
    kos_hw_put_kib(o, (rlo >> 1) | (rhi << 31), rhi >> 1);
}

/* Where a record's data came from (KOS_HW_FROM_* bits), as a list */
static inline const char* kos_hw_source_name(unsigned bit) {
    switch (bit) {
    case KOS_HW_FROM_SMBIOS: return "SMBIOS";
    case KOS_HW_FROM_LOADER: return "boot loader";
    case KOS_HW_FROM_CPUID: return "CPUID";
    case KOS_HW_FROM_PCI: return "PCI configuration";
    case KOS_HW_FROM_DRIVER: return "drivers";
    case KOS_HW_FROM_ATA: return "ATA IDENTIFY";
    case KOS_HW_FROM_SECTOR0: return "partition table";
    case KOS_HW_FROM_MOUNT: return "file system";
    }
    return 0;
}
static inline void kos_hw_put_sources(kos_hw_out_t* o, unsigned sources) {
    unsigned bit, first = 1;
    for (bit = 1; bit <= KOS_HW_FROM_MOUNT; bit <<= 1) {
        if (!(sources & bit)) continue;
        if (!first) kos_hw_put(o, ", ");
        kos_hw_put(o, kos_hw_source_name(bit));
        first = 0;
    }
    if (first) kos_hw_put(o, "none");
}

/* ---- names (kept equal to the kernel's, checked by a host test) */

static inline const char* kos_hw_chassis_type(unsigned t) {
    static const char* const k[] = {
        0, "Other", "Unknown", "Desktop", "Low Profile Desktop", "Pizza Box", "Mini Tower", "Tower",
        "Portable", "Laptop", "Notebook", "Hand Held", "Docking Station", "All in One", "Sub Notebook",
        "Space-saving", "Lunch Box", "Main Server Chassis", "Expansion Chassis", "SubChassis",
        "Bus Expansion Chassis", "Peripheral Chassis", "RAID Chassis", "Rack Mount Chassis",
        "Sealed-case PC", "Multi-system chassis", "Compact PCI", "Advanced TCA", "Blade",
        "Blade Enclosure", "Tablet", "Convertible", "Detachable", "IoT Gateway", "Embedded PC",
        "Mini PC", "Stick PC",
    };
    return t < sizeof k / sizeof k[0] ? k[t] : 0;
}
static inline const char* kos_hw_board_type(unsigned t) {
    static const char* const k[] = {
        0, "Other", "Unknown", "Server Blade", "Connectivity Switch", "System Management Module",
        "Processor Module", "I/O Module", "Memory Module", "Daughter board", "Motherboard",
        "Processor/Memory Module", "Processor/IO Module", "Interconnect board",
    };
    return t < sizeof k / sizeof k[0] ? k[t] : 0;
}
static inline const char* kos_hw_memory_type(unsigned t) {
    static const char* const k[] = {
        0, "Other", 0, "DRAM", "EDRAM", "VRAM", "SRAM", "RAM", "ROM", "Flash", "EEPROM", "FEPROM",
        "EPROM", "CDRAM", "3DRAM", "SDRAM", "SGRAM", "RDRAM", "DDR", "DDR2", "DDR2 FB-DIMM", 0, 0, 0,
        "DDR3", "FBD2", "DDR4", "LPDDR", "LPDDR2", "LPDDR3", "LPDDR4", "Logical non-volatile",
        "HBM", "HBM2", "DDR5", "LPDDR5", "HBM3",
    };
    return t < sizeof k / sizeof k[0] ? k[t] : 0;
}
static inline const char* kos_hw_form_factor(unsigned f) {
    static const char* const k[] = {
        0, "Other", "Unknown", "SIMM", "SIP", "Chip", "DIP", "ZIP", "Proprietary Card", "DIMM",
        "TSOP", "Row of chips", "RIMM", "SODIMM", "SRIMM", "FB-DIMM", "Die", "CAMM",
    };
    return f < sizeof k / sizeof k[0] ? k[f] : 0;
}
static inline const char* kos_hw_section_name(unsigned s) {
    static const char* const k[KOS_HW_SECTIONS] = {
        "Summary", "System", "Board", "Chassis", "Memory", "BIOS/UEFI", "PCI", "Disks", "Volumes",
        "Storage controllers",
    };
    return s < KOS_HW_SECTIONS ? k[s] : "?";
}

/* ---- fields */

/* A text field: its value, or why there is none. `scratch` holds the result
   when it has to be composed. */
static inline const char* kos_hw_field(const kos_hw_text_t* t, unsigned result, char* scratch, unsigned cap) {
    kos_hw_out_t o;
    switch (t->state) {
    case KOS_HW_REPORTED: return t->value[0] ? t->value : "not reported";
    case KOS_HW_GENERIC:
        kos_hw_out_init(&o, scratch, cap);
        kos_hw_put(&o, "placeholder");
        if (t->value[0]) { kos_hw_put(&o, " (\""); kos_hw_put(&o, t->value); kos_hw_put(&o, "\")"); }
        return scratch;
    case KOS_HW_NOT_APPLICABLE: return "not applicable";
    case KOS_HW_WITHHELD:
        return (result & KOS_HW_CALLER_ADMIN) && !(result & KOS_HW_IDS_DENIED) ? KOS_HW_HIDDEN_REVEAL
                                                                               : KOS_HW_HIDDEN_ADMIN;
    }
    return "not reported";
}

/* Why a section has no records, from the summary */
static inline const char* kos_hw_absent(const kos_hw_summary_t* m, unsigned section) {
    if (section == KOS_HW_SYSTEM || section == KOS_HW_BOARD || section == KOS_HW_CHASSIS ||
        section == KOS_HW_MEMORY) {
        switch (m->smbios) {
        case KOS_HW_SMBIOS_MISSING: return "not available: the firmware has no SMBIOS table";
        case KOS_HW_SMBIOS_BAD_ENTRY: return "not available: the SMBIOS entry point is invalid";
        case KOS_HW_SMBIOS_OUT_OF_RANGE: return "not available: the SMBIOS table is above 4 GiB";
        case KOS_HW_SMBIOS_TOO_LARGE: return "not available: the SMBIOS table is too large";
        case KOS_HW_SMBIOS_INACCESSIBLE: return "not available: the SMBIOS table could not be read";
        case KOS_HW_SMBIOS_BAD_TABLE: return "not available: the SMBIOS table is malformed";
        }
        return section == KOS_HW_MEMORY ? "not available: the firmware lists no memory devices"
                                        : "not available: the firmware does not describe it";
    }
    if (section == KOS_HW_DISK) return "no disk answered on the ATA ports this driver reads";
    if (section == KOS_HW_PCI) return "no PCI function found";
    if (section == KOS_HW_VOLUME) return "no mounted volume";
    if (section == KOS_HW_STORAGE_GAP) return "every storage controller found is read by a driver";
    return "not available";
}

/* ---- records */

#define KOS_HW__EMIT(label, value) do { if (!emit(ctx, (label), (value))) return 0; } while (0)
#define KOS_HW__FIELD(label, field) KOS_HW__EMIT((label), kos_hw_field(&(field), r->result, scratch, sizeof scratch))

static inline int kos_hw_format_firmware(const kos_hw_record_t* r, kos_hw_emit_fn emit, void* ctx) {
    const kos_hw_firmware_t* f = &r->u.firmware;
    char scratch[96], line[96];
    kos_hw_out_t o;
    if (!f->bios_present) KOS_HW__EMIT("Firmware", "not described: no SMBIOS type 0 structure");
    else {
        KOS_HW__FIELD("Vendor", f->vendor);
        KOS_HW__FIELD("Version", f->version);
        if (f->date_iso[0]) KOS_HW__EMIT("Release date", f->date_iso);
        else KOS_HW__FIELD("Release date", f->date);
        if (f->release_major != 0xFF) {
            kos_hw_out_init(&o, line, sizeof line);
            kos_hw_put_u(&o, f->release_major); kos_hw_put(&o, "."); kos_hw_put_u(&o, f->release_minor);
            KOS_HW__EMIT("BIOS release", line);
        }
        if (f->ec_major != 0xFF) {
            kos_hw_out_init(&o, line, sizeof line);
            kos_hw_put_u(&o, f->ec_major); kos_hw_put(&o, "."); kos_hw_put_u(&o, f->ec_minor);
            KOS_HW__EMIT("EC firmware", line);
        }
        if (f->rom_kib_lo || f->rom_kib_hi) {
            kos_hw_out_init(&o, line, sizeof line);
            kos_hw_put_kib(&o, f->rom_kib_lo, f->rom_kib_hi);
            KOS_HW__EMIT("ROM size", line);
        }
        KOS_HW__EMIT("UEFI support", f->uefi_supported == KOS_HW_REPORTED ? "advertised by the board" :
                     f->uefi_supported == KOS_HW_NOT_APPLICABLE ? "not supported" : "not reported");
    }
    KOS_HW__EMIT("Boot mode", f->boot == KOS_HW_BOOT_BIOS ? "BIOS (from the boot loader)" :
                 f->boot == KOS_HW_BOOT_UEFI ? "UEFI (from the boot loader)" :
                 "not verified (the boot loader gave no firmware signal)");
    KOS_HW__EMIT("Secure Boot", f->secure_boot == KOS_HW_SECURE_BOOT_NOT_APPLICABLE ? "not applicable (BIOS boot)" :
                 f->secure_boot == KOS_HW_SECURE_BOOT_NOT_AVAILABLE ? "not available on this boot path" :
                 "not verified");
    kos_hw_out_init(&o, line, sizeof line);
    if (f->virt == KOS_HW_VIRTUAL_YES) {
        kos_hw_put(&o, "yes");
        if (f->hypervisor[0]) { kos_hw_put(&o, ", "); kos_hw_put(&o, f->hypervisor); }
        kos_hw_put(&o, " (");
        if (f->evidence & KOS_HW_FROM_CPUID) kos_hw_put(&o, (f->evidence & KOS_HW_FROM_SMBIOS) ? "CPUID, " : "CPUID");
        if (f->evidence & KOS_HW_FROM_SMBIOS) kos_hw_put(&o, "SMBIOS");
        kos_hw_put(&o, ")");
    } else kos_hw_put(&o, "no evidence");
    KOS_HW__EMIT("Virtual machine", line);
    return 1;
}

static inline int kos_hw_format_memory(const kos_hw_record_t* r, kos_hw_emit_fn emit, void* ctx) {
    const kos_hw_memory_t* m = &r->u.memory;
    char scratch[96], line[128], label[72];
    kos_hw_out_t o, l;
    const char* name;
    kos_hw_out_init(&l, label, sizeof label);
    if (m->locator.state == KOS_HW_REPORTED || m->locator.state == KOS_HW_GENERIC) kos_hw_put(&l, m->locator.value);
    else { kos_hw_put(&l, "Slot "); kos_hw_put_u(&l, r->index + 1u); }
    kos_hw_out_init(&o, line, sizeof line);
    if (m->slot == KOS_HW_SLOT_EMPTY) kos_hw_put(&o, "empty");
    else if (m->slot == KOS_HW_SLOT_UNKNOWN) kos_hw_put(&o, "state not reported");
    else {
        kos_hw_put_kib(&o, m->size_kib_lo, m->size_kib_hi);
        if ((name = kos_hw_memory_type(m->type)) != 0) { kos_hw_put(&o, " "); kos_hw_put(&o, name); }
        if ((name = kos_hw_form_factor(m->form_factor)) != 0) { kos_hw_put(&o, " "); kos_hw_put(&o, name); }
        if (m->configured_speed || m->speed) {
            kos_hw_put(&o, " ");
            kos_hw_put_u(&o, m->configured_speed ? m->configured_speed : m->speed);
            kos_hw_put(&o, " MT/s");
        }
        if (m->manufacturer.state == KOS_HW_REPORTED) { kos_hw_put(&o, ", "); kos_hw_put(&o, m->manufacturer.value); }
        if (m->part.state == KOS_HW_REPORTED) { kos_hw_put(&o, " "); kos_hw_put(&o, m->part.value); }
        if (m->soldered) kos_hw_put(&o, ", soldered");
    }
    KOS_HW__EMIT(label, line);
    if (m->slot == KOS_HW_SLOT_INSTALLED) {
        KOS_HW__FIELD("  Serial number", m->serial);
        if (m->asset.state != KOS_HW_NOT_REPORTED) KOS_HW__FIELD("  Asset tag", m->asset);
    }
    return 1;
}

static inline int kos_hw_format_disk(const kos_hw_record_t* r, kos_hw_emit_fn emit, void* ctx) {
    const kos_hw_disk_t* d = &r->u.disk;
    char scratch[96], line[128], label[40];
    kos_hw_out_t o;
    unsigned i;
    static const char* const scheme[] = {
        "sector 0 not read", "blank (sector 0 all zero)", "no partition table", "MBR",
        "GPT (protective MBR)", "no partition table, file system on the whole disk", "unrecognised partition table",
    };
    kos_hw_out_init(&o, line, sizeof line);
    if (d->kind == KOS_HW_DISK_PACKET) kos_hw_put(&o, "packet device (ATAPI): this driver does not identify it");
    else if (d->kind != KOS_HW_DISK_ATA) kos_hw_put(&o, "answered, but gave no usable identity");
    else {
        kos_hw_put(&o, d->model[0] ? d->model : "model not reported");
        kos_hw_put(&o, ", ");
        kos_hw_put_sectors(&o, d->sectors_lo, d->sectors_hi, d->logical_bytes);
        kos_hw_put(&o, ", firmware ");
        kos_hw_put(&o, d->firmware[0] ? d->firmware : "not reported");
        if (d->scheme < sizeof scheme / sizeof scheme[0]) { kos_hw_put(&o, "; "); kos_hw_put(&o, scheme[d->scheme]); }
    }
    kos_hw_out_init(&o, label, sizeof label);
    kos_hw_put(&o, d->location);
    KOS_HW__EMIT(label, line);
    if (d->kind != KOS_HW_DISK_ATA) return 1;
    KOS_HW__FIELD("  Serial number", d->serial);
    for (i = 0; i < d->partitions && i < 4u; ++i) {
        const kos_hw_partition_t* p = &d->part[i];
        kos_hw_out_init(&o, label, sizeof label);
        kos_hw_put(&o, "  Partition "); kos_hw_put_u(&o, p->index);
        kos_hw_out_init(&o, line, sizeof line);
        kos_hw_put(&o, p->type_name[0] ? p->type_name : "unknown type");
        kos_hw_put(&o, " (type "); kos_hw_put_hex(&o, p->type, 2); kos_hw_put(&o, "), ");
        kos_hw_put_sectors(&o, p->count, 0, d->logical_bytes ? d->logical_bytes : 512u);
        if (p->bootable) kos_hw_put(&o, ", bootable");
        if (p->beyond_disk) kos_hw_put(&o, ", extends beyond the end of the disk");
        KOS_HW__EMIT(label, line);
    }
    return 1;
}

static inline int kos_hw_format_pci(const kos_hw_record_t* r, kos_hw_emit_fn emit, void* ctx) {
    const kos_hw_pci_t* p = &r->u.pci;
    char line[160], label[16];
    kos_hw_out_t o;
    static const char* const state[] = {"no driver", "driver ", "recognised by ", "failed in "};
    kos_hw_out_init(&o, label, sizeof label);
    kos_hw_put_hex(&o, p->bus, 2); kos_hw_put(&o, ":"); kos_hw_put_hex(&o, p->slot, 2);
    kos_hw_put(&o, "."); kos_hw_put_hex(&o, p->function, 1);
    kos_hw_out_init(&o, line, sizeof line);
    if (p->vendor_name[0]) { kos_hw_put(&o, p->vendor_name); kos_hw_put(&o, " "); }
    kos_hw_put(&o, p->device_name[0] ? p->device_name : p->class_name);
    kos_hw_put(&o, " ["); kos_hw_put_hex(&o, p->vendor, 4); kos_hw_put(&o, ":"); kos_hw_put_hex(&o, p->device, 4);
    kos_hw_put(&o, "]");
    kos_hw_put(&o, ", ");
    kos_hw_put(&o, p->driver_state < 4u ? state[p->driver_state] : "?");
    if (p->driver_state != KOS_HW_DRIVER_NONE) kos_hw_put(&o, p->driver[0] ? p->driver : "?");
    if (p->link == KOS_HW_LINK_UP) kos_hw_put(&o, ", link up");
    else if (p->link == KOS_HW_LINK_DOWN) kos_hw_put(&o, ", link down");
    else if (p->link == KOS_HW_LINK_UNKNOWN) kos_hw_put(&o, ", link unknown");
    if (p->origin == KOS_HW_ORIGIN_PARAVIRTUAL) kos_hw_put(&o, ", virtual device");
    else if (p->origin == KOS_HW_ORIGIN_EMULATED) kos_hw_put(&o, ", emulated (hypervisor)");
    KOS_HW__EMIT(label, line);
    return 1;
}

/* Lines of one record. Returns 0 when `emit` asked to stop. */
static inline int kos_hw_format(const kos_hw_record_t* r, kos_hw_emit_fn emit, void* ctx) {
    char scratch[96], line[128];
    kos_hw_out_t o;
    const char* name;
    switch (r->section) {
    case KOS_HW_SYSTEM: {
        const kos_hw_system_t* s = &r->u.system;
        KOS_HW__FIELD("Manufacturer", s->manufacturer);
        KOS_HW__FIELD("Product", s->product);
        KOS_HW__FIELD("Version", s->version);
        if (s->family.state != KOS_HW_NOT_REPORTED) KOS_HW__FIELD("Family", s->family);
        if (s->sku.state != KOS_HW_NOT_REPORTED) KOS_HW__FIELD("SKU", s->sku);
        KOS_HW__FIELD("Serial number", s->serial);
        KOS_HW__FIELD("UUID", s->uuid);
        return 1;
    }
    case KOS_HW_BOARD: {
        const kos_hw_board_t* b = &r->u.board;
        KOS_HW__FIELD("Manufacturer", b->manufacturer);
        KOS_HW__FIELD("Product", b->product);
        KOS_HW__FIELD("Version", b->version);
        if ((name = kos_hw_board_type(b->board_type)) != 0) KOS_HW__EMIT("Type", name);
        if (b->location.state != KOS_HW_NOT_REPORTED) KOS_HW__FIELD("Location", b->location);
        KOS_HW__FIELD("Serial number", b->serial);
        KOS_HW__FIELD("Asset tag", b->asset);
        return 1;
    }
    case KOS_HW_CHASSIS: {
        const kos_hw_chassis_t* c = &r->u.chassis;
        KOS_HW__FIELD("Chassis maker", c->manufacturer);
        KOS_HW__EMIT("Chassis type", (name = kos_hw_chassis_type(c->type)) != 0 ? name : "not reported");
        if (c->version.state != KOS_HW_NOT_REPORTED) KOS_HW__FIELD("Chassis version", c->version);
        KOS_HW__FIELD("Chassis serial", c->serial);
        KOS_HW__FIELD("Chassis asset tag", c->asset);
        return 1;
    }
    case KOS_HW_MEMORY: return kos_hw_format_memory(r, emit, ctx);
    case KOS_HW_FIRMWARE: return kos_hw_format_firmware(r, emit, ctx);
    case KOS_HW_PCI: return kos_hw_format_pci(r, emit, ctx);
    case KOS_HW_DISK: return kos_hw_format_disk(r, emit, ctx);
    case KOS_HW_VOLUME: {
        const kos_hw_volume_t* v = &r->u.volume;
        kos_hw_out_init(&o, line, sizeof line);
        kos_hw_put(&o, v->filesystem); kos_hw_put(&o, " on disk "); kos_hw_put_u(&o, (unsigned)v->disk + 1u);
        if (v->partition) { kos_hw_put(&o, " partition "); kos_hw_put_u(&o, v->partition); }
        else if (!v->start) kos_hw_put(&o, " (whole disk)");
        kos_hw_put(&o, v->mounted ? ", mounted" : ", not mounted");
        KOS_HW__EMIT("Volume", line);
        return 1;
    }
    case KOS_HW_STORAGE_GAP: {
        const kos_hw_storage_gap_t* g = &r->u.gap;
        kos_hw_out_init(&o, line, sizeof line);
        kos_hw_put_hex(&o, g->bus, 2); kos_hw_put(&o, ":"); kos_hw_put_hex(&o, g->slot, 2); kos_hw_put(&o, ".");
        kos_hw_put_hex(&o, g->function, 1); kos_hw_put(&o, " "); kos_hw_put(&o, g->controller);
        kos_hw_put(&o, " ["); kos_hw_put_hex(&o, g->vendor, 4); kos_hw_put(&o, ":"); kos_hw_put_hex(&o, g->device, 4);
        kos_hw_put(&o, "]: no driver reads it");
        KOS_HW__EMIT("Not read", line);
        return 1;
    }
    }
    return 1;
}

#undef KOS_HW__FIELD
#undef KOS_HW__EMIT
/* ---- views: the groups of sections System Info and lshw show */

enum {
    KOS_HW_VIEW_COMPUTER, KOS_HW_VIEW_BOARD, KOS_HW_VIEW_FIRMWARE,
    KOS_HW_VIEW_MEMORY, KOS_HW_VIEW_DISKS, KOS_HW_VIEW_PCI, KOS_HW_VIEWS
};

/* The view's title, and its key for lshw -s and JSON */
static inline const char* kos_hw_view_name(unsigned v) {
    static const char* const k[KOS_HW_VIEWS] = {"Computer", "Board", "BIOS/UEFI", "Memory", "Disks", "PCI"};
    return v < KOS_HW_VIEWS ? k[v] : "?";
}
static inline const char* kos_hw_view_key(unsigned v) {
    static const char* const k[KOS_HW_VIEWS] = {"computer", "board", "firmware", "memory", "disks", "pci"};
    return v < KOS_HW_VIEWS ? k[v] : "?";
}
/* A section's key for JSON */
static inline const char* kos_hw_section_key(unsigned s) {
    static const char* const k[KOS_HW_SECTIONS] = {
        "summary", "system", "board", "chassis", "memory", "firmware", "pci", "disks", "volumes",
        "storage_controllers",
    };
    return s < KOS_HW_SECTIONS ? k[s] : "?";
}

/* The sections of a view, in order; `ids` says whether a section has
   identifiers to ask for. Returns how many (at most 3). */
static inline unsigned kos_hw_view_sections(unsigned v, unsigned section[3], unsigned char ids[3]) {
    switch (v) {
    case KOS_HW_VIEW_COMPUTER:
        section[0] = KOS_HW_SYSTEM; ids[0] = 1; section[1] = KOS_HW_CHASSIS; ids[1] = 1; return 2;
    case KOS_HW_VIEW_BOARD: section[0] = KOS_HW_BOARD; ids[0] = 1; return 1;
    case KOS_HW_VIEW_FIRMWARE: section[0] = KOS_HW_FIRMWARE; ids[0] = 0; return 1;
    case KOS_HW_VIEW_MEMORY: section[0] = KOS_HW_MEMORY; ids[0] = 1; return 1;
    case KOS_HW_VIEW_DISKS:
        section[0] = KOS_HW_DISK; ids[0] = 1; section[1] = KOS_HW_VOLUME; ids[1] = 0;
        section[2] = KOS_HW_STORAGE_GAP; ids[2] = 0; return 3;
    case KOS_HW_VIEW_PCI: section[0] = KOS_HW_PCI; ids[0] = 0; return 1;
    }
    return 0;
}

/* A section with no records that needs no explanation (nothing mounted,
   nothing left unread) */
static inline int kos_hw_quiet_when_empty(unsigned section) {
    return section == KOS_HW_VOLUME || section == KOS_HW_STORAGE_GAP;
}

/* Why a section with records is incomplete, or 0 */
static inline const char* kos_hw_section_status(unsigned state, unsigned partial, unsigned section) {
    if (state == KOS_HW_SECTION_TRUNCATED) return "more items than the inventory keeps";
    if (partial && section == KOS_HW_FIRMWARE) return "partial: see the fields marked not verified";
    if (partial) return "partial: a source answered only in part";
    return 0;
}

/* Prepares `r` to ask for one record */
static inline void kos_hw_request(kos_hw_record_t* r, unsigned section, unsigned index, int ids) {
    unsigned char* p = (unsigned char*)r;
    unsigned i;
    for (i = 0; i < sizeof *r; ++i) p[i] = 0;
    r->size = sizeof *r;
    r->version = KOS_HW_INVENTORY_VERSION;
    r->section = section;
    r->index = index;
    r->flags = ids ? KOS_HW_WANT_IDENTIFIERS : 0;
}

#endif
