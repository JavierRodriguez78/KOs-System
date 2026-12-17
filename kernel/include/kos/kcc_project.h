#ifndef KOS_PROJECT_ABI_H
#define KOS_PROJECT_ABI_H

#include <lib/libc/stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Internal KOs IDE bridge for the legacy C application ABI.
   Paths are absolute, caller-owned, and bounded; no kernel pointers returned. */
typedef struct kos_kcc_project_settings {
    char name[64], author[64], parent[128], output[64];
} kos_kcc_project_settings_t;

typedef struct kos_kcc_project_plan {
    char name[64];
    char entry[128], output[128], build_cwd[128], run_cwd[128];
    char compile[256], run[128];
} kos_kcc_project_plan_t;

int32_t kos_kcc_project_create(const kos_kcc_project_settings_t* settings,
                               char manifest[128], char error[128]);
int32_t kos_kcc_project_plan(const char manifest[128], kos_kcc_project_plan_t* plan,
                             char error[128]);

#ifdef __cplusplus
}
#endif
#endif
