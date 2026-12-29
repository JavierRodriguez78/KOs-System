#ifndef KOS_HW_INVENTORY_H
#define KOS_HW_INVENTORY_H
#include <kos/user_syscall.h>

/* Hardware inventory for Ring 3 (#333): one typed, read-only, versioned view
   shared by System Info and lshw. kernel/docs/hwinfo-inventory.md describes
   every field.

   One call reads one record: the caller fills size, version, section, index
   and flags; the kernel validates them, fills the rest and copies the whole
   record back. No kernel or physical addresses, handles or driver pointers
   are ever part of a record.

   Serial numbers, asset tags and UUIDs ("identifiers") are copied only when
   the caller asks for them with KOS_HW_WANT_IDENTIFIERS *and* the kernel
   finds that the calling process runs as the administrator (UID 0). In every
   other case their value is empty and their state says why. The decision is
   the kernel's: exports and text views built from these records inherit it. */

#define KOS_HW_INVENTORY_VERSION 1u
#define KOS_HW_RECORD_SIZE       544u
#define KOS_HW_TEXT              64u

/* Sections. Every one but SUMMARY and FIRMWARE may be empty. */
#define KOS_HW_SUMMARY     0u   /* index 0: counts and the state of each source */
#define KOS_HW_SYSTEM      1u   /* index 0 when SMBIOS has a type 1 structure */
#define KOS_HW_BOARD       2u
#define KOS_HW_CHASSIS     3u
#define KOS_HW_MEMORY      4u   /* one record per memory slot, empty slots included */
#define KOS_HW_FIRMWARE    5u   /* index 0, always present */
#define KOS_HW_PCI         6u
#define KOS_HW_DISK        7u
#define KOS_HW_VOLUME      8u
#define KOS_HW_STORAGE_GAP 9u   /* storage controllers no driver reads */
#define KOS_HW_SECTIONS    10u

/* Request flags */
#define KOS_HW_WANT_IDENTIFIERS 0x1u

/* Result flags */
#define KOS_HW_IDS_INCLUDED 0x1u  /* identifiers in this record are complete */
#define KOS_HW_IDS_WITHHELD 0x2u  /* at least one identifier value was left out */
#define KOS_HW_IDS_DENIED   0x4u  /* asked for, but the caller is not the administrator */
#define KOS_HW_CALLER_ADMIN 0x8u  /* an explicit request would be granted */

/* Record status: how much of what the sources should give is here */
#define KOS_HW_COMPLETE    0u
#define KOS_HW_PARTIAL     1u    /* a source answered only in part (see the record) */

/* Section state, in the summary */
#define KOS_HW_SECTION_OK          0u
#define KOS_HW_SECTION_TRUNCATED   1u   /* more items than the inventory keeps */
#define KOS_HW_SECTION_UNAVAILABLE 2u   /* the source is absent or invalid */

/* Where a record's data comes from (bit mask) */
#define KOS_HW_FROM_SMBIOS    0x01u
#define KOS_HW_FROM_LOADER    0x02u   /* boot loader information (boot mode) */
#define KOS_HW_FROM_CPUID     0x04u
#define KOS_HW_FROM_PCI       0x08u   /* PCI configuration space, boot scan */
#define KOS_HW_FROM_DRIVER    0x10u   /* a kernel driver's report */
#define KOS_HW_FROM_ATA       0x20u   /* ATA IDENTIFY DEVICE */
#define KOS_HW_FROM_SECTOR0   0x40u   /* partition table in sector 0 */
#define KOS_HW_FROM_MOUNT     0x80u   /* the file system layer */

/* Field state */
#define KOS_HW_REPORTED       0u
#define KOS_HW_GENERIC        1u   /* a vendor placeholder ("To Be Filled By O.E.M.") */
#define KOS_HW_NOT_REPORTED   2u
#define KOS_HW_NOT_APPLICABLE 3u
#define KOS_HW_WITHHELD       4u   /* an identifier the caller did not get */

typedef struct kos_hw_text {
    uint8_t state, reserved[3];        /* KOS_HW_REPORTED... */
    char value[KOS_HW_TEXT];           /* NUL-terminated, empty unless reported or generic */
} kos_hw_text_t;

/* SMBIOS status (summary.smbios) */
#define KOS_HW_SMBIOS_MISSING      0u
#define KOS_HW_SMBIOS_VALID        1u
#define KOS_HW_SMBIOS_BAD_ENTRY    2u
#define KOS_HW_SMBIOS_OUT_OF_RANGE 3u
#define KOS_HW_SMBIOS_TOO_LARGE    4u
#define KOS_HW_SMBIOS_INACCESSIBLE 5u
#define KOS_HW_SMBIOS_BAD_TABLE    6u

typedef struct kos_hw_summary {
    uint32_t count[KOS_HW_SECTIONS];
    uint8_t state[KOS_HW_SECTIONS];    /* KOS_HW_SECTION_* */
    uint8_t smbios, smbios_major, smbios_minor, smbios_source; /* source: 0 none, 1 legacy scan, 2 EFI table */
    uint32_t smbios_structures, smbios_dropped;   /* items past the decoder's capacity */
    uint32_t installed_kib_lo, installed_kib_hi;  /* sum of installed memory devices */
} kos_hw_summary_t;

typedef struct kos_hw_system {
    kos_hw_text_t manufacturer, product, version, sku, family;
    kos_hw_text_t serial, uuid;        /* identifiers */
} kos_hw_system_t;

typedef struct kos_hw_board {
    kos_hw_text_t manufacturer, product, version, location;
    kos_hw_text_t serial, asset;       /* identifiers */
    uint32_t board_type;               /* SMBIOS code, 0: not reported */
} kos_hw_board_t;

typedef struct kos_hw_chassis {
    kos_hw_text_t manufacturer, version, sku;
    kos_hw_text_t serial, asset;       /* identifiers */
    uint8_t type, lock, reserved[2];   /* type: SMBIOS code (bits 6:0), 0: not reported */
} kos_hw_chassis_t;

#define KOS_HW_SLOT_INSTALLED 0u
#define KOS_HW_SLOT_EMPTY     1u
#define KOS_HW_SLOT_UNKNOWN   2u

typedef struct kos_hw_memory {
    kos_hw_text_t locator, bank, manufacturer, part;
    kos_hw_text_t serial, asset;       /* identifiers */
    uint8_t slot, form_factor, type, soldered;   /* form factor and type: SMBIOS codes */
    uint32_t size_kib_lo, size_kib_hi;
    uint32_t speed, configured_speed;  /* MT/s, 0: not reported */
    uint16_t type_detail, data_width;  /* data width in bits, 0: not reported */
    uint8_t speed_state, reserved[3];  /* field state of speed */
} kos_hw_memory_t;

#define KOS_HW_BOOT_BIOS       0u
#define KOS_HW_BOOT_UEFI       1u
#define KOS_HW_BOOT_UNVERIFIED 2u
#define KOS_HW_SECURE_BOOT_NOT_APPLICABLE 0u
#define KOS_HW_SECURE_BOOT_NOT_AVAILABLE  1u
#define KOS_HW_SECURE_BOOT_UNVERIFIED     2u
#define KOS_HW_VIRTUAL_YES         0u
#define KOS_HW_VIRTUAL_NO_EVIDENCE 1u

typedef struct kos_hw_firmware {
    kos_hw_text_t vendor, version, date;
    char date_iso[12];                 /* "YYYY-MM-DD" or "" */
    uint8_t bios_present;              /* an SMBIOS type 0 structure exists */
    uint8_t uefi_supported;            /* field state: reported = supported, not applicable = not */
    uint8_t vm_flag;                   /* type 0 says "virtual machine" */
    uint8_t release_major, release_minor, ec_major, ec_minor;  /* 0xFF: not reported */
    uint8_t boot, secure_boot, virt;   /* KOS_HW_BOOT_*, KOS_HW_SECURE_BOOT_*, KOS_HW_VIRTUAL_* */
    uint8_t evidence;                  /* KOS_HW_FROM_CPUID / KOS_HW_FROM_SMBIOS: why virtual */
    uint8_t reserved;
    uint16_t segment;                  /* runtime segment, 0: not reported */
    uint32_t rom_kib_lo, rom_kib_hi;   /* 0: not reported */
    char hypervisor[24];               /* known product or raw CPUID signature, "" if none */
} kos_hw_firmware_t;

#define KOS_HW_CATEGORY_DISPLAY 0u
#define KOS_HW_CATEGORY_NETWORK 1u
#define KOS_HW_CATEGORY_AUDIO   2u
#define KOS_HW_CATEGORY_OTHER   3u
#define KOS_HW_DRIVER_NONE     0u
#define KOS_HW_DRIVER_ACTIVE   1u
#define KOS_HW_DRIVER_DETECTED 2u   /* recognised, not operated */
#define KOS_HW_DRIVER_FAILED   3u
#define KOS_HW_LINK_NOT_APPLICABLE 0u
#define KOS_HW_LINK_UNKNOWN        1u
#define KOS_HW_LINK_UP             2u
#define KOS_HW_LINK_DOWN           3u
#define KOS_HW_ORIGIN_NOT_KNOWN    0u
#define KOS_HW_ORIGIN_PARAVIRTUAL  1u
#define KOS_HW_ORIGIN_EMULATED     2u

typedef struct kos_hw_pci {
    uint8_t bus, slot, function, has_subsystem;
    uint16_t vendor, device, subsystem_vendor, subsystem_device;
    uint8_t class_id, subclass, prog_if, revision;
    uint8_t category, driver_state, link, origin;
    char driver[16];                   /* bound driver's name, "" if none */
    char vendor_name[24], device_name[40], class_name[32];   /* "" when not known */
} kos_hw_pci_t;

#define KOS_HW_DISK_ATA         1u
#define KOS_HW_DISK_PACKET      2u   /* ATAPI: not identified by this driver */
#define KOS_HW_DISK_NO_IDENTITY 3u
#define KOS_HW_SCHEME_NOT_READ     0u
#define KOS_HW_SCHEME_BLANK        1u
#define KOS_HW_SCHEME_NO_TABLE     2u
#define KOS_HW_SCHEME_MBR          3u
#define KOS_HW_SCHEME_GPT          4u
#define KOS_HW_SCHEME_WHOLE_DISK   5u
#define KOS_HW_SCHEME_UNRECOGNISED 6u
#define KOS_HW_CHECKSUM_ABSENT 0u
#define KOS_HW_CHECKSUM_VALID  1u
#define KOS_HW_CHECKSUM_BAD    2u

typedef struct kos_hw_partition {
    uint8_t index, type, bootable, beyond_disk;
    uint32_t start, count;             /* sectors */
    char type_name[16];                /* "" when not known */
} kos_hw_partition_t;

typedef struct kos_hw_disk {
    char location[16], bus[16];        /* "ata0-master", "ATA PIO" */
    uint8_t kind, scheme, checksum, partitions;
    uint8_t lba48, removable, reserved[2];
    char model[44], firmware[12];      /* "" when not reported */
    kos_hw_text_t serial;              /* identifier */
    uint32_t sectors_lo, sectors_hi;
    uint32_t logical_bytes, physical_bytes;
    kos_hw_partition_t part[4];
} kos_hw_disk_t;

typedef struct kos_hw_volume {
    char filesystem[16];
    int32_t disk;                      /* index in KOS_HW_DISK */
    uint32_t start;
    uint8_t partition, mounted, reserved[2];  /* partition: 1-4, 0 whole disk or no match */
} kos_hw_volume_t;

typedef struct kos_hw_storage_gap {
    uint8_t bus, slot, function, class_id;
    uint16_t vendor, device;
    uint8_t subclass, prog_if, reserved[2];
    char controller[40];
} kos_hw_storage_gap_t;

typedef struct kos_hw_record {
    /* in */
    uint32_t size, version, section, index, flags;
    /* out */
    uint32_t result, status, sources;  /* KOS_HW_IDS_*, KOS_HW_COMPLETE/PARTIAL, KOS_HW_FROM_* */
    union {
        kos_hw_summary_t summary;
        kos_hw_system_t system;
        kos_hw_board_t board;
        kos_hw_chassis_t chassis;
        kos_hw_memory_t memory;
        kos_hw_firmware_t firmware;
        kos_hw_pci_t pci;
        kos_hw_disk_t disk;
        kos_hw_volume_t volume;
        kos_hw_storage_gap_t gap;
        uint8_t raw[KOS_HW_RECORD_SIZE - 32];
    } u;
} kos_hw_record_t;

#ifdef __cplusplus
static_assert(sizeof(kos_hw_text_t) == 68, "inventory text layout");
static_assert(sizeof(kos_hw_system_t) <= KOS_HW_RECORD_SIZE - 32, "system record fits");
static_assert(sizeof(kos_hw_memory_t) <= KOS_HW_RECORD_SIZE - 32, "memory record fits");
static_assert(sizeof(kos_hw_disk_t) <= KOS_HW_RECORD_SIZE - 32, "disk record fits");
static_assert(sizeof(kos_hw_record_t) == KOS_HW_RECORD_SIZE, "inventory record ABI");
#else
_Static_assert(sizeof(kos_hw_record_t) == KOS_HW_RECORD_SIZE, "inventory record ABI");
#endif

/* Results: KOS_SC_OK; KOS_SC_E_ARGUMENT (size, section, unknown flag);
   KOS_SC_E_VERSION; KOS_SC_E_NOT_FOUND (index past the section's count);
   KOS_SC_E_ADDRESS. */
#if defined(__kcc__)
#define kos_hw_query(rec) __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_HW_INVENTORY), (uint32_t)(rec),KOS_HW_RECORD_SIZE,0)
#elif defined(__i386__)
static inline int32_t kos_hw_query(kos_hw_record_t* rec) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_HW_INVENTORY),
                             (uint32_t)(uintptr_t)rec, sizeof(*rec), 0);
}
#endif
#endif
