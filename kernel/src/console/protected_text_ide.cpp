#include <console/protected_text_ide.hpp>
#include <console/tty.hpp>
#include <kernel/boot_options.hpp>
#include <lib/command_line.hpp>
#include <lib/stdio.hpp>
#include <lib/sysapi.hpp>
#include <lib/string.hpp>
#include <lib/user_file_io.hpp>
#include <services/user_service.hpp>
#include <ui/kcc_project_bridge.hpp>
#include <fs/filesystem.hpp>
#include <process/cpu0.hpp>

using namespace kos::common;
extern "C" int kos_protected_ide_main(int32_t argc, const int8_t* const* argv);
extern "C" void sys_flush_keys();

namespace {
using kos::lib::String;
using kos::console::TTY;
constexpr uint32_t kPath = 128;
char home[kPath]{};
uint32_t session_uid = 0xFFFFFFFFu;

uint32_t actor() {
    const auto* users = kos::services::GetUserService();
    const auto* user = users ? users->CurrentUser() : nullptr;
    return user ? user->uid : 0xFFFFFFFFu;
}

bool resolve(const char* path, bool write, char (&canonical)[kPath]) {
    const auto* cwd = kos::sys::table()->cwd;
    return session_uid != 0xFFFFFFFFu && session_uid == actor() &&
           kos::lib::ResolveUserFilePath(path, cwd, session_uid, write, canonical, sizeof(canonical));
}

int32_t fail(char* error, const char* text) {
    uint32_t i = 0;
    while (text[i] && i + 1 < kPath) { error[i] = text[i]; ++i; }
    error[i] = 0;
    return -1;
}

bool copy_path(char (&dst)[kPath], const char* src) {
    uint32_t i = 0;
    for (; i < kPath && src[i]; ++i) dst[i] = src[i];
    if (i == kPath) return false;
    dst[i] = 0;
    return true;
}

struct FileOp {
    const char* path;
    uint8_t* bytes;
    const uint8_t* source;
    uint32_t offset, length;
    uint32_t* size;
};
int32_t read_file(kos::fs::Filesystem& disk, void* opaque) {
    auto& io = *static_cast<FileOp*>(opaque);
    if (!disk.SupportsUserFileIo()) return KOS_SC_E_UNSUPPORTED;
    return disk.ReadAt(io.path, io.offset, io.bytes, io.length, io.size);
}
int32_t write_file(kos::fs::Filesystem& disk, void* opaque) {
    auto& io = *static_cast<FileOp*>(opaque);
    if (!disk.SupportsUserFileIo()) return KOS_SC_E_UNSUPPORTED;
    return disk.WriteFileMode(io.path, io.source, io.length, false);
}
}

// These are private C adapters to the built-in frontend, not user syscalls.
extern "C" const char* text_ide_home() { return home; }

extern "C" int32_t text_ide_resolve(const char* path, int32_t write, char* out) {
    char canonical[kPath];
    if (!resolve(path, write != 0, canonical)) return -1;
    for (uint32_t i = 0; ; ++i) { out[i] = canonical[i]; if (!out[i]) break; }
    return 0;
}
extern "C" int32_t text_ide_read_at(const int8_t* path, uint32_t offset, uint8_t* bytes,
                                    uint32_t count, uint32_t* size) {
    char canonical[kPath];
    if (!resolve(path, false, canonical)) return KOS_SC_E_ACCESS;
    FileOp op{canonical, bytes, nullptr, offset, count, size};
    return kos::fs::WithMountedFilesystem(read_file, &op);
}
extern "C" int32_t text_ide_write(const int8_t* path, const uint8_t* bytes, uint32_t count, int32_t append) {
    char canonical[kPath];
    if (append || !resolve(path, true, canonical)) return KOS_SC_E_ACCESS;
    FileOp op{canonical, nullptr, bytes, 0, count, nullptr};
    return kos::fs::WithMountedFilesystem(write_file, &op);
}
extern "C" int32_t text_ide_create(const kos_kcc_project_settings_t* input, char* manifest, char* error) {
    char canonical[kPath];
    if (!resolve(input->parent, true, canonical))
        return fail(error, "Use your own /home/users/<UID> directory");
    auto settings = *input;
    if (!copy_path(settings.parent, canonical) || !kos::sys::IsIsolatedProgramName(settings.output))
        return fail(error, "Use a .uelf output in your own directory");
    return kos::ui::kcc_project_bridge::Create(&settings, manifest, error);
}
extern "C" int32_t text_ide_plan(const char* name, kos_kcc_project_plan_t* plan, char* error) {
    char canonical[kPath];
    if (!resolve(name, false, canonical)) return fail(error, "Project access denied");
    if (kos::ui::kcc_project_bridge::ReadPlan(canonical, plan, error) != 0) return -1;
    if (!resolve(plan->entry, false, canonical) || !resolve(plan->build_cwd, false, canonical) ||
        !resolve(plan->run_cwd, false, canonical) || !resolve(plan->output, true, canonical) ||
        !kos::lib::UserBuildPathAllowed(canonical, session_uid))
        return fail(error, "Protected project paths or .uelf output not permitted");
    return 0;
}

extern "C" int32_t text_ide_run(const int8_t* line, int8_t* out, uint32_t size, int32_t* code) {
    int8_t words[kos::lib::command_line::Capacity];
    const int8_t* argv[kos::lib::command_line::MaxArgs];
    const auto argc = kos::lib::command_line::Parse(line, words, argv, nullptr,
        kos::lib::command_line::Syntax::LegacyRun);
    if (code) *code = 1;
    if (session_uid != actor() || argc < 2 ||
        (String::strcmp(argv[0], "kcc-user") != 0 && String::strcmp(argv[0], "run-kcc-user") != 0))
        return -2;
    return kos::sys::RunIsolatedCommand(argc, argv, out, size, code);
}
extern "C" void text_ide_sleep(uint32_t ms) { kos::process::SchedulerAPI::SleepThread(ms); }

bool kos::console::RunProtectedTextIde(int32_t argc, const int8_t* const* argv) {
    if (argc < 1 || String::strcmp(argv[0], "ide") != 0 || kos::kernel::LegacyExecutionEnabled())
        return false;
    kos::process::Cpu0Scope cpu0;
    if (session_uid != 0xFFFFFFFFu || actor() == 0xFFFFFFFFu) {
        TTY::Write("IDE: an authenticated text session is required\n");
        return true;
    }
    const auto* cwd = kos::sys::table()->cwd;
    char previous[kPath];
    if (!cwd || !copy_path(previous, cwd)) {
        TTY::Write("IDE: working directory does not fit\n");
        return true;
    }
    session_uid = actor();
    kos::sys::snprintf(home, sizeof(home), "/home/users/%u", session_uid);
    sys_flush_keys();
    (void)kos_protected_ide_main(argc, argv);
    kos::sys::SetCwd(previous);
    sys_flush_keys();
    session_uid = 0xFFFFFFFFu;
    return true;
}

extern "C" void text_ide_screen(const uint16_t* cells, uint32_t cols, uint32_t rows) {
    if (cols != 80 || rows != 25 || !cells) return;
    auto* vga = reinterpret_cast<volatile uint16_t*>(0xB8000);
    for (uint32_t i = 0; i < 80 * 25; ++i) vga[i] = cells[i];
}
