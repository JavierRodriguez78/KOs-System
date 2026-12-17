#pragma once
#include <ui/kcc_project.hpp>
#include <kos/kcc_project.h>

namespace kos::ui::kcc_scaffold {
    using Settings = kos_kcc_project_settings_t;

    // Validates build paths and creates main.c/project.kcc without replacing
    // an existing directory. Returns nullptr on success.
    const char* Create(const Settings& settings, char (&manifest_path)[kcc_project::kPathSize]);
}
