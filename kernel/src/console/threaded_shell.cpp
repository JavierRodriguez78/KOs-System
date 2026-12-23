#include <console/user_home.hpp>
#include <kernel/power.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/cpu_quota_control.hpp>
#include <process/cpu_adaptive_service.hpp>
#include <process/cpu_model_runner.hpp>
#include <process/cpu_model_check.hpp>
#include <process/cpu_model_file_check.hpp>
#include <lib/serial.hpp>
#include <kernel/boot_options.hpp>
#include <lib/sysapi.hpp>
#include <console/threaded_shell.hpp>
#ifndef KOS_BUILD_APPS
#include <console/runuser.hpp>
#endif
#include <drivers/gpu/virtio_gpu.hpp>
#include <graphics/terminal.hpp>
#include <process/thread_manager.hpp>
#include <console/shell.hpp>
#include <process/thread_manager.hpp>
#include <process/scheduler.hpp>
#include <process/pipe.hpp>
#include <process/message_queue.hpp>
#include <process/sync.hpp>
#include <console/logger.hpp>
#include <console/tty.hpp>
#include <console/logo.hpp>
#include <ui/logo_window.hpp>
#include <graphics/framebuffer.hpp>
#include <lib/string.hpp>
#include <lib/command_line.hpp>
#ifdef KOS_VFAT_READ_TEST
#include "vfat_shell_probe.hpp"
#endif
#include <lib/elfloader.hpp>
#include <lib/stdio.hpp>
#include <fs/filesystem.hpp>
#include <memory/heap.hpp>
#include <services/user_service.hpp>
#include <ui/input.hpp>
#include <ui/gpu_scene.hpp>
#include <ui/gpu_compute.hpp>
#include <ui/gpu_triangle.hpp>

extern "C" void sys_flush_keys();

using namespace kos::console;
using namespace kos::process;
using namespace kos::lib;
using namespace kos::memory;

// Filesystem access for loading external apps
// Use fully qualified name for global filesystem pointer

// Global threaded shell instance
ThreadedShell* kos::console::g_threaded_shell = nullptr;

// Command execution context for threads
struct ThreadedCommandContext {
    char command[256];
    char args[512];
    uint32_t shell_thread_id;
    uint32_t result_pipe_id;
};

// Individual command thread implementations
extern "C" void cmd_help_thread();
extern "C" void cmd_ps_thread();
extern "C" void cmd_threads_thread();
extern "C" void cmd_pipes_thread();
extern "C" void cmd_tasks_thread();
extern "C" void cmd_mkpipe_thread();
extern "C" void cmd_rmpipe_thread();
extern "C" void cmd_kill_thread();
extern "C" void cmd_suspend_thread();
extern "C" void cmd_resume_thread();
extern "C" void cmd_sleep_thread();
extern "C" void cmd_yield_thread();
extern "C" void cmd_logo_thread();
extern "C" void cmd_logo32_thread();

// `cpumodel file PATH` (#274): loads a model file of format 2 from the disk
// in parts, into memory taken for it and given back after, and scores the
// last telemetry sample with it. Only shows: the adaptive service keeps its
// built-in 6-8-5 model.
namespace {

struct DiskModel {
    const int8_t* path;
    bool failed;
};

int32_t read_disk_model(void* ctx, uint32_t offset, uint8_t* out, uint32_t len) {
    DiskModel* d = static_cast<DiskModel*>(ctx);
    uint32_t size = 0;
    const int32_t n = kos::fs::g_fs_ptr ? kos::fs::g_fs_ptr->ReadAt(d->path, offset, out, len, &size) : -1;
    if (n < 0) d->failed = true;
    return n;
}

void ModelFileCommand(const char* arg) {
    namespace cm = kos::process::cpumodel;
    char line[300];
    char path[128];
    uint32_t n = 0;
    while (*arg == ' ') ++arg;
    while (arg[n] && arg[n] != ' ' && n + 1 < sizeof path) { path[n] = arg[n]; ++n; }
    path[n] = 0;
    auto say = [&]() { TTY::Write(line); kos::lib::serial_write(line); };
    if (path[0] != '/') {
        kos::sys::snprintf(line, sizeof line, "cpumodel: file needs an absolute path, as /models/net.mdl\n");
        say();
        return;
    }
    DiskModel disk{ (const int8_t*)path, false };
    cm::Source src;
    src.ctx = &disk;
    src.read = read_disk_model;
    uint32_t size = 0;
    uint8_t probe;
    if (!kos::fs::g_fs_ptr || kos::fs::g_fs_ptr->ReadAt(disk.path, 0, &probe, 1, &size) < 0) {
        kos::sys::snprintf(line, sizeof line, "cpumodel: file %s status=read-error\n", path);
        say();
        return;
    }
    src.size = size;
    cm::FileHeader h;
    cm::Status st = cm::ReadHeader(src, h);
    float* storage = nullptr;
    uint32_t floats = 0;
    static cm::Net net;
    if (st == cm::Status::Ok) {
        floats = h.StorageFloats() + h.ScratchFloats();
        storage = (float*)kos::memory::Heap::Alloc(floats * 4, 16);
        st = storage ? cm::LoadNet(src, storage, h.StorageFloats(), net) : cm::Status::NoMemory;
    }
    if (st != cm::Status::Ok) {
        kos::sys::snprintf(line, sizeof line, "cpumodel: file %s status=%s bytes=%u\n", path,
                           kos::process::adaptive::Name(st), size);
    } else {
        char shape[64];
        uint32_t at = 0;
        for (uint32_t l = 0; l <= h.layers && at + 8 < sizeof shape; ++l)
            at += (uint32_t)kos::sys::snprintf(shape + at, sizeof shape - at, l ? "-%u" : "%u", h.widths[l]);
        // The last sample when usable, else the normalization's centre
        kos::process::telemetry::Sample s;
        float f[cm::kInputs];
        const bool sampled = kos::process::telemetry::Copy(&s, 1) && cm::Features(s, f) == cm::Status::Ok;
        if (!sampled)
            for (uint32_t i = 0; i < cm::kInputs; ++i) f[i] = net.Mean()[i];
        const cm::Decision d = cm::InferNet(net, f, storage + h.StorageFloats(), h.ScratchFloats());
        kos::sys::snprintf(line, sizeof line,
            "cpumodel: file %s status=ok shape=%s params=%u bytes=%u model=%u trained=%u input=%s "
            "result=%s change_pp=%d\n", path, shape, h.params, size, h.model_version, (uint32_t)h.trained,
            sampled ? "sample" : "mean", kos::process::adaptive::Name(d.status), (int)d.delta_pp);
    }
    if (storage) kos::memory::Heap::Free(storage);
    net = cm::Net{};
    say();
}

}  // namespace

ThreadedShell::ThreadedShell() 
    : input_buffer_pos(0), shell_thread_id(0), command_count(0),
      shell_mutex(nullptr), input_ready(false), prompt_redraw_requested(false),
      terminal(-1), stop_requested(false), running_command(false) {
    cwd[0] = '/'; cwd[1] = 0;
    
    // Clear input buffer
    for (int i = 0; i < SHELL_BUFFER_SIZE; i++) {
        input_buffer[i] = '\0';
    }

    shell_mutex = new kos::process::Mutex();
    Logger::Log("Threaded shell created");
}

ThreadedShell::~ThreadedShell() {
    if (shell_mutex) delete shell_mutex;
}

bool ThreadedShell::Initialize() {
    kos::process::LockGuard lock(*shell_mutex);
    
    if (!g_thread_manager || !g_scheduler) {
        Logger::Log("Cannot initialize threaded shell - threading not available");
        return false;
    }
    
    static bool s_registry_initialized = false;
    if (!s_registry_initialized) {
        kos::console::CommandRegistry::Init();
        s_registry_initialized = true;
    }

    // Create shell input pipe (shared by every shell)
    static uint32_t s_pipe_id = 0;
    if (!s_pipe_id) s_pipe_id = PipeAPI::CreatePipe("shell-input", 1024, 32);
    if (!s_pipe_id) {
        Logger::Log("Failed to create shell input pipe");
        return false;
    }
    
    Logger::Log("Threaded shell initialized");
    return true;
}

void ThreadedShell::Start() {
    if (!g_thread_manager || stop_requested) return;
    
    // Get current thread as shell thread
    if (g_scheduler) {
        Thread* current = g_scheduler->GetCurrentTask();
        shell_thread_id = current ? current->task_id : 0;
    }
#ifndef KOS_BUILD_APPS
    // Everything this thread prints goes to its own terminal window.
    if (terminal >= 0) {
        if (!kos::gfx::Terminal::WindowOf(terminal)) return;
        kos::gfx::Terminal::BindThread(shell_thread_id, terminal);
        // A newly allocated tab must not inherit buffered keys from a closed one.
        sys_flush_keys();
    }
#endif

    // Working directory starts at the filesystem root
    cwd[0] = '/'; cwd[1] = 0;
    if (this == g_threaded_shell) kos::sys::SetCwd((const int8_t*)"/");

    ShowWelcome();
#ifdef KOS_VFAT_READ_TEST
    RunVfatShellProbe("vfat-shell-graphics", [&](const char* line) {
        input_buffer_pos = 0;
        while (line[input_buffer_pos] && input_buffer_pos + 1 < sizeof(input_buffer)) {
            input_buffer[input_buffer_pos] = line[input_buffer_pos];
            ++input_buffer_pos;
        }
        input_buffer[input_buffer_pos] = 0;
        ExecuteCommand();
    });
#endif
    MainLoop();
}

void ThreadedShell::ShowWelcome() {
    TTY::Write("\n");
    kos::console::PrintLogoCompact();
    TTY::Write("\n=== KOS Threaded Shell v2.0 ===\n");
    TTY::Write("All commands execute as separate threads\n");
#ifndef KOS_BUILD_APPS
    TTY::Write(kos::kernel::LegacyExecutionEnabled()
        ? "LEGACY: only run trusted software (Ring 0)\n"
        : "PROTECTED: external programs run in Ring 3\n");
#endif
    TTY::Write("Type 'help' for available commands\n\n");
}

void ThreadedShell::MainLoop() {
    while (!stop_requested) {
        ShowPrompt();
        
        // Wait for a complete command line to be entered
        WaitForInput();
        if (stop_requested) break;
        
        if (input_buffer_pos > 0) {
            ExecuteCommand();
        }
        
        // Give other threads a chance to run
        SchedulerAPI::YieldThread();
    }
}

void ThreadedShell::ShowPrompt() {
    // Prefix compatible with text shell: user@kos:
    const auto* usvc = kos::services::GetUserService();
    const int8_t* uname = usvc ? usvc->CurrentUserName() : (const int8_t*)"user";
    bool isRoot = usvc ? usvc->IsSuperuser() : false;

    TTY::SetColor(10, 0);
    TTY::Write(uname);
    TTY::SetAttr(0x07);
    TTY::Write("@kos:");

    // Current directory with basename colorized (closest VGA color to #27F5E7 = light cyan 11)
    char display[kos::services::user_home::PathCapacity];
    const int8_t* cwd = kos::console::user_home::PromptPath(this->cwd, usvc, display);
    const int8_t* last_slash = nullptr;
    for (const int8_t* p = cwd; *p; ++p) if (*p == '/') last_slash = p;
    if (!last_slash) {
        TTY::SetColor(14, 0);
        TTY::Write(cwd);
        TTY::SetAttr(0x07);
    } else {
        int32_t prefix_len = (int32_t)(last_slash - cwd + 1);
        for (int32_t i = 0; i < prefix_len; ++i) TTY::PutChar(cwd[i]);
        const int8_t* base = last_slash + 1;
        if (*base) {
            TTY::SetColor(14, 0);
            TTY::Write(base);
            TTY::SetAttr(0x07);
        }
    }

    TTY::SetColor(11, 0);
    TTY::Write(isRoot ? "# " : "$ ");
    TTY::SetAttr(0x07);
}

void ThreadedShell::WaitForInput() {
    // Reset input state for new command
    input_buffer_pos = 0;
    input_ready = false;
    lineOverflow = false;
    launch_cwd[0] = 0;
    queued_command = false;
    
    // Clear input buffer
    for (int i = 0; i < SHELL_BUFFER_SIZE; i++) {
        input_buffer[i] = '\0';
    }
    
    // Wait for input to be ready (set by OnKeyPressed when Enter is pressed)
    while (!input_ready) {
        const uint32_t head = __atomic_load_n(&queued_head, __ATOMIC_RELAXED);
        if (head != __atomic_load_n(&queued_tail, __ATOMIC_ACQUIRE)) {
            const auto& job = queued[head % kQueueLines];
            queued_command = true;
            const char* q = job.text;
            for (uint32_t i = 0; i < sizeof(launch_cwd); ++i) {
                launch_cwd[i] = job.cwd[i];
                if (!launch_cwd[i]) break;
            }
            uint32_t n = 0;
            while (q[n] && n < SHELL_BUFFER_SIZE - 1) { input_buffer[n] = q[n]; ++n; }
            input_buffer[n] = 0;
            input_buffer_pos = n;
            __atomic_store_n(&queued_head, head + 1, __ATOMIC_RELEASE);
            TTY::Write(input_buffer);
            TTY::Write("\n");
            input_ready = true;
            break;
        }
        if (prompt_redraw_requested) {
            prompt_redraw_requested = false;
            ShowPrompt();
            TTY::Write(input_buffer);
        }
        SchedulerAPI::SleepThread(10); // Sleep until the next key arrives
    }
}

bool ThreadedShell::QueueCommand(const char* line) {
    return Enqueue(line, "");
}

bool ThreadedShell::QueueProgram(const char* line, const char* working_dir) {
    if (!line || (line[0] != '/' && !(line[0] == '"' && line[1] == '/')) ||
        !working_dir || working_dir[0] != '/') return false;
    return Enqueue(line, working_dir);
}

bool ThreadedShell::QueueIsolatedKcc(const char* line, const char* working_dir) {
    constexpr char prefix[] = "run-kcc-user ";
    if (!line || !working_dir || working_dir[0] != '/') return false;
    for (uint32_t i = 0; i < sizeof(prefix) - 1; ++i)
        if (line[i] != prefix[i]) return false;
    const auto* path = line + sizeof(prefix) - 1;
    if (path[0] != '/' && !(path[0] == '"' && path[1] == '/')) return false;
    return Enqueue(line, working_dir);
}

bool ThreadedShell::Enqueue(const char* line, const char* working_dir) {
    if (!line) return false;
    // The window manager and IDE submit on the UI thread; the shell consumes.
    const uint32_t tail = __atomic_load_n(&queued_tail, __ATOMIC_RELAXED);
    if (tail - __atomic_load_n(&queued_head, __ATOMIC_ACQUIRE) >= kQueueLines) return false;
    auto& dst = queued[tail % kQueueLines];
    auto copy = [](char* out, uint32_t capacity, const char* in) {
        uint32_t i = 0;
        for (; in[i] && i + 1 < capacity; ++i) out[i] = in[i];
        out[i] = 0;
        return !in[i];
    };
    if (!copy(dst.text, sizeof(dst.text), line) || !copy(dst.cwd, sizeof(dst.cwd), working_dir))
        return false;
    __atomic_store_n(&queued_tail, tail + 1, __ATOMIC_RELEASE);
    return true;
}

void ThreadedShell::ExecuteCommand() {
    if (input_buffer_pos == 0) return;
    if (lineOverflow) {
        TTY::Write(command_line::Message(command_line::TooLong));
        input_buffer_pos = 0;
        return;
    }
    // Every program runs in its own memory: commands in other terminals run
    // at the same time. The shell thread's own API page holds its directory.
    running_command = true;
    kos::sys::SetCwd((const int8_t*)cwd);
    if (launch_cwd[0]) {
        if (kos::sys::table()->chdir((const int8_t*)launch_cwd) != 0)
            TTY::Write("Cannot enter the project working directory\n");
        else if (kos::sys::RunCommand((const int8_t*)input_buffer, nullptr, 0, nullptr) != 0)
            TTY::Write("Cannot load the project ELF\n");
    } else {
        RunCommandLine();
    }
    // cd changes the directory in this thread's API page: keep it as the shell's
    const int8_t* now = kos::sys::table()->cwd;
    if (now && now[0]) {
        uint32_t i = 0;
        for (; now[i] && i + 1 < sizeof(cwd); ++i) cwd[i] = (char)now[i];
        cwd[i] = 0;
    }
    running_command = false;
    input_buffer_pos = 0;
}

void ThreadedShell::RunCommandLine() {
    if (input_buffer_pos == 0) return;
    
    // Null-terminate command
    input_buffer[input_buffer_pos] = '\0';
    
    int8_t words[command_line::Capacity];
    const int8_t* argv[command_line::MaxArgs];
    const char* args = "";
    const int32_t argc = command_line::Parse(input_buffer, words, argv, &args);
    if (argc < 0) { TTY::Write(command_line::Message(argc)); return; }
    if (!argc || !argv[0][0]) return;
    const char* command = argv[0];

#ifndef KOS_BUILD_APPS
    if (String::strcmp(command, "runuser", 7) == 0 && command[7] == 0) {
        RunUserHello((uint32_t)argc, argv, terminal);
        return;
    }
#endif
    if (kos::lib::String::strcmp(command, "cd") == 0) {
        if (argc > 2) TTY::Write("Usage: cd [directory]\n");
        else if (kos::console::user_home::ChangeDirectory(argc == 2 ? argv[1] : "/") != 0)
            TTY::Write("cd: directory not available\n");
        return;
    }
#ifndef KOS_BUILD_APPS
    if (kos::kernel::power::HandleConsole(argc, argv, !queued_command)) return;
#endif
    // Embedded apps and ELFs receive the same complete argv.
    if (auto* entry = kos::console::CommandRegistry::Find(argv[0])) {
        kos::sys::SetArgs(argc, argv, input_buffer);
        entry();
        input_buffer_pos = 0;
        return;
    }
    
    // Protected help uses the same isolated applet as the text shell.
    if (String::strcmp((const int8_t*)command, (const int8_t*)"help", 4) == 0 && command[4] == '\0') {
#ifndef KOS_BUILD_APPS
        if (kos::sys::RunIsolatedCommand(argc, argv, nullptr, 0, nullptr, !queued_command) !=
            kos::sys::kNotIsolatedCommand) return;
#endif
        TTY::Write("=== KOS Threaded Shell Commands ===\n");
        TTY::Write("System Commands:\n");
        TTY::Write("  help           - Show this help (threaded)\n");
        TTY::Write("  PgUp / PgDn    - Review earlier output at the shell prompt\n");
        TTY::Write("  clear / cls    - Clear this terminal and its scrollback\n");
        TTY::Write("  ps             - Show scheduler statistics (threaded)\n");
        TTY::Write("  threads        - Show all threads (threaded)\n");
        TTY::Write("  yield          - Yield CPU to other threads\n");
        CommandRegistry::PrintHardwareDiagnosticsHelp();
        TTY::Write("  gpuinfo        - virtio-gpu device and control queue\n");
        TTY::Write("  gputri         - Window with a triangle drawn by the virtual GPU\n");
        TTY::Write("  gpuscene       - Depth and textures: virtual GPU and CPU side by side\n");
        TTY::Write("  gpucompute     - Matrix products: virtual GPU against CPU, timed\n");
        TTY::Write("  gpucompute memory - Models kept in the GPU's memory only, checked\n");
        TTY::Write("  gpucompute posted - The same models without waiting for the GPU\n");
        TTY::Write("  gpucompute model - Model files on the GPU against the CPU (#277)\n");
        TTY::Write("  mousespace [w h]- Calibrate mouse to desktop resolution\n");
        TTY::Write("  mousespace auto - Auto calibrate mouse desktop space\n");
        TTY::Write("\nThread Management:\n");
        TTY::Write("  kill <id>      - Kill thread by ID (hex)\n");
        TTY::Write("  suspend <id>   - Suspend thread by ID (hex)\n");
        TTY::Write("  resume <id>    - Resume thread by ID (hex)\n");
        TTY::Write("  sleep <ms>     - Sleep current thread (decimal ms)\n");
        TTY::Write("\nPipe Commands:\n");
        TTY::Write("  pipes          - Show all active pipes (threaded)\n");
        TTY::Write("  mkpipe <name>  - Create a new pipe (threaded)\n");
        TTY::Write("  rmpipe <name>  - Remove a pipe (threaded)\n");
        TTY::Write("\nMessage Queue Commands:\n");
        TTY::Write("  mqueues        - Show all active message queues\n");
        TTY::Write("  mkmq <n> [m] [s]- Create message queue\n");
        TTY::Write("  rmmq <name>    - Remove message queue\n");
        TTY::Write("  mqsend <q> <r> <msg> - Send IPC message\n");
        TTY::Write("  mqrecv <q> [n] - Receive IPC message\n");
        
        TTY::Write("\nCPU telemetry:\n");
        TTY::Write("  cpustat [N|stream S] - Last N one-second samples: CPU, input latency, RAM, background work\n");
        TTY::Write("  cpuload T S [B] [fg] - Load: T threads for S seconds, in bursts of B (background unless fg)\n");
        TTY::Write("  cpuquota [on|off|-10|-5|0|+5|+10 [S]|sweep S] - Background CPU quota\n");
        TTY::Write("  cpumodel [test] - The adaptive CPU model; test: its self-check\n");
        TTY::Write("  cpuadapt [on|off|observe|active rule|active model|log [N]|model none|test|bad|file PATH|run auto|cpu|gpu|fault gpu] - The adaptive CPU service\n");
        TTY::Write("\nDemo Commands:\n");
        TTY::Write("  tasks          - Start scheduler demo tasks (threaded)\n");
        TTY::Write("  hello / neofetch - The KOs logo and the system details\n");
        TTY::Write("  logo           - Show the KOs logo in the terminal\n");
        TTY::Write("  logo32         - Show the KOs logo in a window\n");
        TTY::Write("\nExternal Apps:\n");
#ifndef KOS_BUILD_APPS
        TTY::Write("  runuser [args] - Run the bundled Ring 3 demo\n");
#endif
        TTY::Write("  <cmd> [args]   - Executes /bin/<cmd>.elf if present on disk (e.g., ls, echo)\n");
        TTY::Write("  ./prog [args]  - Executes a program by path (prog or prog.elf), e.g. one built with kcc\n\n");
        // Clear input buffer and return
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: logo commands execute immediately (direct execution without threading)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"logo", 4) == 0 && command[4] == '\0') {
        TTY::Write("\n");
        kos::console::PrintLogoBlockArt();
        TTY::Write("\n");
        input_buffer_pos = 0;
        return;
    }

    if (String::strcmp((const int8_t*)command, (const int8_t*)"logo32", 6) == 0 && command[6] == '\0') {
        // On the desktop, a window: the compositor would paint over pixels
        // put straight on the framebuffer
        if (!kos::ui::logowin::Open()) kos::console::PrintLogoFramebuffer32();
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: 'ps' (scheduler stats) prints inline for reliability
    if (String::strcmp((const int8_t*)command, (const int8_t*)"ps", 2) == 0 && command[2] == '\0') {
        if (g_scheduler) {
            g_scheduler->PrintTaskList();
        } else {
            TTY::Write("Scheduler not initialized\n");
        }
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: CPU and desktop telemetry (#80). `cpustat [N]` prints the
    // last N samples (5 by default, at most 64); the lines also go to the
    // serial log, prefixed `cpustat:`, for tools/cpu_telemetry_test.py.
    if (String::strcmp((const int8_t*)command, (const int8_t*)"cpustat", 7) == 0 && command[7] == '\0') {
        // `cpustat stream N`: each new sample to the serial log for N seconds
        if (args && String::strcmp((const int8_t*)args, (const int8_t*)"stream", 6) == 0 && (args[6] == ' ' || !args[6])) {
            uint32_t seconds = 0;
            const char* p = args + 6;
            while (*p == ' ') ++p;
            for (; *p >= '0' && *p <= '9' && seconds < 100000; ++p) seconds = seconds * 10 + (uint32_t)(*p - '0');
            kos::process::telemetry::Stream(seconds);
            char line[64];
            kos::sys::snprintf(line, sizeof line, "cpustat-stream: %u s\n", seconds);
            TTY::Write(line);
            kos::lib::serial_write(line);
            input_buffer_pos = 0;
            return;
        }
        uint32_t n = 5;
        if (args && *args >= '0' && *args <= '9') {
            n = 0;
            for (const char* p = args; *p >= '0' && *p <= '9' && n < 1000; ++p) n = n * 10 + (uint32_t)(*p - '0');
        }
        if (n == 0) n = 1;
        if (n > kos::process::telemetry::kHistory) n = kos::process::telemetry::kHistory;
        static kos::process::telemetry::Sample samples[kos::process::telemetry::kHistory];
        const uint32_t got = kos::process::telemetry::Copy(samples, n);
        if (!got) TTY::Write("cpustat: no samples yet (one a second after boot)\n");
        for (uint32_t i = 0; i < got; ++i) {
            char line[384];
            kos::process::telemetry::Format(samples[i], line, sizeof line);
            TTY::Write(line); TTY::Write("\n");
            kos::lib::serial_write("cpustat: "); kos::lib::serial_write(line); kos::lib::serial_write("\n");
        }
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: the adaptive CPU model (#79). `cpumodel test` runs the
    // self-checks shared with the host tests (reference vectors, invalid
    // weights, ties, and model files of variable size, #274); `cpumodel`
    // shows what it would get from the last sample; `cpumodel file PATH`
    // loads a model file from disk in parts and scores the last sample with
    // it. It only reads: it never changes the scheduler.
    if (String::strcmp((const int8_t*)command, (const int8_t*)"cpumodel", 8) == 0 && command[8] == '\0') {
        namespace cm = kos::process::cpumodel;
        char line[256];
        if (args && String::strcmp((const int8_t*)args, (const int8_t*)"file ", 5) == 0) {
            ModelFileCommand((const char*)args + 5);
            input_buffer_pos = 0;
            return;
        }
        if (args && String::strcmp((const int8_t*)args, (const int8_t*)"test", 4) == 0 && args[4] == '\0') {
            // The model files first: the line the QEMU test waits for comes last
            static cm::FileCheckReport fr;
            float* storage = (float*)kos::memory::Heap::Alloc(cm::kFileCheckFloats * 4, 16);
            if (storage) {
                cm::FileSelfCheck(fr, storage, cm::kFileCheckFloats);
                kos::memory::Heap::Free(storage);
                kos::sys::snprintf(line, sizeof line,
                    "cpumodel: files checks=%u failed=%u first_line=%u vectors=%u actions=%u max_err_e9=%u "
                    "large_params=%u reads=%u %s\n", fr.checks, fr.failed, fr.first_failed_line, fr.vectors,
                    fr.actions_matched, fr.max_error_e9, fr.large_params, fr.large_reads, fr.failed ? "FAIL" : "PASS");
            } else {
                kos::sys::snprintf(line, sizeof line, "cpumodel: files no memory for the check FAIL\n");
            }
            TTY::Write(line);
            kos::lib::serial_write(line);
            static cm::CheckReport r;   // in the shell thread: the FPU is saved with it
            cm::SelfCheck(r);
            kos::sys::snprintf(line, sizeof line,
                "cpumodel: test checks=%u failed=%u first_line=%u vectors=%u actions=%u max_err_e9=%u %s\n",
                r.checks, r.failed, r.first_failed_line, r.vectors, r.actions_matched, r.max_error_e9,
                r.failed ? "FAIL" : "PASS");
        } else {
            kos::process::telemetry::Sample s;
            float f[cm::kInputs];
            const cm::Status st = kos::process::telemetry::Copy(&s, 1) ? cm::Features(s, f) : cm::Status::IncompleteInput;
            kos::sys::snprintf(line, sizeof line,
                "cpumodel: 6-8-5, %u parameters, format %u, features %u. No trained weights loaded (#81): "
                "no change proposed. Last sample: %s\n", cm::kParams, cm::kFormatVersion, cm::kFeatureVersion,
                st == cm::Status::Ok ? "usable" : "not usable (incomplete window)");
        }
        TTY::Write(line);
        kos::lib::serial_write(line);
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: the background CPU quota (#78). `cpuquota` shows it;
    // `cpuquota on|off` turns the control on (off restores 100%);
    // `cpuquota -10|-5|0|+5|+10 [SECONDS]` changes or renews it for a lease.
    if (String::strcmp((const int8_t*)command, (const int8_t*)"cpuquota", 8) == 0 && command[8] == '\0') {
        namespace q = kos::process::quota;
        char line[200];
        const char* p = args ? args : "";
        while (*p == ' ') ++p;
        const char* result = nullptr;
        if (p[0] == 'o' && p[1] == 'n' && p[2] == '\0') { q::SetEnabled(true); result = "on"; }
        else if (p[0] == 'o' && p[1] == 'f' && p[2] == 'f' && p[3] == '\0') { q::SetEnabled(false); result = "off"; }
        else if (String::strcmp((const int8_t*)p, (const int8_t*)"sweep ", 6) == 0) {
            uint32_t dwell = 0;
            for (p += 6; *p >= '0' && *p <= '9' && dwell < 1000; ++p) dwell = dwell * 10 + (uint32_t)(*p - '0');
            result = q::StartSweep(dwell) ? "sweep" : "refused";
        }
        else if (*p) {
            // [+|-]digits [seconds]: anything else is passed on as invalid
            int32_t sign = 1, delta = 0, digits = 0;
            if (*p == '+' || *p == '-') sign = *p++ == '-' ? -1 : 1;
            while (*p >= '0' && *p <= '9' && digits < 6) { delta = delta * 10 + (*p++ - '0'); ++digits; }
            uint32_t lease_s = q::kDefaultLeaseMs / 1000;
            bool ok = digits > 0 && (*p == '\0' || *p == ' ');
            while (*p == ' ') ++p;
            if (ok && *p) {
                lease_s = 0;
                for (digits = 0; *p >= '0' && *p <= '9' && digits < 6; ++digits) lease_s = lease_s * 10 + (uint32_t)(*p++ - '0');
                ok = digits > 0 && *p == '\0';
            }
            result = q::ResultName(q::Request(ok ? sign * delta : 999, lease_s * 1000));
        }
        const q::State st = q::Get();
        kos::sys::snprintf(line, sizeof line,
            "cpuquota: result=%s enabled=%u quota_pct=%u.%u lease_ms=%u expired=%u accepted=%u rejected=%u\n",
            result ? result : "status", (uint32_t)st.enabled, st.quota / 10, st.quota % 10, st.lease_ms_left,
            st.expirations, st.accepted, st.rejected);
        TTY::Write(line);
        kos::lib::serial_write(line);
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: the adaptive CPU service (#82). `cpuadapt` shows it;
    // `on|off` starts and stops it; `log [N]` prints its last N records (8
    // by default, at most 64); `model none|test|bad` is for testing it. The
    // lines also go to the serial log, for tools/cpu_adaptive_test.py.
    if (String::strcmp((const int8_t*)command, (const int8_t*)"cpuadapt", 8) == 0 && command[8] == '\0') {
        namespace ad = kos::process::adaptive;
        namespace fm = kos::process::adaptive::filemodel;
        static char line[1400];
        const auto is = [](const char* a, const char* b) {
            while (*a && *a == *b) { ++a; ++b; }
            return !*a && !*b;
        };
        const auto print = [](const char* text) {
            TTY::Write(text); TTY::Write("\n");
            kos::lib::serial_write(text); kos::lib::serial_write("\n");
        };
        const char* p = args ? args : "";
        while (*p == ' ') ++p;
        const bool log = p[0] == 'l' && p[1] == 'o' && p[2] == 'g' && (p[3] == '\0' || p[3] == ' ');
        if (log) {
            uint32_t n = 0;
            for (p += 3; *p == ' '; ++p) {}
            for (; *p >= '0' && *p <= '9' && n < 1000; ++p) n = n * 10 + (uint32_t)(*p - '0');
            if (n == 0) n = 8;
            if (n > ad::kTraceSize) n = ad::kTraceSize;
            static ad::Record records[ad::kTraceSize];
            const uint32_t got = ad::Copy(records, n);
            if (!got) TTY::Write("cpuadapt: nothing recorded (cpuadapt on)\n");
            for (uint32_t i = 0; i < got; ++i) {
                int k = 0;
                for (const char* t = "cpuadapt-log: "; *t; ++t) line[k++] = *t;
                ad::Format(records[i], line + k, sizeof line - (uint32_t)k);
                print(line);
            }
        } else {
            const char* result = "status";
            if (is(p, "on")) result = ad::Start() ? "on" : "failed";
            else if (is(p, "off")) { ad::Stop(); result = "off"; }
            else if (is(p, "observe")) { ad::SetCharge(ad::Charge::Nobody); result = "observe"; }
            else if (is(p, "active rule")) result = ad::SetCharge(ad::Charge::Rule) ? "active" : "refused";
            else if (is(p, "active model")) result = ad::SetCharge(ad::Charge::Model) ? "active" : "refused";
            else if (is(p, "model none")) { ad::UseModel(ad::ModelSource::None); result = "model"; }
            else if (is(p, "model test")) { ad::UseModel(ad::ModelSource::Test); result = "model"; }
            else if (is(p, "model bad")) { ad::UseModel(ad::ModelSource::Bad); result = "model"; }
            // A model file on the GPU or the CPU (#278)
            else if (p[0] == 'm' && !String::strcmp((const int8_t*)p, (const int8_t*)"model file ", 11)) {
                const char* path = p + 11;
                while (*path == ' ') ++path;
                if (*path == '/') { ad::UseModelFile(path); result = "model"; }
                else result = "invalid";
            }
            else if (is(p, "run auto")) { fm::SetMode(ad::RunMode::Auto); result = "run"; }
            else if (is(p, "run cpu")) { fm::SetMode(ad::RunMode::Cpu); result = "run"; }
            else if (is(p, "run gpu")) { fm::SetMode(ad::RunMode::Gpu); result = "run"; }
            else if (is(p, "fault gpu")) { fm::InjectFault(); result = "fault"; }
            else if (*p) result = "invalid";
            kos::sys::snprintf(line, sizeof line, "cpuadapt: result=%s ", result);
            uint32_t k = (uint32_t)String::strlen((const int8_t*)line);
            ad::Format(ad::Get(), line + k, sizeof line - k);
            k = (uint32_t)String::strlen((const int8_t*)line);
            if (k + 2 < sizeof line) {
                line[k++] = ' ';
                fm::Info info;
                fm::Get(info);
                fm::Format(info, line + k, sizeof line - k);
            }
            // What KOs holds while it runs (#280): the kernel heap, and the
            // resources alive on the virtual GPU with their copies in RAM
            k = (uint32_t)String::strlen((const int8_t*)line);
            if (k + 100 < sizeof line) {
                namespace vgd = kos::drivers::gpu::virtio_gpu;
                const auto res = vgd::VirtioGpuDriver::ResourceStats();
                kos::sys::snprintf(line + k, sizeof line - k, " heap_kib=%u gpu_resources=%u gpu_resource_kib=%u gpu_device_kib=%u",
                                   kos::memory::Heap::Used() / 1024, res.resources, res.bytes / 1024,
                                   res.device_bytes / 1024);
            }
            print(line);
        }
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: `cpuload THREADS SECONDS`, a controlled background load (#80)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"cpuload", 7) == 0 && command[7] == '\0') {
        uint32_t v[3] = {0, 0, 0};
        const char* p = args;
        for (int i = 0; i < 3 && p && *p; ++i) {
            while (*p == ' ') ++p;
            while (*p >= '0' && *p <= '9' && v[i] < 100000) v[i] = v[i] * 10 + (uint32_t)(*p++ - '0');
        }
        while (p && *p == ' ') ++p;
        const bool fg = p && p[0] == 'f' && p[1] == 'g' && (p[2] == '\0' || p[2] == ' ');
        if (!v[0] || !v[1]) {
            TTY::Write("usage: cpuload THREADS SECONDS [BURST] [fg] (work at normal priority, one CPU each in turn;\n"
                       "       BURST: that many seconds of work, then as many of rest;\n"
                       "       background unless fg: fg threads are never limited by cpuquota)\n");
        } else {
            char line[96];
            const uint32_t started = kos::process::telemetry::StartLoad(v[0], v[1], !fg, v[2]);
            char bursts[32] = "";
            if (v[2]) kos::sys::snprintf(bursts, sizeof bursts, ", in bursts of %u s", v[2]);
            kos::sys::snprintf(line, sizeof line, "cpuload: %u %s threads for %u s%s\n", started,
                               fg ? "foreground" : "background", v[1], bursts);
            TTY::Write(line);
            kos::lib::serial_write(line);
        }
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: virtio-gpu state read at boot (#45)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"gpuinfo", 7) == 0 && command[7] == '\0') {
        kos::drivers::gpu::virtio_gpu::VirtioGpuDriver::Describe(
            [](void*, const char* line) { TTY::Write(line); TTY::Write("\n"); }, nullptr);
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: a triangle drawn by VirGL, in a window run by this thread (#49)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"gputri", 6) == 0 && command[6] == '\0') {
        kos::ui::RunGpuTriangle(
            [](void*, const char* line) { TTY::Write(line); TTY::Write("\n"); }, nullptr);
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: depth and textures, the device against the CPU (#50)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"gpuscene", 8) == 0 && command[8] == '\0') {
        kos::ui::RunGpuScene(
            [](void*, const char* line) { TTY::Write(line); TTY::Write("\n"); }, nullptr);
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: matrix products, the device against the CPU (#273)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"gpucompute", 10) == 0 && command[10] == '\0') {
        if (!kos::ui::RunGpuCompute(args ? args : "", [](void*, const char* line) { TTY::Write(line); TTY::Write("\n"); }, nullptr))
            TTY::Write("usage: gpucompute [memory | posted | model | latency 0 | latency 1]\n");
        input_buffer_pos = 0;
        return;
    }

    if (String::strcmp((const int8_t*)command, (const int8_t*)"mousespace", 10) == 0 && command[10] == '\0') {
        if (!kos::gfx::IsAvailable()) {
            TTY::Write("Graphics mode not active\n");
            input_buffer_pos = 0;
            return;
        }

        if (!args[0]) {
            int w = 0, h = 0;
            kos::ui::GetMouseDesktopSpace(w, h);
            TTY::Write("Mouse desktop space: ");
            TTY::WriteHex((uint32_t)w);
            TTY::Write("x");
            TTY::WriteHex((uint32_t)h);
            TTY::Write(" (hex)\nUsage: mousespace <desktop_w> <desktop_h>\n");
            TTY::Write("       mousespace auto\n");
            input_buffer_pos = 0;
            return;
        }

        char argsCopy[256];
        int cp = 0;
        while (args[cp] && cp < (int)sizeof(argsCopy) - 1) { argsCopy[cp] = args[cp]; ++cp; }
        argsCopy[cp] = 0;

        char* argv[3];
        int argc = 0;
        char* p = argsCopy;
        while (*p && argc < 3) {
            while (*p == ' ') ++p;
            if (!*p) break;
            argv[argc++] = p;
            while (*p && *p != ' ') ++p;
            if (*p) { *p = 0; ++p; }
        }

        if (argc == 1 && String::strcmp((const int8_t*)argv[0], (const int8_t*)"auto", 4) == 0 && argv[0][4] == 0) {
            kos::ui::AutoCalibrateMouseDesktopSpace();
            bool saved = kos::ui::SaveMouseDesktopSpaceConfig();
            TTY::Write(saved ? "Mouse desktop space auto-calibrated and saved\n"
                             : "Mouse desktop space auto-calibrated (save failed)\n");
            input_buffer_pos = 0;
            return;
        }

        if (argc < 2) {
            TTY::Write("Usage: mousespace <desktop_w> <desktop_h>\n");
            TTY::Write("       mousespace auto\n");
            input_buffer_pos = 0;
            return;
        }

        uint32_t w = 0;
        uint32_t h = 0;
        for (int i = 0; argv[0][i]; ++i) {
            if (argv[0][i] < '0' || argv[0][i] > '9') break;
            w = w * 10u + (uint32_t)(argv[0][i] - '0');
        }
        for (int i = 0; argv[1][i]; ++i) {
            if (argv[1][i] < '0' || argv[1][i] > '9') break;
            h = h * 10u + (uint32_t)(argv[1][i] - '0');
        }

        if (w == 0 || h == 0) {
            TTY::Write("Invalid dimensions\n");
            input_buffer_pos = 0;
            return;
        }

        kos::ui::SetMouseDesktopSpace((int)w, (int)h);
        bool saved = kos::ui::SaveMouseDesktopSpaceConfig();
        TTY::Write(saved ? "Mouse desktop space updated and saved\n"
                         : "Mouse desktop space updated (save failed)\n");
        input_buffer_pos = 0;
        return;
    }

    // Fast-path: message queue commands (need argument parsing)
    if (String::strcmp((const int8_t*)command, (const int8_t*)"mqueues", 7) == 0 && command[7] == '\0') {
        if (g_message_queue_manager) {
            g_message_queue_manager->PrintAllQueues();
        } else {
            TTY::Write("Message queue manager not available\n");
        }
        input_buffer_pos = 0;
        return;
    }

    if (String::strcmp((const int8_t*)command, (const int8_t*)"mkmq", 4) == 0 && command[4] == '\0') {
        char argsCopy[256];
        int cp = 0;
        while (args[cp] && cp < (int)sizeof(argsCopy) - 1) { argsCopy[cp] = args[cp]; ++cp; }
        argsCopy[cp] = 0;

        const int kMaxArgs = 4;
        char* argv[kMaxArgs];
        int argc = 0;
        char* p = argsCopy;
        while (*p && argc < kMaxArgs) {
            while (*p == ' ') ++p;
            if (!*p) break;
            argv[argc++] = p;
            while (*p && *p != ' ') ++p;
            if (*p) { *p = 0; ++p; }
        }

        if (argc < 1) {
            TTY::Write("Usage: mkmq <name> [max_messages] [max_message_size]\n");
            input_buffer_pos = 0;
            return;
        }

        uint32_t max_messages = 64;
        uint32_t max_message_size = 256;
        if (argc >= 2) {
            uint32_t v = 0;
            for (int i = 0; argv[1][i]; ++i) {
                if (argv[1][i] < '0' || argv[1][i] > '9') break;
                v = v * 10u + (uint32_t)(argv[1][i] - '0');
            }
            if (v > 0) max_messages = v;
        }
        if (argc >= 3) {
            uint32_t v = 0;
            for (int i = 0; argv[2][i]; ++i) {
                if (argv[2][i] < '0' || argv[2][i] > '9') break;
                v = v * 10u + (uint32_t)(argv[2][i] - '0');
            }
            if (v > 0) max_message_size = v;
        }

        uint32_t qid = MessageQueueAPI::CreateQueue(argv[0], max_messages, max_message_size);
        if (qid) {
            TTY::Write("Created message queue: ");
            TTY::Write(argv[0]);
            TTY::Write(" (ID: ");
            TTY::WriteHex(qid);
            TTY::Write(")\n");
        } else {
            TTY::Write("Failed to create message queue\n");
        }
        input_buffer_pos = 0;
        return;
    }

    if (String::strcmp((const int8_t*)command, (const int8_t*)"rmmq", 4) == 0 && command[4] == '\0') {
        if (!args[0]) {
            TTY::Write("Usage: rmmq <name>\n");
            input_buffer_pos = 0;
            return;
        }
        if (MessageQueueAPI::DestroyQueue(args)) {
            TTY::Write("Removed message queue: ");
            TTY::Write(args);
            TTY::Write("\n");
        } else {
            TTY::Write("Failed to remove message queue or queue not found\n");
        }
        input_buffer_pos = 0;
        return;
    }

    if (String::strcmp((const int8_t*)command, (const int8_t*)"mqsend", 6) == 0 && command[6] == '\0') {
        char argsCopy[256];
        int cp = 0;
        while (args[cp] && cp < (int)sizeof(argsCopy) - 1) { argsCopy[cp] = args[cp]; ++cp; }
        argsCopy[cp] = 0;

        const int kMaxArgs = 16;
        char* argv[kMaxArgs];
        int argc = 0;
        char* p = argsCopy;
        while (*p && argc < kMaxArgs) {
            while (*p == ' ') ++p;
            if (!*p) break;
            argv[argc++] = p;
            while (*p && *p != ' ') ++p;
            if (*p) { *p = 0; ++p; }
        }

        if (argc < 3) {
            TTY::Write("Usage: mqsend <queue> <receiver_id> <payload>\n");
            input_buffer_pos = 0;
            return;
        }

        uint32_t receiver_id = 0;
        const char* rid = argv[1];
        int rid_start = 0;
        int rid_base = 10;
        if (rid[0] == '0' && (rid[1] == 'x' || rid[1] == 'X')) {
            rid_start = 2;
            rid_base = 16;
        }
        for (int i = rid_start; rid[i]; ++i) {
            char c = rid[i];
            if (rid_base == 10) {
                if (c < '0' || c > '9') break;
                receiver_id = receiver_id * 10u + (uint32_t)(c - '0');
            } else {
                receiver_id <<= 4;
                if (c >= '0' && c <= '9') receiver_id += (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') receiver_id += (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') receiver_id += (uint32_t)(c - 'A' + 10);
                else break;
            }
        }

        char payload[256];
        int pos = 0;
        for (int i = 2; i < argc && pos < (int)sizeof(payload) - 1; ++i) {
            const char* part = argv[i];
            for (int j = 0; part[j] && pos < (int)sizeof(payload) - 1; ++j) {
                payload[pos++] = part[j];
            }
            if (i + 1 < argc && pos < (int)sizeof(payload) - 1) payload[pos++] = ' ';
        }
        payload[pos] = 0;

        bool ok = MessageQueueAPI::Send(argv[0], receiver_id, MSG_TYPE_COMMAND,
                                        payload, (uint32_t)(pos + 1), true);
        TTY::Write(ok ? "Message sent\n" : "Failed to send message\n");
        input_buffer_pos = 0;
        return;
    }

    if (String::strcmp((const int8_t*)command, (const int8_t*)"mqrecv", 6) == 0 && command[6] == '\0') {
        char argsCopy[256];
        int cp = 0;
        while (args[cp] && cp < (int)sizeof(argsCopy) - 1) { argsCopy[cp] = args[cp]; ++cp; }
        argsCopy[cp] = 0;

        const int kMaxArgs = 3;
        char* argv[kMaxArgs];
        int argc = 0;
        char* p = argsCopy;
        while (*p && argc < kMaxArgs) {
            while (*p == ' ') ++p;
            if (!*p) break;
            argv[argc++] = p;
            while (*p && *p != ' ') ++p;
            if (*p) { *p = 0; ++p; }
        }

        if (argc < 1) {
            TTY::Write("Usage: mqrecv <queue> [max_bytes]\n");
            input_buffer_pos = 0;
            return;
        }

        uint32_t max_bytes = 255;
        if (argc >= 2) {
            uint32_t v = 0;
            for (int i = 0; argv[1][i]; ++i) {
                if (argv[1][i] < '0' || argv[1][i] > '9') break;
                v = v * 10u + (uint32_t)(argv[1][i] - '0');
            }
            if (v > 0 && v < 1024) max_bytes = v;
        }

        uint8_t msg_buf[1024];
        MessageType msg_type = MSG_TYPE_GENERIC;
        uint32_t bytes_read = 0;
        uint32_t sender_id = 0;
        uint32_t message_id = 0;
        bool ok = MessageQueueAPI::Receive(argv[0], &msg_type,
                                           msg_buf, max_bytes,
                                           &bytes_read, &sender_id,
                                           &message_id, false);
        if (!ok) {
            TTY::Write("No message available\n");
            input_buffer_pos = 0;
            return;
        }

        TTY::Write("Received message id=");
        TTY::WriteHex(message_id);
        TTY::Write(" from=");
        TTY::WriteHex(sender_id);
        TTY::Write(" type=");
        TTY::WriteHex((uint32_t)msg_type);
        TTY::Write(" bytes=");
        TTY::WriteHex(bytes_read);
        TTY::Write("\nPayload: ");
        for (uint32_t i = 0; i < bytes_read; ++i) {
            char c = (char)msg_buf[i];
            if (c == 0) break;
            if (c < 32 || c > 126) c = '.';
            TTY::PutChar(c);
        }
        TTY::Write("\n");
        input_buffer_pos = 0;
        return;
    }

    // Create command execution thread
    uint32_t cmd_thread_id = CreateCommandThread(command, args);

    if (cmd_thread_id) {
        command_count++;
        // Behave like a foreground job: the prompt returns when it finishes.
        while (g_scheduler && g_scheduler->FindTask(cmd_thread_id)) {
            SchedulerAPI::SleepThread(10);
        }
    } else {
#ifndef KOS_BUILD_APPS
        if (kos::sys::RunIsolatedCommand(argc, argv, nullptr, 0, nullptr, !queued_command) != kos::sys::kNotIsolatedCommand) return;
        if (!kos::kernel::LegacyExecutionEnabled()) {
            TTY::Write("Protected mode: choose an isolated .uelf; Ring 0 programs are disabled\n");
            return;
        }
#endif
        // Fallback: try to execute as external ELF from /bin/<cmd>.elf
        // /bin/<command>.elf, or a path such as ./hello or /home/hello.elf
        if (kos::fs::g_fs_ptr) {
            // One buffer per run: other terminals load programs at the same time
            const uint32_t kElfMax = 256 * 1024;
            uint8_t* elfBuf = (uint8_t*)kos::memory::Heap::Alloc(kElfMax, 16);
            int8_t elfPath[176];
            kos::sys::SetCwd((const int8_t*)cwd);
            int32_t n = elfBuf ? kos::sys::ReadProgram((const int8_t*)command, elfBuf, kElfMax,
                                                       elfPath, sizeof(elfPath)) : -1;
            if (n > 0) {
                // Pass args to app and execute
                kos::sys::SetArgs(argc, argv, (const int8_t*)input_buffer);
                if (!kos::lib::ELFLoader::LoadAndExecute(elfBuf, (uint32_t)n)) {
                    TTY::Write((const int8_t*)"ELF load failed\n");
                }
            } else if (!elfBuf) {
                TTY::Write((const int8_t*)"Out of memory\n");
            } else if (n == kos::sys::kPathTooLong) {
                TTY::Write("shell: program path too long\n");
            } else {
                bool isPath = false;
                for (const int8_t* c = (const int8_t*)command; *c; ++c) if (*c == '/') isPath = true;
                TTY::Write((const int8_t*)(isPath ? "No such program: " : "Unknown command: "));
                TTY::Write((const int8_t*)command);
                TTY::Write((const int8_t*)"\n");
            }
            if (elfBuf) kos::memory::Heap::Free(elfBuf);
        } else {
            TTY::Write((const int8_t*)"No filesystem mounted; cannot run external commands\n");
        }
    }
    
    // Clear input buffer
    input_buffer_pos = 0;
}

uint32_t ThreadedShell::CreateCommandThread(const char* command, const char* args) {
    if (!g_thread_manager || !command) return 0;
    
    // Determine command thread entry point
    void* entry_point = GetCommandEntryPoint(command);
    if (!entry_point) return 0;
    
    // Create thread name
    char thread_name[64];
    int name_pos = 0;
    const char* prefix = "cmd-";
    for (int i = 0; prefix[i]; i++) {
        thread_name[name_pos++] = prefix[i];
    }
    for (int i = 0; command[i] && name_pos < 59; i++) {
        thread_name[name_pos++] = command[i];
    }
    thread_name[name_pos] = '\0';
    
    // Create command thread; its output goes to this shell's terminal
    uint32_t tid = g_thread_manager->CreateUserThread(entry_point, 4096, PRIORITY_NORMAL,
                                                      thread_name, shell_thread_id);
#ifndef KOS_BUILD_APPS
    if (tid && terminal >= 0) kos::gfx::Terminal::BindThread(tid, terminal);
#endif
    return tid;
}

void* ThreadedShell::GetCommandEntryPoint(const char* command) {
    // Map commands to thread entry points
    if (String::strcmp((const int8_t*)command, (const int8_t*)"help", 4) == 0) {
        return (void*)cmd_help_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"ps", 2) == 0) {
        return (void*)cmd_ps_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"threads", 7) == 0) {
        return (void*)cmd_threads_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"pipes", 5) == 0) {
        return (void*)cmd_pipes_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"mkpipe", 6) == 0) {
        return (void*)cmd_mkpipe_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"rmpipe", 6) == 0) {
        return (void*)cmd_rmpipe_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"kill", 4) == 0) {
        return (void*)cmd_kill_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"suspend", 7) == 0) {
        return (void*)cmd_suspend_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"resume", 6) == 0) {
        return (void*)cmd_resume_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"sleep", 5) == 0) {
        return (void*)cmd_sleep_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"yield", 5) == 0) {
        return (void*)cmd_yield_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"logo", 4) == 0) {
        return (void*)cmd_logo_thread;
    } else if (String::strcmp((const int8_t*)command, (const int8_t*)"logo32", 6) == 0) {
        return (void*)cmd_logo32_thread;
    }
    
    return nullptr; // Unknown command
}

void ThreadedShell::OnKeyPressed(char key) {
    // May run from the keyboard IRQ: never take a (yielding) mutex here.
    // While a command is executing, the line is not being edited.
    if (input_ready) return;
#ifndef KOS_BUILD_APPS
    // Echo into this shell's terminal, whatever thread is interrupted.
    kos::gfx::Terminal::Target echo(terminal);
#endif
    
    if (key == '\n' || key == '\r') {
        input_buffer[input_buffer_pos] = '\0';
        History().Add(input_buffer);
        input_ready = true;
        TTY::Write("\n");
    } else if ((uint8_t)key == 0xF3 || (uint8_t)key == 0xF4) {
        // Up, Down: the lines run before in this terminal
        input_buffer[input_buffer_pos] = '\0';
        LineHistory& h = History();
        const char* line = (uint8_t)key == 0xF3 ? h.Older(input_buffer) : h.Newer();
        if (line) ReplaceLine(line);
    } else if (key == '\b' || key == 127) {
        // Backspace
        History().StopBrowsing();
        if (input_buffer_pos > 0) {
            input_buffer_pos--;
            input_buffer[input_buffer_pos] = '\0';
            TTY::Write("\b \b"); // Erase character on screen
        }
    } else if (!lineOverflow && key >= 32 && key <= 126) {
        if (input_buffer_pos == SHELL_BUFFER_SIZE - 1) { lineOverflow = true; return; }
        History().StopBrowsing();
        // Printable character
        input_buffer[input_buffer_pos++] = key;
        char str[2] = {key, '\0'};
        TTY::Write(str); // Write single character as string
    }
}

namespace {
// One history per graphical terminal, and one for a shell without one. In
// static memory: the kernel's delete does not free, and a terminal's shell
// is made again with every new terminal.
LineHistory s_histories[kos::gfx::Terminal::kMaxTerminals + 1];
}

LineHistory& ThreadedShell::History() {
    const int32_t t = terminal;
    return s_histories[t >= 0 && t < kos::gfx::Terminal::kMaxTerminals ? t : kos::gfx::Terminal::kMaxTerminals];
}

void ThreadedShell::ReplaceLine(const char* line) {
    while (input_buffer_pos > 0) { --input_buffer_pos; TTY::Write("\b \b"); }
    lineOverflow = false;
    while (line[input_buffer_pos] && input_buffer_pos + 1 < SHELL_BUFFER_SIZE) {
        input_buffer[input_buffer_pos] = line[input_buffer_pos];
        ++input_buffer_pos;
    }
    input_buffer[input_buffer_pos] = '\0';
    TTY::Write(input_buffer);
}

void ThreadedShell::GetStatus(uint32_t* total_commands, uint32_t* active_threads) const {
    if (total_commands) *total_commands = command_count;
    if (active_threads && g_thread_manager) {
        *active_threads = g_thread_manager->GetThreadCount();
    }
}

// Command thread implementations would go here
// For brevity, I'll implement a few key ones:

extern "C" void cmd_help_thread() {
    TTY::Write("=== KOS Threaded Shell Commands ===\n");
    TTY::Write("System Commands:\n");
    TTY::Write("  help           - Show this help (threaded)\n");
    TTY::Write("  ps             - Show scheduler statistics (threaded)\n");
    TTY::Write("  threads        - Show all threads (threaded)\n");
    TTY::Write("  yield          - Yield CPU to other threads\n");
    TTY::Write("  mousespace [w h]- Calibrate mouse to desktop resolution\n");
    TTY::Write("  mousespace auto - Auto calibrate mouse desktop space\n");
    TTY::Write("\nThread Management:\n");
    TTY::Write("  kill <id>      - Kill thread by ID (hex)\n");
    TTY::Write("  suspend <id>   - Suspend thread by ID (hex)\n");
    TTY::Write("  resume <id>    - Resume thread by ID (hex)\n");
    TTY::Write("  sleep <ms>     - Sleep current thread (decimal ms)\n");
    TTY::Write("\nPipe Commands:\n");
    TTY::Write("  pipes          - Show all active pipes (threaded)\n");
    TTY::Write("  mkpipe <name>  - Create a new pipe (threaded)\n");
    TTY::Write("  rmpipe <name>  - Remove a pipe (threaded)\n");
    TTY::Write("\nMessage Queue Commands:\n");
    TTY::Write("  mqueues        - Show all active message queues\n");
    TTY::Write("  mkmq <n> [m] [s]- Create message queue\n");
    TTY::Write("  rmmq <name>    - Remove message queue\n");
    TTY::Write("  mqsend <q> <r> <msg> - Send IPC message\n");
    TTY::Write("  mqrecv <q> [n] - Receive IPC message\n");
    TTY::Write("\nDemo Commands:\n");
    TTY::Write("  hello / neofetch - The KOs logo and the system details\n");
    TTY::Write("  logo           - Show the KOs logo in the terminal\n");
    TTY::Write("  logo32         - Show the KOs logo in a window\n");
    TTY::Write("\nAll commands now execute as independent threads!\n");
    
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_ps_thread() {
    if (g_scheduler) {
        g_scheduler->PrintTaskList();
    } else {
        TTY::Write("Scheduler not available\n");
    }
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_threads_thread() {
    if (g_thread_manager) {
        g_thread_manager->PrintAllThreads();
    } else {
        TTY::Write("Thread manager not available\n");
    }
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_pipes_thread() {
    if (g_pipe_manager) {
        g_pipe_manager->PrintAllPipes();
    } else {
        TTY::Write("Pipe manager not available\n");
    }
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_yield_thread() {
    TTY::Write("Yielding CPU from command thread...\n");
    SchedulerAPI::YieldThread();
    TTY::Write("Command thread resumed\n");
    SchedulerAPI::ExitThread();
}

// Additional command thread implementations

extern "C" void cmd_mkpipe_thread() {
    // Create pipe (simplified - would need argument parsing)
    uint32_t pipe_id = PipeAPI::CreatePipe("demo-pipe", 1024, 16);
    if (pipe_id) {
        TTY::Write("Created pipe: demo-pipe (ID: ");
        TTY::WriteHex(pipe_id);
        TTY::Write(")\n");
    } else {
        TTY::Write("Failed to create pipe\n");
    }
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_rmpipe_thread() {
    // Remove pipe (simplified)
    if (PipeAPI::DestroyPipe("demo-pipe")) {
        TTY::Write("Removed pipe: demo-pipe\n");
    } else {
        TTY::Write("Failed to remove pipe or pipe not found\n");
    }
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_kill_thread() {
    TTY::Write("Kill command - thread ID required\n");
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_suspend_thread() {
    TTY::Write("Suspend command - thread ID required\n");
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_resume_thread() {
    TTY::Write("Resume command - thread ID required\n");
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_sleep_thread() {
    TTY::Write("Sleep command - sleeping for 1 second\n");
    SchedulerAPI::SleepThread(1000);
    TTY::Write("Sleep command finished\n");
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_logo_thread() {
    TTY::Write("\n");
    kos::console::PrintLogoBlockArt();
    TTY::Write("\n");
    
    // Give some time for output to be processed before thread exits
    SchedulerAPI::SleepThread(100);
    SchedulerAPI::ExitThread();
}

extern "C" void cmd_logo32_thread() {
    if (!kos::ui::logowin::Open()) kos::console::PrintLogoFramebuffer32();
    
    // Give some time for output to be processed before thread exits
    SchedulerAPI::SleepThread(100);
    SchedulerAPI::ExitThread();
}

// ThreadedShellAPI implementation

namespace kos::console::ThreadedShellAPI {
    
    bool InitializeShell() {
        if (!g_threaded_shell) {
            g_threaded_shell = new ThreadedShell();
        }
        return g_threaded_shell->Initialize();
    }
    
    void StartShell() {
        if (g_threaded_shell) {
            g_threaded_shell->Start();
        }
    }
    
    void ProcessKeyInput(char key) {
        if (g_threaded_shell) {
            g_threaded_shell->OnKeyPressed(key);
        }
    }
    
    void RequestPromptRedraw() {
        if (g_threaded_shell) {
            g_threaded_shell->RequestPromptRedraw();
        }
    }
    
    // Shells of the graphical terminals (slot 0 is g_threaded_shell's)
    static ThreadedShell* s_shells[kos::gfx::Terminal::kMaxTerminals];
    static ThreadedShell* volatile s_pending = nullptr;
    static ThreadedShell* s_retired[kos::gfx::Terminal::kMaxTerminals];

    static void extra_shell_entry() {
        ThreadedShell* sh = s_pending;
        s_pending = nullptr;
        if (sh) { sh->Start(); sh->MarkFinished(); }
    }

    bool SpawnShellForTerminal(int32_t term) {
        if (term < 0 || term >= kos::gfx::Terminal::kMaxTerminals || !g_thread_manager) return false;
        ThreadedShell* sh = new ThreadedShell();
        if (!sh) return false;
        if (!sh->Initialize()) { delete sh; return false; }
        sh->SetTerminal(term);
        sh->History().Clear();          // a new terminal starts with no lines
        // Hand the shell to its thread (one spawn at a time).
        for (int i = 0; i < 100 && s_pending; ++i) SchedulerAPI::SleepThread(5);
        if (s_pending) { delete sh; return false; }
        s_pending = sh;
        uint32_t tid = kos::process::ThreadManagerAPI::CreateSystemThread(
            (void*)extra_shell_entry, kos::process::THREAD_SYSTEM_SERVICE, 64 * 1024,
            kos::process::PRIORITY_NORMAL, "shell");
        if (!tid) { s_pending = nullptr; delete sh; return false; }
        s_shells[term] = sh;
        if (!g_threaded_shell) g_threaded_shell = sh;   // the "main" shell for legacy callers
        return true;
    }

    ThreadedShell* ShellForWindow(uint32_t winId) {
#ifndef KOS_BUILD_APPS
        const int32_t term = kos::gfx::Terminal::ForWindow(winId);
        if (term < 0) return nullptr;
        return s_shells[term];
#else
        (void)winId;
#endif
        return nullptr;
    }


    void StopShellForTerminal(int32_t term) {
        if (term < 0 || term >= kos::gfx::Terminal::kMaxTerminals) return;
        ThreadedShell* sh = s_shells[term];
        s_shells[term] = nullptr;
        if (!sh) return;
#ifndef KOS_BUILD_APPS
        const auto window = kos::gfx::Terminal::WindowOf(term);
        kos::gfx::Terminal::DetachTab(term);
        s_retired[term] = sh;
        if (window && g_scheduler) g_scheduler->RouteUserKey(term, window, 3);
#endif
        sh->RequestStop();
        if (g_threaded_shell == sh) {                    // promote another open shell
            g_threaded_shell = nullptr;
            for (int i = 0; i < kos::gfx::Terminal::kMaxTerminals; ++i)
                if (s_shells[i]) { g_threaded_shell = s_shells[i]; break; }
        }
    }

    void ReapClosedTerminals() {
#ifndef KOS_BUILD_APPS
        for (int32_t term = 0; term < kos::gfx::Terminal::kMaxTerminals; ++term) {
            auto* sh = s_retired[term];
            if (sh && sh->IsFinished()) {
                s_retired[term] = nullptr;
                kos::gfx::Terminal::Destroy(term);
                delete sh;
            }
        }
#endif
    }

    void ShowShellStatus() {
        if (g_threaded_shell) {
            uint32_t commands, threads;
            g_threaded_shell->GetStatus(&commands, &threads);
            TTY::Write("Shell Status - Commands: ");
            TTY::WriteHex(commands);
            TTY::Write(", Threads: ");
            TTY::WriteHex(threads);
            TTY::Write("\n");
        } else {
            TTY::Write("Threaded shell not initialized\n");
        }
    }
}