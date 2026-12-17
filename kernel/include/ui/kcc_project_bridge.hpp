#pragma once
#include <kos/kcc_project.h>

namespace kos::ui::kcc_project_bridge {
    int32_t Create(const kos_kcc_project_settings_t* settings, char* path, char* error);
    int32_t ReadPlan(const char* path, kos_kcc_project_plan_t* plan, char* error);
}
