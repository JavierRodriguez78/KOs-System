#include <kernel/boot_options.hpp>
#include <lib/sysapi.hpp>
#include <lib/stdio.hpp>
#include <lib/user_file_io.hpp>
#include <services/user_service.hpp>
#include <ui/kcc_scaffold.hpp>
#include <ui/kcc_tree.hpp>
#include <fs/filesystem.hpp>

namespace kos::ui::kcc_scaffold {
namespace {
    using kos::common::uint32_t;
    using kos::common::int32_t;
    using kos::common::int8_t;
    using kos::common::uint8_t;
    constexpr uint32_t kPath = kcc_project::kPathSize;
    constexpr char kMain[] =
        "#include <stdio.h>\n\nint main(void) {\n"
        "    printf(\"Hello from KOs!\\n\");\n    return 0;\n}\n";

    constexpr char kRing3Main[] =
        "#include <stdio.h>\n\nint main(void) {\n"
        "    puts(\"Hello from KOs Ring 3!\");\n    return 0;\n}\n";

    uint32_t length(const char* s) {
        uint32_t n = 0;
        while (s[n]) ++n;
        return n;
    }

    bool append(char* dst, uint32_t cap, const char* src) {
        const uint32_t n = length(dst), more = length(src);
        if (n + more >= cap) return false;
        for (uint32_t i = 0; i <= more; ++i) dst[n + i] = src[i];
        return true;
    }

    bool join(char (&dst)[kPath], const char* base, const char* name) {
        dst[0] = 0;
        return append(dst, kPath, base) && append(dst, kPath, "/") && append(dst, kPath, name);
    }

    bool field_ok(const char* s) {
        for (; *s; ++s) {
            const auto c = static_cast<unsigned char>(*s);
            if (c < 32 || c == 127) return false;
        }
        return true;
    }

    bool component_ok(const char* s, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) if (s[i] == '/') return false;
        const auto* part = reinterpret_cast<const int8_t*>(s);
        return fs::vfat::ValidateComponent(part, n) && !fs::vfat::Reserved(part, n);
    }

    bool parent_ok(const char* path) {
        uint32_t n = length(path);
        if (n < 5 || path[0] != '/') return false;
        char root[6] = {path[0], path[1], path[2], path[3], path[4], 0};
        if (!kcc_tree::EqualPath(root, "/home")) return false;
        for (uint32_t i = 5; i < n;) {
            if (path[i++] != '/') return false;
            const uint32_t start = i;
            while (i < n && path[i] != '/') ++i;
            if (!component_ok(path + start, i - start)) return false;
        }
        return true;
    }

    int32_t exists(fs::Filesystem& disk, const char* base, const char* name) {
        struct Lookup { const char* name; bool found; } ctx{name, false};
        const auto n = disk.EnumDirV2(reinterpret_cast<const int8_t*>(base),
            [](const fs::DirEntryV2* e, void* raw) {
                auto& ctx = *static_cast<Lookup*>(raw);
                ctx.found = kcc_tree::EqualPath(reinterpret_cast<const char*>(e->name), ctx.name)
                         || kcc_tree::EqualPath(reinterpret_cast<const char*>(e->shortName), ctx.name);
                return !ctx.found;
            }, &ctx);
        return n < 0 ? -1 : ctx.found ? 1 : 0;
    }

    struct Transaction {
        const Settings& settings;
        const char* directory;
        const char* body;
        const char* starter;
        bool make_home;
        const char* error;
    };

    int32_t publish(fs::Filesystem& disk, void* raw) {
        auto& t = *static_cast<Transaction*>(raw);
        const char* parent = t.settings.parent;
        if (!disk.CanPublishDirectory()) { t.error = "New Project requires a writable FAT32 disk"; return -1; }
        if (t.make_home && !disk.DirExists(parent)) {
            if ((!disk.DirExists("/home/users") && disk.Mkdir("/home/users", 0) != 0) ||
                disk.Mkdir(parent, 0) != 0) {
                t.error = "Could not create your private project folder"; return -1;
            }
        }
        const int32_t present = exists(disk, parent, t.settings.name);
        if (present) {
            t.error = present > 0 ? "A file or folder with that name already exists" : "Cannot read the parent folder";
            return -1;
        }
        char temp[9] = "KCCT0000", staging[kPath], source[kPath], definition[kPath];
        bool found = false;
        for (uint32_t i = 0; i < 100; ++i) {
            temp[6] = '0' + i / 10;
            temp[7] = '0' + i % 10;
            if (!kcc_tree::EqualPath(temp, t.settings.name) && exists(disk, parent, temp) == 0) {
                found = true; break;
            }
        }
        if (!found || !join(staging, parent, temp) ||
            !join(source, staging, "main.c") || !join(definition, staging, "project.kcc")) {
            t.error = "Could not reserve a temporary project folder"; return -1;
        }
        const auto* stage = reinterpret_cast<const int8_t*>(staging);
        const auto* src = reinterpret_cast<const int8_t*>(source);
        const auto* kcc = reinterpret_cast<const int8_t*>(definition);
        if (disk.Mkdir(stage, 0) != 0) { t.error = "Could not create the project folder"; return -1; }
        const bool ok =
            disk.WriteFileMode(src, reinterpret_cast<const uint8_t*>(t.starter), length(t.starter), false)
                 == static_cast<int32_t>(length(t.starter))
            && disk.WriteFileMode(kcc, reinterpret_cast<const uint8_t*>(t.body), length(t.body), false)
                 == static_cast<int32_t>(length(t.body))
            && disk.Rename(stage, reinterpret_cast<const int8_t*>(t.directory)) == 0;
        if (ok) { t.error = nullptr; return 0; }

        // Only our staging names are ever cleaned. Never delete or overwrite
        // final contents, and never recurse if FAT32 won't remove the folder.
        disk.Remove(src);
        disk.Remove(kcc);
        t.error = disk.Remove(stage) == 0 ? "Could not write or publish the project"
                                          : "Could not publish; temporary KCCT folder may remain";
        return -1;
    }
}

const char* Create(const Settings& settings, char (&manifest_path)[kcc_project::kPathSize]) {
    if (!parent_ok(settings.parent)) return "Choose an existing folder under /home";
    if (!component_ok(settings.name, length(settings.name))) return "Invalid project folder name";
    if (!component_ok(settings.output, length(settings.output))) return "Use a simple executable name";
    const bool ring3 = kos::sys::IsIsolatedProgramName(settings.output);
    if (!ring3 && !kos::kernel::LegacyExecutionEnabled()) return "Protected projects need a .uelf output";
    if (!field_ok(settings.author)) return "Invalid character in author";

    char folder[kPath], body[384] = {};
    if (!join(folder, settings.parent, settings.name) || !join(manifest_path, folder, "project.kcc"))
        return "Project path is too long";
    if (!append(body, sizeof(body), "format=1\nname=") || !append(body, sizeof(body), settings.name) ||
        (settings.author[0] && (!append(body, sizeof(body), "\nauthor=") || !append(body, sizeof(body), settings.author))) ||
        (ring3 && !append(body, sizeof(body), "\ntarget=ring3")) ||
        !append(body, sizeof(body), "\nentry=main.c\noutput=") || !append(body, sizeof(body), settings.output) ||
        !append(body, sizeof(body), "\nrun.cwd=.\n")) return "Project settings are too long";
    kcc_project::Manifest parsed{};
    const auto parsed_result = kcc_project::Parse(manifest_path, body, length(body), parsed);
    if (parsed_result.error) return parsed_result.error;
    kcc_project::BuildPlan plan;
    if (const char* error = kcc_project::PlanBuild(parsed, true, plan)) return error;

    bool make_home = false;
    if (ring3) {
        const auto* users = kos::services::GetUserService();
        const auto* actor = users ? users->CurrentUser() : nullptr;
        if (!actor || !kos::lib::UserBuildPathAllowed(plan.output, actor->uid))
            return "Ring 3 projects must be under your /home/users/<UID> folder";
        char private_home[64];
        kos::sys::snprintf(private_home, sizeof(private_home), "/home/users/%u", actor->uid);
        make_home = kcc_tree::EqualPath(settings.parent, private_home);
    }
    Transaction t{settings, folder, body, ring3 ? kRing3Main : kMain, make_home, "No writable mounted filesystem"};
    return fs::WithMountedFilesystem(publish, &t) == 0 ? nullptr : t.error;
}
}
