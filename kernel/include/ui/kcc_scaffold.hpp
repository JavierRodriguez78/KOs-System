#pragma once
#include <ui/kcc_project.hpp>

namespace kos::ui::kcc_scaffold {
    struct Settings {
        char name[64], author[64], parent[kcc_project::kPathSize], output[64];
    };

    // Validates build paths and creates main.c/project.kcc without replacing
    // an existing directory. Returns nullptr on success.
    const char* Create(const Settings& settings, char (&manifest_path)[kcc_project::kPathSize]);
}
