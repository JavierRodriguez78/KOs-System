#ifndef KOS_UI_KCC_PROJECT_HPP
#define KOS_UI_KCC_PROJECT_HPP

#include <common/types.hpp>

namespace kos::ui::kcc_project {

using kos::common::uint32_t;

constexpr uint32_t kPathSize = 128; // Matches the current KOs working-directory buffer.
constexpr uint32_t kManifestMax = 4096;
constexpr uint32_t kMaxDirs = 8, kMaxAssets = 8, kMaxArgs = 8;
constexpr uint32_t kArgSize = 64;

struct Manifest {
    char path[kPathSize], root[kPathSize];
    char name[64], author[64];
    char entry[kPathSize], output[kPathSize], cwd[kPathSize];
    char dirs[kMaxDirs][kPathSize], assets[kMaxAssets][kPathSize];
    char args[kMaxArgs][kArgSize];
    uint32_t dir_count, asset_count, arg_count;
    bool ring3;
};

struct BuildPlan {
    char compile[256]; // RunCommand's token buffer (including terminators).
    char run[128];    // Must also fit in the command line exposed to ELF apps.
    char cwd[kPathSize];
    char output[kPathSize];
};

// Build from the validated manifest, never the active editor document.
// Returns an explanation if the requested command would be truncated.
// Serialize a token for the existing double-quote-only command lexer.
bool AppendCommandArg(char* dst, uint32_t capacity, const char* text);
// Ring 3 projects under /home/examples are shared and read-only: given
// `home` (the user's /home/users/<UID>), their .uelf is built there, under
// the output's file name, and run from there.
const char* PlanBuild(const Manifest& project, bool run_after, BuildPlan& out,
                      const char* home = nullptr);

struct Result {
    const char* error;  // nullptr on success
    uint32_t line;      // 0 for errors not associated with a line
};

bool IsManifestPath(const char* path);
// On error, out is unspecified. Parse into a candidate and publish only on success.
Result Parse(const char* path, const char* data, uint32_t size, Manifest& out);

}  // namespace kos::ui::kcc_project

#endif
