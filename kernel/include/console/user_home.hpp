#pragma once
#include <lib/stdio.hpp>
#include <services/user_home_path.hpp>
#include <services/user_service.hpp>

namespace kos::console::user_home {
namespace paths = kos::services::user_home;

inline int ChangeDirectory(const char* path) {
    if (!paths::IsShortcut(path)) return kos::sys::table()->chdir(path);
    const auto* users = kos::services::GetUserService();
    const auto* actor = users ? users->CurrentUser() : nullptr;
    char canonical[paths::PathCapacity];
    if (!actor || !paths::ExpandShortcut(path, actor->uid, canonical, sizeof(canonical))) return -1;
    return kos::sys::table()->chdir(canonical);
}

inline const char* PromptPath(const char* path, const kos::services::UserService* users,
                              char (&display)[paths::PathCapacity]) {
    const auto* actor = users ? users->CurrentUser() : nullptr;
    return actor && paths::Abbreviate(path, actor->uid, display, sizeof(display)) ? display : path;
}
}
