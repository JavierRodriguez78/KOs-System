#ifndef KOS_USER_SYSTEM_H
#define KOS_USER_SYSTEM_H

#include <kos/user_syscall.h>

typedef struct kos_user_rtc_info {
    uint32_t size;
    uint16_t year;
    uint8_t month, day, hour, minute, second, reserved;
} kos_user_rtc_info_t;

typedef struct kos_user_memory_info {
    uint32_t size, page_bytes, total_frames, free_frames;
    uint32_t heap_bytes, heap_used;
} kos_user_memory_info_t;

#define KOS_USER_PCI_LIMIT 96u
#define KOS_USER_PCI_TRUNCATED 1u

typedef struct kos_user_hardware_info {
    uint32_t size, online_cpus, pci_count, flags;
} kos_user_hardware_info_t;

typedef struct kos_user_pci_entry {
    uint32_t size;
    uint16_t vendor, device;
    uint8_t bus, slot, function, class_id, subclass, prog_if, revision, reserved;
} kos_user_pci_entry_t;

#ifdef __cplusplus
static_assert(sizeof(kos_user_rtc_info_t) == 12, "RTC snapshot layout");
static_assert(sizeof(kos_user_memory_info_t) == 24, "Memory snapshot layout");
static_assert(sizeof(kos_user_hardware_info_t) == 16, "Hardware summary layout");
static_assert(sizeof(kos_user_pci_entry_t) == 16, "PCI inventory layout");
#else
_Static_assert(sizeof(kos_user_rtc_info_t) == 12, "RTC snapshot layout");
_Static_assert(sizeof(kos_user_memory_info_t) == 24, "Memory snapshot layout");
_Static_assert(sizeof(kos_user_hardware_info_t) == 16, "Hardware summary layout");
_Static_assert(sizeof(kos_user_pci_entry_t) == 16, "PCI inventory layout");
#endif

#endif
