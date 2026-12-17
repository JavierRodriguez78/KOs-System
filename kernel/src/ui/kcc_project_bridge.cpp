#include <ui/kcc_project_bridge.hpp>
#include <ui/kcc_scaffold.hpp>
#include <fs/filesystem.hpp>

namespace kos::ui::kcc_project_bridge {
namespace {
    template <unsigned N> bool terminated(const char (&value)[N]) {
        for (unsigned i = 0; i < N; ++i) if (!value[i]) return true;
        return false;
    }

    void copy(char* dst, const char* src, unsigned cap) {
        unsigned n = 0;
        while (n + 1 < cap && src[n]) { dst[n] = src[n]; ++n; }
        dst[n] = 0;
    }

    int32_t failure(char* error, const char* message) {
        if (error) copy(error, message, 128);
        return -1;
    }
}

int32_t Create(const kos_kcc_project_settings_t* settings, char* path, char* error) {
    if (!settings || !path || !error) return -1;
    const auto request = *settings;
    if (!terminated(request.name) || !terminated(request.author) || !terminated(request.parent)
        || !terminated(request.output)) return failure(error, "Project settings are too long");
    char manifest[kcc_project::kPathSize] = {};
    if (const char* msg = kcc_scaffold::Create(request, manifest)) return failure(error, msg);
    copy(path, manifest, 128);
    error[0] = 0;
    return 0;
}

int32_t ReadPlan(const char* path, kos_kcc_project_plan_t* out, char* error) {
    if (!path || !out || !error) return -1;
    unsigned n = 0;
    while (n < kcc_project::kPathSize && path[n]) ++n;
    if (n == kcc_project::kPathSize || path[0] != '/' || !kcc_project::IsManifestPath(path))
        return failure(error, "Use an absolute .kcc path (max 127 bytes)");
    char manifest[kcc_project::kPathSize];
    copy(manifest, path, sizeof(manifest));

    char data[kcc_project::kManifestMax];
    kos::common::uint32_t size = 0;
    auto* disk = fs::g_fs_ptr;
    const int32_t bytes = disk ? disk->ReadAt(reinterpret_cast<const kos::common::int8_t*>(manifest),
        0, reinterpret_cast<kos::common::uint8_t*>(data), sizeof(data), &size) : -1;
    if (bytes < 0 || static_cast<unsigned>(bytes) != size)
        return failure(error, "Cannot read complete project manifest");

    kcc_project::Manifest parsed{};
    const auto result = kcc_project::Parse(manifest, data, size, parsed);
    if (result.error) return failure(error, result.error);
    kcc_project::BuildPlan plan;
    if (const char* msg = kcc_project::PlanBuild(parsed, true, plan)) return failure(error, msg);
    *out = {};
    copy(out->name, parsed.name, sizeof(out->name));
    copy(out->entry, parsed.entry, sizeof(out->entry));
    copy(out->output, parsed.output, sizeof(out->output));
    copy(out->build_cwd, parsed.root, sizeof(out->build_cwd));
    copy(out->run_cwd, parsed.cwd, sizeof(out->run_cwd));
    copy(out->compile, plan.compile, sizeof(out->compile));
    copy(out->run, plan.run, sizeof(out->run));
    error[0] = 0;
    return 0;
}
}
