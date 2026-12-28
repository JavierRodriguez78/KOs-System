#ifndef KOS_USER_PROCESS_MONITOR_H
#define KOS_USER_PROCESS_MONITOR_H

#include <kos/user_syscall.h>

#define KOS_USER_MONITOR_ROWS 32u
#define KOS_USER_MONITOR_NAME 20u
#define KOS_USER_MONITOR_HZ 100u
#define KOS_USER_SLEEP_MAX 100u

#define KOS_TOP_COLS 80u
#define KOS_TOP_ROWS 25u
#define KOS_TOP_CPUS 16u
#define KOS_TOP_QUERY 0u
#define KOS_TOP_PRESENT 1u

typedef struct kos_top_panel_info {
    uint32_t cols, rows, online_cpus;
    struct { uint32_t busy, idle; } cpu[KOS_TOP_CPUS];
} kos_top_panel_info_t;

#define KOS_USER_PROC_READY 1u
#define KOS_USER_PROC_RUNNING 2u
#define KOS_USER_PROC_WAITING 3u
#define KOS_USER_PROC_STOPPED 4u

/* Where a row may run (#325). affinity: the one CPU allowed to run it, or
   KOS_USER_AFFINITY_ANY. KOS_USER_ROW_MIGRATE: moves between CPUs at user
   mode boundaries (affinity::kMigrate, #324; affinity is then ANY).
   KOS_USER_ROW_NEW: has not run yet, so cpu means nothing. */
#define KOS_USER_AFFINITY_ANY 0xFFu
#define KOS_USER_ROW_MIGRATE  0x01u
#define KOS_USER_ROW_NEW      0x02u
#define KOS_USER_ROW_FLAGS    0x03u

typedef struct kos_user_monitor_row {
    uint32_t pid, runtime_ticks;
    uint8_t cpu, state;               /* cpu: the CPU running it, else the last one */
    uint8_t affinity, flags;          /* were uint16_t reserved (0) before #325 */
    char name[KOS_USER_MONITOR_NAME];
} kos_user_monitor_row_t;

typedef struct kos_user_monitor_info {
    uint32_t size, tick, count, reserved;
    kos_user_monitor_row_t rows[KOS_USER_MONITOR_ROWS];
} kos_user_monitor_info_t;

#ifdef __cplusplus
static_assert(sizeof(kos_user_monitor_row_t) == 32, "Process monitor row ABI");
static_assert(sizeof(kos_user_monitor_info_t) == 1040, "Process monitor snapshot ABI");
#else
_Static_assert(sizeof(kos_user_monitor_row_t) == 32, "Process monitor row ABI");
_Static_assert(sizeof(kos_user_monitor_info_t) == 1040, "Process monitor snapshot ABI");
#endif
#endif
