#include <kernel/power.hpp>
#include <process/cpu_telemetry.hpp>
#include <lib/sysapi.hpp>
#include <lib/command_line.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <services/window_manager.hpp>
#include <graphics/compositor.hpp>
#include <graphics/framebuffer.hpp>
#include <console/logger.hpp>
#include <ui/framework.hpp>
#include <ui/input.hpp>
#include <ui/login_screen.hpp>
#include <ui/process_viewer.hpp>
#include <graphics/terminal.hpp>
#include <graphics/font8x8_basic.hpp>
#include <services/service_manager.hpp>
#include <services/user_service.hpp>
#include <console/tty.hpp>
#include <drivers/mouse/mouse_stats.hpp>
#include <drivers/mouse/mouse_driver.hpp>
#include <drivers/keyboard/keyboard_driver.hpp>
#include <kernel/globals.hpp>
#include <ui/cursor.hpp>
#include <console/shell.hpp>
#include <console/threaded_shell.hpp>
#include <drivers/ps2/ps2.hpp>
#include <lib/serial.hpp>
#include <lib/stdio.hpp>
#include <drivers/net/e1000/e1000_poll.h>
#include <ui/route_map.hpp>
#include <ui/logo_window.hpp>
#include <drivers/gpu/vmsvga.hpp>
#include <graphics/gpu_accel.hpp>
#include <process/thread_manager.hpp>
#include <process/scheduler.hpp>
#include <fs/filesystem.hpp>

// Use the canonical kernel global mouse driver pointer declared in `kernel/globals.hpp`.
// Access it as `kos::g_mouse_driver_ptr`.

// New modular system components
#include <input/event_queue.hpp>
#include <ui/window_registry.hpp>
#include <ui/component.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <ui/system_components.hpp>
#include <ui/datetime_window.hpp>
#include <ui/neural_dock.hpp>
#include <ui/ide_component.hpp>
#include <ui/desktop_icons.hpp>
#include <ui/app_gfx.hpp>
#include <drivers/keyboard/keyboard_layout.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <ui/theme.hpp>
#include <kos/context_menu.h>
#ifdef KOS_NATIVE_QUEUE_DESKTOP_TEST
#include "native_queue_desktop_probe.hpp"
#endif
using namespace kos::services;

namespace kos { namespace services {

static uint32_t t = 0;
static uint32_t s_mouse_win_id = 0; // small diagnostics window for mouse position
static uint32_t s_login_win_id = 0; // login window id during pre-login
static uint32_t s_process_monitor_win_id = 0; // process monitor window id
static bool s_login_active = false;
// 0=never, 1=until first packet (default), 2=always
static uint8_t s_mouse_poll_mode = 1;
static bool s_taskbar_enabled = true;
static uint32_t s_terminal_counter = 1; // for titling Shell N
static uint32_t s_prev_kbd_ev = 0;      // track keyboard event counter
static int s_kbd_evt_flash = 0;         // frames to flash indicator when keys arrive
static uint32_t s_clock_win_id = 0; // desktop clock/date widget
static uint32_t s_system_hud_win_id = 0; // desktop CPU/MEM/GPU/BAT widget
static uint32_t s_network_hud_win_id = 0; // desktop network (IP/MAC) widget
static uint32_t s_neural_win_id = 0; // desktop neural network widget
static uint32_t s_hardware_info_win_id = 0; // desktop hardware information window
static uint32_t s_datetime_win_id = 0;      // "Date and Time": clock, calendar and time zone

// ========== File Browser window state ==========
static uint32_t s_file_browser_win_id = 0;
static kos::ui::ProcessMonitorComponent s_process_monitor_component;
static kos::ui::ClockComponent s_clock_component;
static kos::ui::SystemHudComponent s_system_hud_component;
static kos::ui::NetworkHudComponent s_network_hud_component;
static kos::ui::NeuralDockComponent s_neural_dock_component;
static kos::ui::MouseDiagnosticComponent s_mouse_component;
static kos::ui::HardwareInfoComponent s_hardware_info_component;
static kos::ui::DateTimeComponent s_datetime_component;
static kos::ui::FileBrowserComponent s_file_browser_component;
static kos::ui::AppMenuComponent s_app_menu_component;

struct DesktopAppEntry {
    char name[48];
    char exec[96];
    char comment[64];
    char icon[32];
    char category[24];    // X-KOS-Category, else the first of Categories: the icons' type
    bool autostart;
    bool terminal;        // console program: runs in a new terminal window
    uint32_t priority;
};

static DesktopAppEntry s_desktop_apps[16];
static uint32_t s_desktop_app_count = 0;
static int32_t s_icon_launch = -1;     // double-clicked icon, until the button is up
static uint32_t s_app_menu_win_id = 0;
static constexpr uint32_t kTaskbarHeight = 22;

static kos_context_menu_t s_context_menu{};
enum class ContextKind { Desktop, Power, PowerDenied, LogOut, LogOutFailed, Keyboard };
static ContextKind s_context_kind = ContextKind::Desktop;
static constexpr const char* kPowerLabels[] = {"Cancel", "Confirm restart", "Confirm shutdown"};
static constexpr const char* kPowerDeniedLabels[] = {"Root sign-in required", "Close"};
static constexpr const char* kLogOutLabels[] = {"Cancel", "Confirm log out"};
static constexpr const char* kLogOutFailedLabels[] = {"A program did not close", "Close"};
// The keyboard button's menu: a row per layout, in keyboard::layout::Layout order
static constexpr const char* kKeyboardLabels[] = {"US  English (US)", "ES  Spanish (Spain)"};
static_assert(sizeof(kKeyboardLabels) / sizeof(*kKeyboardLabels) == kos::drivers::keyboard::layout::kCount,
              "a label per layout");
// Log out: every window is asked to close; programs get this long to do it
static bool s_logout_pending = false;
static uint32_t s_logout_deadline_ms = 0;
static constexpr uint32_t kLogOutWaitMs = 5000;
static void BeginLogOut();
static bool s_context_left = false;    // swallow the release of a menu click
static bool s_context_mouse_tick = false;
static bool s_context_keyboard_tick = false;
static constexpr const char* kContextLabels[] = {
    "Open Terminal", "Open Files", "Open IDE", "Applications", "Sort icons by name", "Sort icons by type"
};
// Where the desktop icons were left (desktop_icons::Format): "col row name" lines
static const int8_t* const kIconPositionsPath = reinterpret_cast<const int8_t*>("/ETC/ICONS.CFG");

static uint32_t StrLen(const char* s) {
    if (!s) return 0;
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static bool StrEq(const char* a, const char* b) {
    if (!a || !b) return false;
    uint32_t i = 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return false;
        ++i;
    }
    return a[i] == 0 && b[i] == 0;
}

static void StrCopy(char* dst, uint32_t dstSize, const char* src) {
    if (!dst || dstSize == 0) return;
    if (!src) { dst[0] = 0; return; }
    uint32_t i = 0;
    while (src[i] && i + 1u < dstSize) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = 0;
}

static void StrTrim(char* s) {
    if (!s) return;
    uint32_t len = StrLen(s);
    uint32_t start = 0;
    while (start < len && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) ++start;
    uint32_t end = len;
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    if (start > 0) {
        uint32_t i = 0;
        while (start + i < end) { s[i] = s[start + i]; ++i; }
        s[i] = 0;
    } else {
        s[end] = 0;
    }
}

static uint32_t ParseU32(const char* s, uint32_t fallback) {
    if (!s || !*s) return fallback;
    uint32_t v = 0;
    bool any = false;
    for (uint32_t i = 0; s[i]; ++i) {
        if (s[i] < '0' || s[i] > '9') break;
        any = true;
        v = v * 10u + static_cast<uint32_t>(s[i] - '0');
    }
    return any ? v : fallback;
}

static bool ParseDesktopEntryBuffer(const char* text, uint32_t len, DesktopAppEntry& out) {
    out.name[0] = 0;
    out.exec[0] = 0;
    out.comment[0] = 0;
    out.icon[0] = 0;
    out.autostart = false;
    out.terminal = true;  // KOs programs are console programs
    out.priority = 100u;
    if (!text || len == 0) return false;

    bool inDesktopSection = false;
    uint32_t pos = 0;
    while (pos < len) {
        char line[192];
        uint32_t li = 0;
        while (pos < len && text[pos] != '\n' && li + 1u < sizeof(line)) {
            line[li++] = text[pos++];
        }
        line[li] = 0;
        if (pos < len && text[pos] == '\n') ++pos;

        StrTrim(line);
        if (!line[0] || line[0] == '#') continue;
        if (StrEq(line, "[Desktop Entry]")) {
            inDesktopSection = true;
            continue;
        }
        if (line[0] == '[') {
            inDesktopSection = false;
            continue;
        }
        if (!inDesktopSection) continue;

        char* eq = nullptr;
        for (uint32_t i = 0; line[i]; ++i) {
            if (line[i] == '=') { eq = &line[i]; break; }
        }
        if (!eq) continue;
        *eq = 0;
        char* key = line;
        char* value = eq + 1;
        StrTrim(key);
        StrTrim(value);

        if (StrEq(key, "Name")) {
            StrCopy(out.name, sizeof(out.name), value);
        } else if (StrEq(key, "Exec")) {
            StrCopy(out.exec, sizeof(out.exec), value);
        } else if (StrEq(key, "Comment")) {
            StrCopy(out.comment, sizeof(out.comment), value);
        } else if (StrEq(key, "Icon")) {
            StrCopy(out.icon, sizeof(out.icon), value);
        } else if (StrEq(key, "Terminal")) {
            out.terminal = !(StrEq(value, "false") || StrEq(value, "0") || StrEq(value, "no"));
        } else if (StrEq(key, "X-KOS-Autostart")) {
            out.autostart = StrEq(value, "true") || StrEq(value, "1") || StrEq(value, "yes");
        } else if (StrEq(key, "X-KOS-Category")) {
            StrCopy(out.category, sizeof(out.category), value);
        } else if (StrEq(key, "Categories") && !out.category[0]) {
            uint32_t n = 0;
            while (value[n] && value[n] != ';' && n + 1u < sizeof(out.category)) { out.category[n] = value[n]; ++n; }
            out.category[n] = 0;
        } else if (StrEq(key, "X-KOS-Priority")) {
            out.priority = ParseU32(value, 100u);
        }
    }

    return (out.name[0] != 0 && out.exec[0] != 0);
}

static bool DiscoverDesktopEntryCallback(const kos::fs::DirEntry* entry, void* userdata) {
    (void)userdata;
    if (!entry || entry->isDir || s_desktop_app_count >= 16u) return true;

    char fullPath[160];
    const char* base = "/USR/SHARE/DESKTOP/";
    StrCopy(fullPath, sizeof(fullPath), base);
    uint32_t p = StrLen(fullPath);
    for (uint32_t i = 0; entry->name[i] && p + 1u < sizeof(fullPath); ++i) {
        fullPath[p++] = static_cast<char>(entry->name[i]);
    }
    fullPath[p] = 0;

    uint8_t buf[2048];
    int32_t n = kos::fs::g_fs_ptr ? kos::fs::g_fs_ptr->ReadFile(reinterpret_cast<const int8_t*>(fullPath), buf, sizeof(buf) - 1u) : -1;
    if (n <= 0) return true;
    buf[n] = 0;

    DesktopAppEntry parsed{};
    if (!ParseDesktopEntryBuffer(reinterpret_cast<const char*>(buf), static_cast<uint32_t>(n), parsed)) {
        return true;
    }

    s_desktop_apps[s_desktop_app_count++] = parsed;
    return true;
}

static void RegisterProcessMonitorComponent(uint32_t windowId);
static void RegisterHardwareInfoComponent(uint32_t windowId);
static void RegisterDateTimeComponent(uint32_t windowId);
static void RegisterFileBrowserComponent(uint32_t windowId);

// Show one of the desktop's own windows; it is made again if it was closed.
static void ShowDesktopWindow(uint32_t& winId, uint32_t w, uint32_t h, uint32_t bg, const char* title,
                              void (*registerComponent)(uint32_t)) {
    kos::gfx::WindowDesc d;
    if (!winId || !kos::ui::GetWindowDesc(winId, d)) {
        if (winId) kos::ui::WindowRegistry::Instance().UnregisterComponent(winId);
        winId = kos::ui::CreateWindowEx(kos::ui::kAutoCoord, kos::ui::kAutoCoord, w, h, bg, title,
                                        kos::ui::WindowRole::Normal,
                                        kos::ui::WF_Resizable | kos::ui::WF_Minimizable |
                                        kos::ui::WF_Maximizable | kos::ui::WF_Closable);
        if (!winId) return;
        registerComponent(winId);
    } else if (kos::ui::GetWindowState(winId) == kos::ui::WindowState::Minimized) {
        kos::ui::RestoreWindow(winId);
    }
    kos::ui::BringToFront(winId);
    kos::ui::SetFocusedWindow(winId);
    kos::ui::InvalidateWindow(winId);
}

static bool StartsWith(const char* s, const char* prefix) {
    while (*prefix) if (*s++ != *prefix++) return false;
    return true;
}

struct ProtectedDesktopApp { const int8_t* name; bool running; uint32_t uid; };
static ProtectedDesktopApp s_player{"player", false, 0};
static ProtectedDesktopApp s_browser{"/bin/browser.uelf", false, 0};

static void RunProtectedDesktopApp(ProtectedDesktopApp& app) {
    const auto* users = kos::services::GetUserService();
    const auto* user = users ? users->CurrentUser() : nullptr;
    if (user && user->uid == __atomic_load_n(&app.uid, __ATOMIC_ACQUIRE)) {
        const int8_t* const argv[] = {app.name};
        int8_t out[128] = {};
        int32_t code = 0;
        const auto result = kos::sys::RunIsolatedCommand(1, argv, out, sizeof(out), &code);
        if (&app == &s_browser && (result != 0 || code != 0)) {
            // result: RunIsolatedCommand's; code: the program's exit status
            char n[40];
            uint32_t k = 0;
            const int32_t v[2] = {result, code};
            for (int f = 0; f < 2; ++f) {
                n[k++] = f ? ' ' : '(';   // "(result code)"
                uint32_t x = v[f] < 0 ? (n[k++] = '-', (uint32_t)-v[f]) : (uint32_t)v[f];
                char d[12]; int m = 0;
                do { d[m++] = (char)('0' + x % 10); x /= 10; } while (x);
                while (m) n[k++] = d[--m];
            }
            n[k++] = ')'; n[k] = 0;
            kos::lib::serial_write("[WM] browser launch failed: ");
            kos::lib::serial_write(out);
            kos::lib::serial_write(" ");
            kos::lib::serial_write(n);
            kos::lib::serial_write("\n");
        }
    }
    __atomic_store_n(&app.running, false, __ATOMIC_RELEASE);
}

static void LaunchProtectedPlayer() { RunProtectedDesktopApp(s_player); }
static void LaunchProtectedBrowser() { RunProtectedDesktopApp(s_browser); }

static bool LaunchDesktopApp(const DesktopAppEntry& app) {
    // Match exact trusted aliases; do not execute arbitrary desktop entry text.
    const bool player = StrEq(app.exec, "builtin:player") || StrEq(app.exec, "/bin/player.elf");
    // Old .desktop files are compatible, but both spellings now resolve
    // the same installed protected ELF. No embedded or legacy fallback.
    const bool browser = StrEq(app.exec, "/bin/browser.uelf") || StrEq(app.exec, "builtin:browser");
    if (browser && kos::kernel::LegacyExecutionEnabled()) return false;
    if ((player || browser) && !kos::kernel::LegacyExecutionEnabled()) {
        ProtectedDesktopApp& target = browser ? s_browser : s_player;
        const auto* users = kos::services::GetUserService();
        const auto* user = users ? users->CurrentUser() : nullptr;
        if (!user) return false;
        if (__atomic_exchange_n(&target.running, true, __ATOMIC_ACQ_REL)) return true;
        __atomic_store_n(&target.uid, user->uid, __ATOMIC_RELEASE);
        if (kos::process::ThreadManagerAPI::CreateSystemThread(
                reinterpret_cast<void*>(browser ? LaunchProtectedBrowser : LaunchProtectedPlayer),
                kos::process::THREAD_SYSTEM_SERVICE, 32 * 1024, kos::process::PRIORITY_NORMAL,
                browser ? "desktop-browser" : "desktop-player")) return true;
        __atomic_store_n(&target.running, false, __ATOMIC_RELEASE);
        return false;
    }
    const char* exec = player ? "/bin/player.elf" : app.exec;
    // Disks made before the Date and Time window still launch `date` in a
    // terminal: open the window instead (the command stays in the shell)
    if (StrEq(exec, "/bin/date.elf")) exec = "builtin:clock";
    // Desktop tools built into the kernel ("builtin:NAME")
    if (StartsWith(exec, "builtin:")) {
        const char* name = exec + 8;
        if (StrEq(name, "ide")) {
            kos::ui::ide::Open();
        } else if (StrEq(name, "terminal")) {
            WindowManager::SpawnTerminal(false);
        } else if (StrEq(name, "files")) {
            ShowDesktopWindow(s_file_browser_win_id, 360, 420, 0xFF0F1320u, "File Browser", RegisterFileBrowserComponent);
        } else if (StrEq(name, "processes")) {
            ShowDesktopWindow(s_process_monitor_win_id, 720, 420, kos::ui::theme::kSurface, "System Process Monitor",
                              RegisterProcessMonitorComponent);
        } else if (StrEq(name, "clock")) {
            ShowDesktopWindow(s_datetime_win_id, 620, 380, kos::ui::theme::kSurface, "Date and Time",
                              RegisterDateTimeComponent);
        } else if (StrEq(name, "hardware")) {
            ShowDesktopWindow(s_hardware_info_win_id, 640, 260, 0xFF0F1420u, "System Hardware Info",
                              RegisterHardwareInfoComponent);
        } else {
            kos::lib::serial_write("[WM] unknown builtin app: ");
            kos::lib::serial_write(exec);
            kos::lib::serial_write("\n");
            return false;
        }
        return true;
    }

    // Keep installed launchers working on existing disks by mapping their
    // exact former paths to fixed isolated applets, never their old ELFs.
    const bool protected_mode = !kos::kernel::LegacyExecutionEnabled();
    const char* applet = nullptr;
    if (protected_mode) {
        if (StrEq(exec, "/bin/date.elf")) applet = "date";
        if (StrEq(exec, "/bin/hardware_info_app.elf")) applet = "hardware_info_app";
        if (StrEq(exec, "/bin/top.elf")) applet = "top";
        if (StrEq(exec, "/bin/process_monitor_app.elf")) applet = "process_monitor_app";
    }
    const char* launch = applet ? applet : exec;
    // Other protected launchers need an isolated file path. Do not pass
    // arbitrary .desktop text to shell built-ins.
    if (protected_mode && !applet) {
        int8_t words[kos::lib::command_line::Capacity];
        const int8_t* argv[kos::lib::command_line::MaxArgs];
        if (kos::lib::command_line::Parse(exec, words, argv) <= 0 ||
            argv[0][0] != '/' || !kos::sys::IsIsolatedProgramName(argv[0])) {
            kos::lib::serial_write("[WM] protected mode: external launcher refused\n");
            return false;
        }
    }

    // Isolated and console programs run in a new terminal, as if typed there.
    if (app.terminal || protected_mode || kos::sys::IsIsolatedProgramName(launch)) {
        const uint32_t win = WindowManager::SpawnTerminal(false);
        kos::console::ThreadedShell* sh = win ? kos::console::ThreadedShellAPI::ShellForWindow(win) : nullptr;
        if (!sh || !sh->QueueCommand(launch)) {
            kos::lib::serial_write("[WM] app launch failed: ");
            kos::lib::serial_write(exec);
            kos::lib::serial_write("\n");
            return false;
        }
        return true;
    }

    uint32_t pid = 0;
    uint32_t tid = kos::process::ThreadManagerAPI::SpawnProcess(
        exec,
        app.name,
        &pid,
        8192,
        kos::process::PRIORITY_NORMAL,
        0);

    if (!tid) {
        kos::lib::serial_write("[WM] app launch failed: ");
        kos::lib::serial_write(exec);
        kos::lib::serial_write("\n");
        return false;
    }

    kos::lib::serial_write("[WM] app launched: ");
    kos::lib::serial_write(app.name);
    kos::lib::serial_write(" -> ");
    kos::lib::serial_write(exec);
    kos::lib::serial_write("\n");
    return true;
}

// Order of the menu, the desktop icons and autostart: priority, then name.
static bool AppBefore(const DesktopAppEntry& a, const DesktopAppEntry& b) {
    if (a.priority != b.priority) return a.priority < b.priority;
    for (uint32_t i = 0;; ++i) {
        char x = a.name[i], y = b.name[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y || !x) return x < y;
    }
}

// Reads the .desktop files and makes the desktop icons again: icon N is
// s_desktop_apps[N].
static void DiscoverDesktopApplications() {
    s_desktop_app_count = 0;
    s_icon_launch = -1;
    kos::ui::desktop_icons::Clear();
    kos::ui::SetPlacementInset(0);
    if (!kos::fs::g_fs_ptr) return;
    (void)kos::fs::g_fs_ptr->EnumDir(reinterpret_cast<const int8_t*>("/USR/SHARE/DESKTOP"), DiscoverDesktopEntryCallback, nullptr);

    for (uint32_t i = 1; i < s_desktop_app_count; ++i) {
        const DesktopAppEntry key = s_desktop_apps[i];
        uint32_t j = i;
        for (; j > 0 && AppBefore(key, s_desktop_apps[j - 1]); --j) s_desktop_apps[j] = s_desktop_apps[j - 1];
        s_desktop_apps[j] = key;
    }

    for (uint32_t i = 0; i < s_desktop_app_count; ++i)
        kos::ui::desktop_icons::Add(s_desktop_apps[i].name, s_desktop_apps[i].icon, s_desktop_apps[i].category);
    // Where the user left them, if they moved or sorted them
    static char saved[kos::ui::desktop_icons::kMaxIcons * 64];
    const int32_t n = kos::fs::g_fs_ptr->ReadFile(kIconPositionsPath, reinterpret_cast<uint8_t*>(saved), sizeof(saved));
    if (n > 0) kos::ui::desktop_icons::Apply(saved, (uint32_t)n);
    kos::ui::desktop_icons::Layout(kos::ui::GetPlacementArea(0u));   // below the widgets
    kos::ui::SetPlacementInset(kos::ui::desktop_icons::Width());
    kos::ui::RequestRedraw();
}

// After an icon was moved or the icons sorted: keep the positions on the
// disk, replacing the file, and let new windows leave the icons' columns free.
static void SaveDesktopIconPositions() {
    kos::ui::SetPlacementInset(kos::ui::desktop_icons::Width());
    if (!kos::fs::g_fs_ptr) return;
    static char text[kos::ui::desktop_icons::kMaxIcons * 64];
    const uint32_t n = kos::ui::desktop_icons::Format(text, sizeof(text));
    const int32_t written = kos::fs::g_fs_ptr->WriteFileMode(kIconPositionsPath, reinterpret_cast<const uint8_t*>(text), n, false);
    kos::lib::serial_write(written == (int32_t)n ? "[WM] desktop icons saved\n" : "[WM] desktop icons: not saved\n");
}

static void LaunchAutostartDesktopApplications() {
    for (uint32_t i = 0; i < s_desktop_app_count; ++i) {
        if (s_desktop_apps[i].autostart) (void)LaunchDesktopApp(s_desktop_apps[i]);
    }
}

static void CloseAppMenuWindow() {
    if (s_app_menu_win_id != 0) {
        // Close it (a minimized menu would stay in the taskbar, one more
        // each time an application is launched)
        kos::ui::WindowRegistry::Instance().UnregisterComponent(s_app_menu_win_id);
        kos::ui::CloseWindow(s_app_menu_win_id);
        s_app_menu_win_id = 0;
    }
}

// The "K" taskbar button: opens the menu above it, or closes it when open.
static void ShowAppMenuWindow() {
    if (s_app_menu_win_id != 0) {
        kos::gfx::WindowDesc d;
        if (kos::ui::GetWindowDesc(s_app_menu_win_id, d)) { CloseAppMenuWindow(); return; }
        kos::ui::WindowRegistry::Instance().UnregisterComponent(s_app_menu_win_id);
        s_app_menu_win_id = 0;
    }

    // Read the entries again: .desktop files may have changed
    DiscoverDesktopApplications();

    kos::ui::AppMenuComponent::DesktopAppEntry apps[16];
    const uint32_t count = s_desktop_app_count;
    for (uint32_t i = 0; i < count; ++i) {
        apps[i].autostart = s_desktop_apps[i].autostart;
        apps[i].priority = s_desktop_apps[i].priority;
        StrCopy(apps[i].name, sizeof(apps[i].name), s_desktop_apps[i].name);
        StrCopy(apps[i].exec, sizeof(apps[i].exec), s_desktop_apps[i].exec);
        StrCopy(apps[i].comment, sizeof(apps[i].comment), s_desktop_apps[i].comment);
    }

    // Above the taskbar, next to the "K" button
    const auto& fb = kos::gfx::GetInfo();
    const uint32_t w = kos::ui::AppMenuComponent::kWidth;
    const uint32_t h = kos::ui::TitleBarHeight() + 2u + kos::ui::AppMenuComponent::ContentHeightFor(count ? count : 1u);
    const uint32_t x = 4u;
    const uint32_t y = (fb.height > h + kTaskbarHeight + 4u) ? fb.height - kTaskbarHeight - 4u - h : 0u;
    const uint32_t menuWin = kos::ui::CreateWindowEx(x, y, w, h, kos::ui::theme::kSurface, "Applications",
                                                     kos::ui::WindowRole::Normal, kos::ui::WF_Closable);
    if (menuWin == 0) return;
    s_app_menu_win_id = menuWin;

    s_app_menu_component.SetAppList(apps, count);
    s_app_menu_component.BindWindow(menuWin);
    kos::ui::WindowRegistry::Instance().RegisterComponent(&s_app_menu_component, menuWin);
    (void)kos::ui::SetWindowComponent(menuWin, &s_app_menu_component);
    kos::ui::BringToFront(menuWin);
    kos::ui::SetFocusedWindow(menuWin);
}

static void ProcessAppMenuSelection() {
    if (s_app_menu_win_id == 0) return;
    const kos::ui::AppMenuComponent::DesktopAppEntry* selected = s_app_menu_component.GetSelectedApp();
    if (!selected || selected->name[0] == 0) return;
    DesktopAppEntry app{};
    bool found = false;
    for (uint32_t i = 0; i < s_desktop_app_count && !found; ++i) {
        if (StrEq(s_desktop_apps[i].name, selected->name) && StrEq(s_desktop_apps[i].exec, selected->exec)) {
            app = s_desktop_apps[i];
            found = true;
        }
    }
    CloseAppMenuWindow();            // first, so the new window keeps the focus
    if (found) (void)LaunchDesktopApp(app);
}

static void RegisterClockComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_clock_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_clock_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_clock_component);
}

static void RegisterProcessMonitorComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_process_monitor_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_process_monitor_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_process_monitor_component);
}

static void RegisterSystemHudComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_system_hud_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_system_hud_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_system_hud_component);
}

static void RegisterNeuralDockComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_neural_dock_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_neural_dock_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_neural_dock_component);
}

static void RegisterNetworkHudComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_network_hud_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_network_hud_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_network_hud_component);
}

static void RegisterMouseComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_mouse_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_mouse_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_mouse_component);
}

static void RegisterHardwareInfoComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_hardware_info_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_hardware_info_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_hardware_info_component);
}

static void RegisterDateTimeComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_datetime_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_datetime_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_datetime_component);
}

static void RegisterFileBrowserComponent(uint32_t windowId) {
    if (windowId == 0) return;
    kos::ui::WindowRegistry& reg = kos::ui::WindowRegistry::Instance();
    if (reg.GetComponent(windowId) != nullptr) return;
    s_file_browser_component.BindWindow(windowId);
    (void)reg.RegisterComponent(&s_file_browser_component, windowId);
    (void)kos::ui::SetWindowComponent(windowId, &s_file_browser_component);
}

static void CloseDesktopContextMenu() {
    kos_menu_close(&s_context_menu);
    s_context_kind = ContextKind::Desktop;
    kos::ui::SetDesktopMenuActive(false);
    kos::ui::RequestRedraw();
}

static void DesktopContextAction(int row, ContextKind kind) {
    if (kind == ContextKind::Power) {
        using namespace kos::kernel::power;
        if (row == 1 || row == 2) {
            if (!Confirmed(row == 1 ? Action::Restart : Action::PowerOff))
                kos::ui::RequestRedraw();
        }
        return;
    }
    if (kind == ContextKind::LogOut) {
        if (row == 1) BeginLogOut();
        return;
    }
    if (kind == ContextKind::Keyboard) {
        namespace kl = kos::drivers::keyboard::layout;
        if (row < 0 || (uint32_t)row >= kl::kCount) return;
        kl::Set((kl::Layout)row);
        const bool saved = kl::Save();
        kos::lib::serial_write("keyboard: layout ");
        kos::lib::serial_write(kl::Name(kl::Current()));
        kos::lib::serial_write(saved ? " (saved)\n" : " (not saved)\n");
        kos::ui::RequestRedraw();
        return;
    }
    if (kind != ContextKind::Desktop) return;
    switch (row) {
        case 0: WindowManager::SpawnTerminal(false); break;
        case 1:
            ShowDesktopWindow(s_file_browser_win_id, 360, 420, 0xFF0F1320u,
                              "File Browser", RegisterFileBrowserComponent);
            break;
        case 2: kos::ui::ide::Open(); break;
        case 3: ShowAppMenuWindow(); break;
        case 4:
        case 5:
            kos::ui::desktop_icons::Sort(row == 4 ? kos::ui::desktop_icons::SortKey::Name
                                                  : kos::ui::desktop_icons::SortKey::Type);
            SaveDesktopIconPositions();
            break;
    }
}

static void DrawDesktopContextMenu() {
    using kos::gfx::Compositor;
    namespace theme = kos::ui::theme;
    const auto& m = s_context_menu;
    const int h = m.row_height * m.rows;
    Compositor::FillRect(m.x, m.y, m.width, h, theme::kBorder);
    Compositor::FillRect(m.x + 1, m.y + 1, m.width - 2, h - 2, theme::kSurface);
    for (int i = 0; i < m.rows; ++i) {
        const int y = m.y + i * m.row_height;
        if (m.hover == i)
            Compositor::FillRect(m.x + 2, y + 2, m.width - 4, m.row_height - 4, theme::kTaskBtnFocused);
        const char* label = s_context_kind == ContextKind::Power ? kPowerLabels[i] :
            s_context_kind == ContextKind::PowerDenied ? kPowerDeniedLabels[i] :
            s_context_kind == ContextKind::LogOut ? kLogOutLabels[i] :
            s_context_kind == ContextKind::LogOutFailed ? kLogOutFailedLabels[i] :
            s_context_kind == ContextKind::Keyboard ? kKeyboardLabels[i] : kContextLabels[i];
        for (int j = 0; label[j]; ++j)
            Compositor::DrawGlyph8x8(m.x + 10 + j * 8, y + (m.row_height - 8) / 2,
                kos::gfx::kFont8x8Basic[label[j] - 32], theme::kTextPrimary, 0);
    }
}

// A confirmation for a session action, its top left corner near (x, y):
// restart and shut down (root only, as the taskbar's button) or log out.
static void OpenSessionMenu(kos::ui::AppMenuComponent::SessionAction action, int x, int y) {
    using Action = kos::ui::AppMenuComponent::SessionAction;
    const auto& fb = kos::gfx::GetInfo();
    const int bottom = (int)fb.height - (s_taskbar_enabled ? (int)kTaskbarHeight : 0);
    ContextKind kind = ContextKind::LogOut;
    int rows = 2, hover = 1;
    if (action == Action::Restart || action == Action::PowerOff) {
        const bool authorized = kos::kernel::power::IsAuthorized();
        kind = authorized ? ContextKind::Power : ContextKind::PowerDenied;
        rows = authorized ? 3 : 2;
        hover = authorized ? (action == Action::Restart ? 1 : 2) : 1;
    } else if (action != Action::LogOut) {
        return;
    }
    if (!kos_menu_open(&s_context_menu, x, y, 200, 22, rows, (int)fb.width, bottom)) return;
    s_context_kind = kind;
    s_context_menu.hover = hover;
    kos::ui::SetDesktopMenuActive(true);
    s_context_mouse_tick = s_context_keyboard_tick = true;
    kos::ui::RequestRedraw();
}

static bool DesktopContextInput(const kos::input::InputEvent& ev, bool bare_desktop) {
    using kos::input::EventType;
    if (s_login_active) return false;
    auto& m = s_context_menu;
    if (ev.type == EventType::KeyPress || ev.type == EventType::KeyRelease) {
        if (!m.open && !s_context_keyboard_tick) return false;
        s_context_keyboard_tick = true;
        if (m.open && ev.type == EventType::KeyPress) {
            const uint8_t key = ev.key_data.key_code;
            if (key == 27) CloseDesktopContextMenu();
            else if (key == '\n' || key == '\r') {
                const int item = m.hover;
                const auto kind = s_context_kind;
                CloseDesktopContextMenu();
                DesktopContextAction(item, kind);
            } else if (key == 0xF3 || key == 0xF4) {
                if (m.hover < 0) m.hover = key == 0xF3 ? m.rows - 1 : 0;
                else m.hover = (m.hover + m.rows + (key == 0xF3 ? -1 : 1)) % m.rows;
                kos::ui::RequestRedraw();
            }
        }
        return true;
    }
    const bool press = ev.type == EventType::MousePress;
    const bool release = ev.type == EventType::MouseRelease;
    if (!press && !release && ev.type != EventType::MouseMove) return false;
    const uint8_t button = ev.mouse_data.changed_button;
    const int x = ev.mouse_data.x, y = ev.mouse_data.y;
    if (s_context_left && !m.open) {
        if (release && button == 1u) {
            s_context_left = false;
            s_context_mouse_tick = true;
            return true;
        }
    }
    if (m.open) {
        s_context_mouse_tick = true;
        if (press && button == 2u) {
            const bool inside = kos_menu_item_at(&m, x, y) >= 0;
            CloseDesktopContextMenu();
            if (inside || !bare_desktop) return true;
            // Another right click on bare desktop moves the menu.
        } else {
            const int row = kos_menu_item_at(&m, x, y);
            if (ev.type == EventType::MouseMove) {
                if (m.hover != row) { m.hover = row; kos::ui::RequestRedraw(); }
            } else if (press && button == 1u) {
                s_context_left = true;
                if (row < 0) CloseDesktopContextMenu();
                else { m.pressed = m.hover = row; kos::ui::RequestRedraw(); }
            } else if (release && button == 1u && s_context_left) {
                s_context_left = false;
                const int item = kos_menu_release(&m, x, y);
                const auto kind = s_context_kind;
                CloseDesktopContextMenu();
                DesktopContextAction(item, kind);
            }
            return true;
        }
    }
    if (!bare_desktop || !press || button != 2u || (ev.mouse_data.buttons & 1u)) return false;
    const auto& fb = kos::gfx::GetInfo();
    const int max_y = (int)fb.height - (s_taskbar_enabled ? (int)kTaskbarHeight : 0);
    if (!kos_menu_open(&m, x, y, 176, 22, sizeof(kContextLabels) / sizeof(*kContextLabels),
                       (int)fb.width, max_y)) return false;
    CloseAppMenuWindow();
    kos::ui::SetDesktopMenuActive(true);
    s_context_mouse_tick = s_context_keyboard_tick = true;
    kos::ui::RequestRedraw();
    return true;
}

// Lines a terminal scrolls for each notch of the mouse wheel
static constexpr int32_t kWheelLines = 3;

static void DispatchQueuedInputEvents() {
    kos::input::InputEvent ev{};
    uint32_t processed = 0;
    const uint32_t kMaxPerTick = 128u;

    while (processed < kMaxPerTick && kos::input::InputEventQueue::Instance().Dequeue(ev)) {
        ++processed;
        // Whatever path the event takes below, its latency is recorded when
        // the desktop is done with it (CPU telemetry, #80): times only
        struct LatencyRecord {
            uint64_t queued;
            ~LatencyRecord() {
                const uint64_t now = kos::process::telemetry::NowUs();
                if (queued && now >= queued)
                    kos::process::telemetry::RecordInputLatency(
                        now - queued > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(now - queued));
            }
        } latency_record{ev.timestamp_us};

        uint32_t targetWindow = ev.target_window;
        // The wheel scrolls the window under the pointer, focused or not:
        // a terminal's scrollback here, anything else in its component
        if (ev.type == kos::input::EventType::MouseScroll) {
            if (s_login_active || kos::gfx::Terminal::ScrollbarCaptured()) continue;
            if (s_context_menu.open) continue;
            const auto bar_y = (int)kos::gfx::GetInfo().height - (int)kTaskbarHeight;
            if (s_taskbar_enabled && ev.scroll_data.y >= bar_y) continue;
            bool onTitle = false;
            uint32_t hit = 0;
            if (!kos::ui::HitTest(ev.scroll_data.x, ev.scroll_data.y, hit, onTitle) || !hit || onTitle) continue;
            if (kos::gfx::Terminal::ForWindow(hit) != kos::gfx::Terminal::kNone) {
                kos::gfx::Terminal::ScrollLines(hit, ev.scroll_data.dy * kWheelLines);
                continue;
            }
            kos::ui::IUIComponent* c = kos::ui::WindowRegistry::Instance().GetComponent(hit);
            if (c && c->OnInputEvent(ev)) (void)kos::ui::InvalidateWindow(hit);
            continue;
        }
        const bool pointer = ev.type == kos::input::EventType::MouseMove ||
            ev.type == kos::input::EventType::MousePress || ev.type == kos::input::EventType::MouseRelease;
        if (pointer) {
            if (kos::gfx::Terminal::ScrollbarCaptured()) continue;
            bool onTitle = false;
            uint32_t hitWindow = 0;
            const auto bar_y = (int)kos::gfx::GetInfo().height - (int)kTaskbarHeight;
            const bool over_taskbar = !s_login_active && s_taskbar_enabled && ev.mouse_data.y >= bar_y;
            const uint32_t capture = kos::ui::appgfx::MouseCapture();
            if (capture) targetWindow = capture;
            else if (!over_taskbar && kos::ui::HitTest(ev.mouse_data.x, ev.mouse_data.y, hitWindow, onTitle))
                targetWindow = hitWindow;
            if (DesktopContextInput(ev, !targetWindow && !over_taskbar)) continue;
            // Pointer events belong to the hit window or the capture, never
            // to a focused window behind bare desktop or the taskbar.
        } else {
            if (DesktopContextInput(ev, false)) continue;
            if (!targetWindow) targetWindow = kos::ui::GetFocusedWindow();
        }

        if (pointer && !s_login_active) {
            namespace icons = kos::ui::desktop_icons;
            using kos::input::EventType;
            // An icon pressed and not yet released: motion moves it, wherever
            // the pointer is, and the release drops it in the nearest cell
            if (icons::DragPending()) {
                const int32_t px = ev.mouse_data.x, py = ev.mouse_data.y;
                const bool up = (ev.type == EventType::MouseRelease && ev.mouse_data.changed_button == 1u) ||
                                (ev.type == EventType::MouseMove && !(ev.mouse_data.buttons & 1u));
                if (up) {
                    const bool was_dragging = icons::Dragging();
                    if (icons::EndDrag(px, py)) SaveDesktopIconPositions();
                    if (was_dragging) continue;
                } else if (ev.type == EventType::MouseMove && icons::DragMove(px, py)) {
                    s_icon_launch = -1;
                    continue;
                }
            }
            const bool bare = !targetWindow &&
                ev.mouse_data.y < (int)kos::gfx::GetInfo().height - (int)kTaskbarHeight;
            const int32_t icon = bare ? icons::HitTest(ev.mouse_data.x, ev.mouse_data.y) : -1;
            icons::Hover(icon);
            if (ev.type == EventType::MousePress && ev.mouse_data.changed_button == 1u) {
                if (icons::Press(icon, ServiceManager::UptimeMs())) s_icon_launch = icon;
                if (icon >= 0) icons::BeginDrag(icon, ev.mouse_data.x, ev.mouse_data.y);
            }
        }

        if (targetWindow == 0) {
            continue;
        }

        kos::ui::IUIComponent* component = kos::ui::WindowRegistry::Instance().GetComponent(targetWindow);
        if (!component) {
            continue;
        }

        bool handled = component->OnInputEvent(ev);
        // Plain pointer motion only matters if the component reacted to it;
        // otherwise every mouse move would force a full redraw.
        if (handled || ev.type == kos::input::EventType::MousePress ||
            ev.type == kos::input::EventType::MouseRelease) {
            (void)kos::ui::InvalidateWindow(targetWindow);
        }
    }
}

static bool TryReadBatteryPercent(uint8_t& outPct) {
    int32_t pct = kos::sys::get_battery_percent();
    if (pct < 0 || pct > 100) return false;
    outPct = static_cast<uint8_t>(pct);
    return true;
}

static void RenderLoginBackdrop() {
    const auto& fb = kos::gfx::GetInfo();
    if (fb.width == 0 || fb.height == 0) return;
    namespace theme = kos::ui::theme;
    kos::gfx::Compositor::FillGradientV(0, 0, fb.width, fb.height, theme::kLoginTop, theme::kLoginBottom);
    // A few faint stars in the upper part of the screen.
    for (uint32_t i = 0; i < 48; ++i) {
        uint32_t x = (i * 131u + 17u) % fb.width;
        uint32_t y = (i * 67u + 29u) % (fb.height > 2u ? fb.height / 2u : fb.height);
        kos::gfx::Compositor::FillRect(x, y, 1, 1, (i % 3u) ? 0xFF5B6B8Cu : 0xFF8FA3C8u);
    }
}

static void RenderDesktopBackdrop() {
    const auto& fb = kos::gfx::GetInfo();
    if (fb.width == 0 || fb.height == 0) return;
    kos::gfx::Compositor::FillGradientV(0, 0, fb.width, fb.height,
                                        kos::ui::theme::kDesktopTop, kos::ui::theme::kDesktopBottom);
}

// Debug status line (framebuffer/window/input stats) in the top-left corner.
static constexpr bool kShowDebugOverlay = false;

class LoginKeyboardHandler : public kos::drivers::keyboard::KeyboardEventHandler {
public:
    virtual void OnKeyDown(int8_t c) override {
        kos::ui::LoginScreen::OnKeyDown(c);
    }

    virtual void OnKeyUp(int8_t) override {}
};

static LoginKeyboardHandler s_login_handler;

static constexpr uint32_t kTaskbarSpawnBtnId = 0xFFFFFFFFu;
static constexpr uint32_t kTaskbarAppBtnId = 0xFFFFFFFDu;
static constexpr uint32_t kTaskbarKeyboardBtnId = 0xFFFFFFFEu;
// The keyboard button, at the right end of the taskbar: a keyboard and the
// layout's name. It opens the layout menu (restart and shut down are in the
// applications menu).
static constexpr uint32_t kKeyboardBtnW = 48;


static constexpr uint32_t kTaskbarPad = 4;
static constexpr uint32_t kTaskButtonW = 120;
static constexpr uint32_t kTaskButtonH = 18;

enum class TaskBtnStyle : uint8_t { Normal, Focused, Minimized, Launcher };

static void DrawTaskbarButton(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              const char* label, TaskBtnStyle style) {
    namespace theme = kos::ui::theme;
    uint32_t bg = theme::kTaskBtn;
    uint32_t fg = theme::kTextPrimary;
    if (style == TaskBtnStyle::Focused) bg = theme::kTaskBtnFocused;
    else if (style == TaskBtnStyle::Minimized) { bg = theme::kTaskBtnMinimized; fg = theme::kTextMuted; }
    else if (style == TaskBtnStyle::Launcher) fg = theme::kAccentHover;
    kos::gfx::Compositor::FillRect(x, y, w, h, bg);
    kos::gfx::Compositor::FillRect(x, y, w, 1, theme::kTaskbarEdge);
    if (style == TaskBtnStyle::Focused && h > 2) {
        kos::gfx::Compositor::FillRect(x + 2, y + h - 2, w > 4 ? w - 4 : w, 2, theme::kAccent);
    }
    if (!label) return;
    uint32_t len = 0;
    while (label[len]) ++len;
    const uint32_t maxChars = (w > 12) ? (w - 12) / 8 : 0;
    if (len > maxChars) len = maxChars;
    // Launcher glyphs are centered; window titles are left-aligned.
    const uint32_t tx = (style == TaskBtnStyle::Launcher) ? x + (w - len * 8) / 2 : x + 6;
    const uint32_t ty = y + (h > 8 ? (h - 8) / 2 : 0);
    for (uint32_t i = 0; i < len; ++i) {
        char ch = label[i]; if (ch < 32 || ch > 127) ch = '?';
        kos::gfx::Compositor::DrawGlyph8x8(tx + i * 8, ty, kos::gfx::kFont8x8Basic[ch - 32], fg, 0);
    }
}

// A small keyboard (16 x 9: a frame, two rows of keys and the space bar)
// and the layout's name
static void DrawKeyboardButton(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    namespace theme = kos::ui::theme;
    DrawTaskbarButton(x, y, w, h, nullptr, TaskBtnStyle::Launcher);
    const uint32_t ink = theme::kAccentHover;
    const uint32_t kx = x + 5, ky = y + (h > 9 ? (h - 9) / 2 : 0);
    kos::gfx::Compositor::FillRect(kx, ky, 16, 1, ink);
    kos::gfx::Compositor::FillRect(kx, ky + 8, 16, 1, ink);
    kos::gfx::Compositor::FillRect(kx, ky, 1, 9, ink);
    kos::gfx::Compositor::FillRect(kx + 15, ky, 1, 9, ink);
    for (uint32_t k = 0; k < 6; ++k) {
        kos::gfx::Compositor::FillRect(kx + 2 + k * 2, ky + 2, 1, 1, ink);
        kos::gfx::Compositor::FillRect(kx + 3 + k * 2, ky + 4, 1, 1, ink);
    }
    kos::gfx::Compositor::FillRect(kx + 4, ky + 6, 8, 1, ink);
    const char* name = kos::drivers::keyboard::layout::Name(kos::drivers::keyboard::layout::Current());
    const uint32_t ty = y + (h > 8 ? (h - 8) / 2 : 0);
    for (uint32_t i = 0; name[i] && i < 2; ++i)
        kos::gfx::Compositor::DrawGlyph8x8(kx + 21 + i * 8, ty, kos::gfx::kFont8x8Basic[name[i] - 32], ink, 0);
}

// Pixel art for the launcher buttons: one string per row, '#' = ink.
static void DrawPixels(uint32_t x, uint32_t y, const char* const* rows, uint32_t count, uint32_t ink) {
    for (uint32_t r = 0; r < count; ++r)
        for (uint32_t c = 0; rows[r][c]; ++c)
            if (rows[r][c] == '#') kos::gfx::Compositor::FillRect(x + c, y + r, 1, 1, ink);
}

// The applications (start) button: the KOs logo's cyan K on its black tile
static void DrawStartButton(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    static const char* const kK[] = {
        "###....###", "###...###.", "###..###..", "###.###...", "######....", "#####.....",
        "#####.....", "######....", "###.###...", "###..###..", "###...###.", "###....###",
    };
    constexpr uint32_t kLogoBlack = 0xFF111111u, kLogoCyan = 0xFF00C8FFu;
    DrawTaskbarButton(x, y, w, h, nullptr, TaskBtnStyle::Launcher);
    const uint32_t tile = h > 2 ? h - 2 : h;
    const uint32_t tx = x + (w > tile ? (w - tile) / 2 : 0), ty = y + 1;
    kos::gfx::Compositor::FillRect(tx, ty, tile, tile, kLogoBlack);
    DrawPixels(tx + (tile - 10) / 2, ty + (tile - 12) / 2, kK, 12, kLogoCyan);
}

// A small terminal window with a ">_" prompt, 14 x 12, corner at (ix, iy):
// the new-terminal button and the title bar of every terminal window.
static void DrawShellIcon(uint32_t ix, uint32_t iy) {
    namespace theme = kos::ui::theme;
    static const char* const kPrompt[] = { "##...", ".##..", "..##.", ".##..", "##..." };
    constexpr uint32_t iw = 14, ih = 12;
    kos::gfx::Compositor::FillRect(ix, iy, iw, ih, 0xFF94A3B8u);              // frame
    kos::gfx::Compositor::FillRect(ix + 1, iy + 3, iw - 2, ih - 4, 0xFF0B1220u); // screen
    kos::gfx::Compositor::FillRect(ix + 1, iy + 1, 2, 1, 0xFF0B1220u);       // title-bar dots
    kos::gfx::Compositor::FillRect(ix + 4, iy + 1, 2, 1, 0xFF0B1220u);
    DrawPixels(ix + 2, iy + 4, kPrompt, 5, theme::kAccentHover);
    kos::gfx::Compositor::FillRect(ix + 8, iy + 8, 4, 1, 0xFFF1F5F9u);       // cursor
}

// The new-terminal button
static void DrawShellButton(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    DrawTaskbarButton(x, y, w, h, nullptr, TaskBtnStyle::Launcher);
    DrawShellIcon(x + (w - 14) / 2, y + (h > 12 ? (h - 12) / 2 : 0));
}

// Which application a window belongs to, by its title: the name of its
// .desktop entry (whose picture the applications menu shows), or null.
static const char* AppForTitle(const char* title) {
    if (!title) return nullptr;
    // Windows whose title is not their menu name
    static const struct { const char* prefix; const char* app; } kAliases[] = {
        {"System Process Monitor", "Process Monitor"},
        {"System Hardware Info", "Hardware Info"},
        {"IDE", "IDE (C)"},
    };
    auto starts = [](const char* text, const char* prefix) {
        uint32_t i = 0;
        for (; prefix[i]; ++i) if (text[i] != prefix[i]) return false;
        return text[i] == 0 || text[i] == ' ' || text[i] == '-' || text[i] == ':';
    };
    for (const auto& a : kAliases)
        if (starts(title, a.prefix)) return a.app;
    return title;
}

// Title-bar icon: the shell's for terminals, else the application's own
static bool TitleIcon(uint32_t windowId, const char* title, uint32_t x, uint32_t y, bool draw) {
    if (kos::gfx::Terminal::ForWindow(windowId) != kos::gfx::Terminal::kNone) {
        if (draw) DrawShellIcon(x, y + 1);
        return true;
    }
    const char* app = AppForTitle(title);
    if (!app || !kos::ui::desktop_icons::Has(app)) return false;
    if (draw) (void)kos::ui::desktop_icons::DrawSmall(app, x, y, kos::ui::kTitleIconSize);
    return true;
}

struct TaskbarButtonGeom { uint32_t x,y,w,h; uint32_t winId; bool minimized; bool focused; };
static TaskbarButtonGeom s_taskButtons[16];
static uint32_t s_taskButtonCount = 0;

static void BuildTaskbarButtons() {
    s_taskButtonCount = 0;
    if (!s_taskbar_enabled) return;
    const auto& fb = kos::gfx::GetInfo();
    const uint32_t spawnW = 20;
    const uint32_t appW = 20;
    const uint32_t rebootW = kKeyboardBtnW;
    uint32_t x = kTaskbarPad + spawnW + 4 + appW + 4;
    uint32_t y = fb.height - kTaskbarHeight + (kTaskbarHeight - kTaskButtonH)/2;
    for (uint32_t i = 0; i < kos::ui::GetWindowCount() && s_taskButtonCount < 16; ++i) {
        uint32_t wid; kos::gfx::WindowDesc d; kos::ui::WindowState st; uint32_t fl;
        if (!kos::ui::GetWindowAt(i, wid, d, st, fl)) continue;
        if (wid == s_mouse_win_id || wid == s_clock_win_id || wid == s_system_hud_win_id ||
            wid == s_network_hud_win_id || wid == s_neural_win_id) continue;
        TaskbarButtonGeom& b = s_taskButtons[s_taskButtonCount++];
        b.w = kTaskButtonW;
        b.h = kTaskButtonH;
        b.winId = wid;
        b.minimized = (st == kos::ui::WindowState::Minimized);
        b.focused = (wid == kos::ui::GetFocusedWindow());
    }
    // Keep buttons in creation order (window ids are allocated incrementally) so
    // they don't shuffle under the cursor whenever the z-order changes.
    for (uint32_t i = 1; i < s_taskButtonCount; ++i) {
        TaskbarButtonGeom t = s_taskButtons[i];
        uint32_t j = i;
        while (j > 0 && s_taskButtons[j - 1].winId > t.winId) { s_taskButtons[j] = s_taskButtons[j - 1]; --j; }
        s_taskButtons[j] = t;
    }
    uint32_t visible = 0;
    for (; visible < s_taskButtonCount; ++visible) {
        if (x + kTaskButtonW + kTaskbarPad + rebootW + 4 > fb.width) break;
        s_taskButtons[visible].x = x;
        s_taskButtons[visible].y = y;
        x += kTaskButtonW + 4;
    }
    s_taskButtonCount = visible;
}

static uint32_t TaskbarHitTest(int mx, int my) {
    if (!s_taskbar_enabled) return 0;
    const auto& fb = kos::gfx::GetInfo();
    if ((uint32_t)my < fb.height - kTaskbarHeight) return 0;

    const uint32_t spawnX = kTaskbarPad;
    const uint32_t spawnY = fb.height - kTaskbarHeight + (kTaskbarHeight - kTaskButtonH)/2;
    const uint32_t spawnW = 20;
    const uint32_t spawnH = kTaskButtonH;
    if ((uint32_t)mx >= spawnX && (uint32_t)mx < spawnX + spawnW && (uint32_t)my >= spawnY && (uint32_t)my < spawnY + spawnH) {
        return kTaskbarSpawnBtnId;
    }

    const uint32_t appX = spawnX + spawnW + 4;
    const uint32_t appW = 20;
    if ((uint32_t)mx >= appX && (uint32_t)mx < appX + appW && (uint32_t)my >= spawnY && (uint32_t)my < spawnY + spawnH) {
        return kTaskbarAppBtnId;
    }

    const uint32_t kbdW = kKeyboardBtnW;
    const uint32_t kbdX = fb.width - kTaskbarPad - kbdW;
    const uint32_t kbdY = spawnY;
    if ((uint32_t)mx >= kbdX && (uint32_t)mx < kbdX + kbdW && (uint32_t)my >= kbdY && (uint32_t)my < kbdY + spawnH) {
        return kTaskbarKeyboardBtnId;
    }

    for (uint32_t i = 0; i < s_taskButtonCount; ++i) {
        const auto& b = s_taskButtons[i];
        if ((uint32_t)mx >= b.x && (uint32_t)mx < b.x + b.w && (uint32_t)my >= b.y && (uint32_t)my < b.y + b.h) {
            return b.winId;
        }
    }
    return 0;
}

static void RenderWindowContentsByZOrder() {
    uint32_t count = kos::ui::GetWindowCount();
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t wid = 0; kos::gfx::WindowDesc d; kos::ui::WindowState st; uint32_t fl = 0;
        if (!kos::ui::GetWindowAt(i, wid, d, st, fl)) continue;
        if (st == kos::ui::WindowState::Minimized) continue;

        const bool terminal = !s_login_active && kos::gfx::Terminal::ForWindow(wid) != kos::gfx::Terminal::kNone;
        kos::ui::RenderWindowFrame(wid, terminal ? kos::gfx::Terminal::kBodyOpacity : 255);

        // Global content validator: clip all window content to its client area.
        uint32_t cx = d.x + 1;
        uint32_t cy = d.y + ((fl & kos::ui::WF_Frameless) ? 1u : (kos::ui::TitleBarHeight() + 1u));
        uint32_t cw = (d.w > 2 ? d.w - 2 : 0);
        uint32_t ch = 0;
        if (fl & kos::ui::WF_Frameless) {
            ch = (d.h > 2 ? d.h - 2 : 0);
        } else {
            uint32_t chrome = kos::ui::TitleBarHeight() + 2;
            ch = (d.h > chrome ? d.h - chrome : 0);
        }
        kos::gfx::Compositor::SetClipRect(cx, cy, cw, ch);

        if (kos::ui::IUIComponent* component = kos::ui::WindowRegistry::Instance().GetComponent(wid)) {
            component->Render();
            (void)kos::ui::ConsumeWindowNeedsRedraw(wid);
            kos::gfx::Compositor::ClearClipRect();
            continue;
        }

        if (s_login_active && wid == s_login_win_id) {
            kos::ui::LoginScreen::Render();
            kos::gfx::Compositor::ClearClipRect();
            continue;
        }

        if (terminal) {
            kos::gfx::Terminal::RenderWindow(wid);
            kos::gfx::Compositor::ClearClipRect();
            continue;
        }

        kos::gfx::Compositor::ClearClipRect();
    }
}

// Windows may use the whole screen except the taskbar; the desktop widgets
// stay behind them (WindowRole::Desktop).
static void UpdateWorkArea() {
    const auto& fb = kos::gfx::GetInfo();
    uint32_t h = fb.height;
    if (s_taskbar_enabled && h > kTaskbarHeight) h -= kTaskbarHeight;
    kos::ui::SetWorkArea(0, 0, fb.width, h);
}

// Desktop widgets: one row of equal tiles along the top, from the left:
// network, CPU/memory, neural network, clock. Screens too narrow for four
// have no neural network tile, and those too narrow for three no network tile.
// The login window, over an empty desktop: at boot and after logging out.
static void OpenLoginWindow() {
    uint32_t w = kos::ui::LoginScreen::kWidth, h = kos::ui::LoginScreen::kHeight;
    s_login_win_id = kos::ui::CreateWindowEx(kos::ui::kAutoCoord, kos::ui::kAutoCoord, w, h, kos::ui::theme::kSurface, "Login",
                 kos::ui::WindowRole::Dialog, kos::ui::WF_Frameless, 0);
    if (!s_login_win_id) return;
    s_login_active = true;
    kos::ui::BringToFront(s_login_win_id);
    kos::ui::SetFocusedWindow(s_login_win_id);
    kos::ui::LoginScreen::Initialize(s_login_win_id);
    // Swap keyboard handler to capture login input - use global override for reliability
    ::kos::g_keyboard_handler_override = &s_login_handler;
    // Also try to set via driver if available
    if (::kos::g_keyboard_driver_ptr) {
        ::kos::g_keyboard_driver_ptr->SetHandler(&s_login_handler);
    }
}

// Removes a window and its component (no owner is asked)
static void ForgetWindow(uint32_t id) {
    kos::ui::WindowRegistry::Instance().UnregisterComponent(id);
    kos::ui::CloseWindow(id);
}

// Log out, step 1: every window is closed. Program windows and windows
// whose owner closes them are asked to, and get kLogOutWaitMs; the desktop
// widgets stay until the end. Terminals closed here stop their shells.
static void BeginLogOut() {
    if (s_login_active || s_logout_pending) return;
    CloseAppMenuWindow();
    uint32_t ids[64];
    uint32_t n = 0;
    const uint32_t count = kos::ui::GetWindowCount();
    for (uint32_t i = 0; i < count && n < sizeof(ids) / sizeof(*ids); ++i) {
        uint32_t id = 0, flags = 0;
        kos::gfx::WindowDesc d;
        kos::ui::WindowState state;
        if (kos::ui::GetWindowAt(i, id, d, state, flags) && id) ids[n++] = id;
    }
    for (uint32_t i = 0; i < n; ++i) {
        kos::gfx::WindowDesc d;
        if (!kos::ui::GetWindowDesc(ids[i], d)) continue;              // gone with its parent
        if (kos::ui::GetWindowRole(ids[i]) == kos::ui::WindowRole::Desktop) continue;
        kos::ui::IUIComponent* c = kos::ui::GetWindowComponent(ids[i]);
        if (kos::ui::appgfx::IsAppWindow(ids[i])) {
            if (c) (void)c->OnCloseRequested();                       // the program closes it
            continue;
        }
        if (c && c->OnCloseRequested() && kos::ui::GetWindowDesc(ids[i], d)) continue;
        ForgetWindow(ids[i]);
    }
    s_logout_pending = true;
    s_logout_deadline_ms = (uint32_t)ServiceManager::UptimeMs() + kLogOutWaitMs;
    kos::lib::serial_write("[WM] log out: windows closing\n");
    kos::ui::RequestRedraw();
}

// Log out, step 2, every tick: once only the widgets are left, back to the
// login window. A program that keeps its window past the wait cancels it.
static void ServiceLogOut() {
    if (!s_logout_pending) return;
    uint32_t left = 0;
    const uint32_t count = kos::ui::GetWindowCount();
    uint32_t ids[64];
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = 0, flags = 0;
        kos::gfx::WindowDesc d;
        kos::ui::WindowState state;
        if (!kos::ui::GetWindowAt(i, id, d, state, flags) || !id) continue;
        if (kos::ui::GetWindowRole(id) != kos::ui::WindowRole::Desktop) ++left;
        else if (n < sizeof(ids) / sizeof(*ids)) ids[n++] = id;
    }
    if (left) {
        if ((int32_t)((uint32_t)ServiceManager::UptimeMs() - s_logout_deadline_ms) < 0) return;
        s_logout_pending = false;
        kos::lib::serial_write("[WM] log out cancelled: a program did not close\n");
        const auto& fb = kos::gfx::GetInfo();
        if (kos_menu_open(&s_context_menu, ((int)fb.width - 200) / 2, ((int)fb.height - 44) / 2, 200, 22, 2,
                          (int)fb.width, (int)fb.height)) {
            s_context_kind = ContextKind::LogOutFailed;
            s_context_menu.hover = 1;
            kos::ui::SetDesktopMenuActive(true);
            s_context_mouse_tick = s_context_keyboard_tick = true;
        }
        kos::ui::RequestRedraw();
        return;
    }
    s_logout_pending = false;
    for (uint32_t i = 0; i < n; ++i) ForgetWindow(ids[i]);
    s_mouse_win_id = s_process_monitor_win_id = 0;
    s_clock_win_id = s_system_hud_win_id = s_network_hud_win_id = s_neural_win_id = 0;
    s_hardware_info_win_id = s_datetime_win_id = s_file_browser_win_id = 0;
    s_app_menu_win_id = 0;
    kos::ui::desktop_icons::Clear();
    s_desktop_app_count = 0;
    if (auto* users = GetUserService()) users->Logout();
    kos::lib::serial_write("[WM] logged out\n");
    OpenLoginWindow();
    kos::ui::RequestRedraw();
}

static void CreateDesktopWidgets() {
    static constexpr uint32_t kGap = 8u, kMinW = 256u, kMaxW = 416u, kMinH = 112u;
    const uint32_t width = kos::gfx::GetInfo().width;
    const uint32_t tiles = width >= 4u * kMinW + 5u * kGap ? 4u : width >= 3u * kMinW + 4u * kGap ? 3u : 2u;
    uint32_t w = (width - (tiles + 1u) * kGap) / tiles;
    if (w > kMaxW) w = kMaxW;
    // Several cores (one meter each) and a 3D device need more height.
    uint32_t h = kos::ui::SystemHudComponent::HeightFor(kos::arch::x86::smp::DetectedCount(),
        kos::drivers::gpu::virtio_gpu::VirtioGpuDriver::Passed3d());
    if (h < kMinH) h = kMinH;

    auto tile = [&](uint32_t& window, uint32_t fromRight, const char* title) {
        if (window != 0) return;
        window = kos::ui::CreateWindowEx(width - (fromRight + 1u) * (w + kGap), kGap, w, h,
                                         kos::ui::theme::kSurface, title,
                                         kos::ui::WindowRole::Desktop, kos::ui::WF_Frameless);
    };
    tile(s_clock_win_id, 0u, "Clock");
    if (tiles == 4u) tile(s_neural_win_id, 1u, "NeuralNet");
    tile(s_system_hud_win_id, tiles == 4u ? 2u : 1u, "SystemHUD");
    if (tiles >= 3u) tile(s_network_hud_win_id, tiles - 1u, "NetworkHUD");
}

static void CreatePostLoginWindows() {
    UpdateWorkArea();
    CreateDesktopWidgets();
    DiscoverDesktopApplications();   // the icons, which the windows leave free

    if (s_mouse_win_id == 0) {
        uint32_t w = 280, h = 56;
        s_mouse_win_id = kos::ui::CreateWindowEx(kos::ui::kAutoCoord, kos::ui::kAutoCoord, w, h, kos::ui::theme::kSurface, "Mouse",
                             kos::ui::WindowRole::Utility,
                             kos::ui::WF_Minimizable | kos::ui::WF_Closable);
        if (s_mouse_win_id) {
            kos::ui::BringToFront(s_mouse_win_id);
        }
    }

    // Desktop tile layout: Process Monitor on top, Hardware Info on bottom.
    // This avoids default overlap and keeps both panes visible at startup.
    const kos::gfx::Rect area = kos::ui::GetPlacementArea(0u);   // below the widgets, right of the icons
    const uint32_t pad = 8u;
    const uint32_t gap = 8u;
    uint32_t contentX = area.x + pad;
    uint32_t contentY = area.y;
    uint32_t contentW = (area.w > pad * 2u) ? (area.w - pad * 2u) : area.w;
    uint32_t contentH = (area.h > pad) ? (area.h - pad) : area.h;

    // Reserve a right column for File Browser on medium/large desktops to avoid overlap.
    uint32_t rightColW = 0u;
    if (contentW >= 920u && contentH >= 520u) {
        rightColW = (contentW >= 1180u) ? 360u : 320u;
        // Keep a minimum left working area for the process/hardware stack.
        if (rightColW + gap + 520u > contentW) {
            rightColW = (contentW > gap + 520u) ? (contentW - gap - 520u) : 0u;
        }
        if (rightColW < 260u) rightColW = 0u;
    }
    uint32_t leftColW = (rightColW > 0u && contentW > rightColW + gap) ? (contentW - rightColW - gap) : contentW;

    uint32_t hwH = (contentH > 380u) ? 220u : (contentH > 220u ? (contentH / 3u) : (contentH > 80u ? contentH - 80u : contentH));
    if (hwH < 96u) hwH = 96u;
    if (hwH + gap >= contentH) hwH = (contentH > gap + 64u) ? (contentH - gap - 64u) : contentH;
    uint32_t pmH = (contentH > hwH + gap) ? (contentH - hwH - gap) : 64u;
    if (pmH < 64u) pmH = 64u;

    uint32_t pmX = contentX;
    uint32_t pmY = contentY;
    uint32_t pmW = leftColW;

    uint32_t hwX = contentX;
    uint32_t hwY = contentY + pmH + gap;
    uint32_t hwW = leftColW;

    if (s_process_monitor_win_id == 0) {
        s_process_monitor_win_id = kos::ui::CreateWindowEx(pmX, pmY, pmW, pmH, kos::ui::theme::kSurface, "System Process Monitor",
                                 kos::ui::WindowRole::Normal,
                                 kos::ui::WF_Resizable | kos::ui::WF_Minimizable |
                                 kos::ui::WF_Maximizable | kos::ui::WF_Closable);
    } else {
        kos::ui::SetWindowPos(s_process_monitor_win_id, pmX, pmY);
        kos::ui::SetWindowSize(s_process_monitor_win_id, pmW, pmH);
    }

    if (s_hardware_info_win_id == 0) {
        s_hardware_info_win_id = kos::ui::CreateWindowEx(
            hwX,
            hwY,
            hwW,
            hwH,
            0xFF0F1420u,
            "System Hardware Info",
            kos::ui::WindowRole::Normal,
            kos::ui::WF_Resizable | kos::ui::WF_Minimizable | kos::ui::WF_Maximizable | kos::ui::WF_Closable);
    } else {
        kos::ui::SetWindowPos(s_hardware_info_win_id, hwX, hwY);
        kos::ui::SetWindowSize(s_hardware_info_win_id, hwW, hwH);
    }

    // File Browser window: dedicated right column on larger desktops; floating otherwise.
    uint32_t fbX = kos::ui::kAutoCoord;
    uint32_t fbY = kos::ui::kAutoCoord;
    uint32_t fbW = 360u;
    uint32_t fbH = 280u;
    if (rightColW > 0u) {
        fbX = contentX + leftColW + gap;
        fbY = contentY;
        fbW = rightColW;
        fbH = contentH;
    }

    if (s_file_browser_win_id == 0) {
        s_file_browser_win_id = kos::ui::CreateWindowEx(
            fbX, fbY, fbW, fbH,
            0xFF0F1320u,
            "File Browser",
            kos::ui::WindowRole::Normal,
            kos::ui::WF_Resizable | kos::ui::WF_Minimizable |
            kos::ui::WF_Maximizable | kos::ui::WF_Closable);
    } else if (rightColW > 0u) {
        kos::ui::SetWindowPos(s_file_browser_win_id, fbX, fbY);
        kos::ui::SetWindowSize(s_file_browser_win_id, fbW, fbH);
    }

    // Startup policy: process monitor is the main window and fills the space
    // below the widgets (maximized it would hide them), the rest of desktop
    // panes start minimized.
    if (s_process_monitor_win_id) {
        kos::ui::WindowState st = kos::ui::GetWindowState(s_process_monitor_win_id);
        if (st == kos::ui::WindowState::Minimized) {
            kos::ui::RestoreWindow(s_process_monitor_win_id);
            st = kos::ui::GetWindowState(s_process_monitor_win_id);
        }
        if (st == kos::ui::WindowState::Maximized) {
            kos::ui::ToggleMaximize(s_process_monitor_win_id);
        }
        kos::ui::SetWindowPos(s_process_monitor_win_id, contentX, contentY);
        kos::ui::SetWindowSize(s_process_monitor_win_id, contentW, contentH);
        kos::ui::BringToFront(s_process_monitor_win_id);
        kos::ui::SetFocusedWindow(s_process_monitor_win_id);
    }

    if (s_hardware_info_win_id &&
        kos::ui::GetWindowState(s_hardware_info_win_id) != kos::ui::WindowState::Minimized) {
        kos::ui::MinimizeWindow(s_hardware_info_win_id);
    }
    if (s_file_browser_win_id &&
        kos::ui::GetWindowState(s_file_browser_win_id) != kos::ui::WindowState::Minimized) {
        kos::ui::MinimizeWindow(s_file_browser_win_id);
    }
    if (s_mouse_win_id &&
        kos::ui::GetWindowState(s_mouse_win_id) != kos::ui::WindowState::Minimized) {
        kos::ui::MinimizeWindow(s_mouse_win_id);
    }

    RegisterProcessMonitorComponent(s_process_monitor_win_id);
    RegisterMouseComponent(s_mouse_win_id);
    RegisterClockComponent(s_clock_win_id);
    RegisterSystemHudComponent(s_system_hud_win_id);
    RegisterNetworkHudComponent(s_network_hud_win_id);
    RegisterNeuralDockComponent(s_neural_win_id);
    RegisterHardwareInfoComponent(s_hardware_info_win_id);
    RegisterFileBrowserComponent(s_file_browser_win_id);

    LaunchAutostartDesktopApplications();
}

uint32_t WindowManager::SpawnTerminal(bool startMinimized) {
    if (!kos::gfx::IsAvailable()) return 0;
    // Terminal geometry: 80x25 cells of 8x16 (tall font) + chrome
    uint32_t termW = 80 * 8 + 16; // padding
    uint32_t termH = 25 * 16 + 18 + kos::gfx::Terminal::kTabBarHeight + 8; // title + tabs + padding
    char title[32];
    // First window is "Shell", subsequent are "Shell N"
    if (s_terminal_counter <= 1) {
        title[0]='S'; title[1]='h'; title[2]='e'; title[3]='l'; title[4]='l'; title[5]=0;
    } else {
        // Simple decimal append
        const char base[] = "Shell ";
        int bi=0; while (base[bi]) { title[bi]=base[bi]; ++bi; }
        uint32_t n = s_terminal_counter;
        // convert n to decimal
        char rev[10]; int ri=0; if (n==0){ rev[ri++]='0'; }
        while(n && ri<10){ rev[ri++] = char('0' + (n%10)); n/=10; }
        while(ri){ title[bi++] = rev[--ri]; }
        title[bi]=0;
    }
    uint32_t newId = kos::ui::CreateWindow(kos::ui::kAutoCoord, kos::ui::kAutoCoord, termW, termH, 0xFF0E131Bu, title);
    if (!newId) return 0;

    // Each terminal window has its own text buffer and its own shell; the
    // others stay open until the user closes them.
    const int32_t term = kos::gfx::Terminal::Create(newId, 80, 25, true);
    if (term == kos::gfx::Terminal::kNone) {
        kos::ui::CloseWindow(newId);
        return 0;
    }
    uint32_t prevFocus = kos::ui::GetFocusedWindow();
    if (!startMinimized) {
        kos::ui::BringToFront(newId);
        kos::ui::SetFocusedWindow(newId);
    }
    // Boot messages buffered before the first terminal are not shown.
    kos::console::TTY::DiscardPreinitBuffer();
    if (!kos::console::ThreadedShellAPI::SpawnShellForTerminal(term)) {
        kos::gfx::Terminal::Destroy(term);
        kos::ui::CloseWindow(newId);
        return 0;
    }
    if (startMinimized) {
        kos::ui::MinimizeWindow(newId);
        if (prevFocus) {
            kos::ui::SetFocusedWindow(prevFocus);
        }
    }
    ++s_terminal_counter;
    return newId;
}

void WindowManager::SetMousePollMode(uint8_t mode) {
    if (mode > 2) mode = 2;
    s_mouse_poll_mode = mode;
}

bool WindowManager::Start() {
    if (!kos::gfx::IsAvailable()) {
        kos::console::Logger::Log("WindowManager: framebuffer not available; disabled");
        return false;
    }
    // Direct LFB smoke test before compositor init. If this pattern is visible,
    // framebuffer writes reach the host and the issue is in higher layers.
    {
        kos::console::Logger::Log("WindowManager: direct framebuffer smoke test");
        const auto& fb = kos::gfx::GetInfo();
        kos::gfx::Clear32(0xFF202020u);
        const uint32_t diag = (fb.width < fb.height) ? fb.width : fb.height;
        for (uint32_t i = 0; i < diag; ++i) {
            kos::gfx::PutPixel32(i, i, 0xFFFF00FFu); // magenta diagonal
            kos::gfx::PutPixel32(fb.width - 1u - i, i, 0xFF00FFFFu); // cyan diagonal
        }
        for (uint32_t x = 0; x < fb.width; ++x) {
            kos::gfx::PutPixel32(x, 0, 0xFFFFFF00u);
            if (fb.height > 1) kos::gfx::PutPixel32(x, fb.height - 1u, 0xFFFFFF00u);
        }
        kos::console::Logger::Log("WindowManager: direct framebuffer smoke done");
    }
    if (!kos::gfx::Compositor::Initialize()) {
        kos::console::Logger::Log("WindowManager: compositor init failed");
        return false;
    }
    kos::console::Logger::Log("WindowManager: compositor ready");
    kos::console::Logger::LogKV("WindowManager: render backend", kos::gfx::Compositor::BackendName());
    // Suppress further log writes to TTY now; we'll unmute later in Tick() so
    // ServiceManager's status lines don't clobber the initial prompt.
    kos::console::Logger::MuteTTY(true);
    // Input subsystem was initialized earlier at BootStage::InputInit
    kos::ui::Init();
    kos::ui::SetTitleIconProvider(TitleIcon);
    // Define desktop work area (reserve bottom strip for taskbar/panel).
    UpdateWorkArea();
    // Create a login window first, before any terminal. This is blocking.
    OpenLoginWindow();
    // Desktop windows are created only after successful login.
    s_mouse_win_id = 0;
    s_process_monitor_win_id = 0;
    s_clock_win_id = 0;
    s_system_hud_win_id = 0;
    s_network_hud_win_id = 0;
    s_neural_win_id = 0;
    s_hardware_info_win_id = 0;
    s_datetime_win_id = 0;
    s_file_browser_win_id = 0;

    // Draw an initial frame immediately so the window is visible even before the service ticker runs
    const uint32_t wallpaper = kos::ui::theme::kDesktopBottom;
    kos::gfx::Compositor::BeginFrame(wallpaper);
    if (s_login_active) RenderLoginBackdrop(); else RenderDesktopBackdrop();
    // Frame + content per window, strictly back to front.
    RenderWindowContentsByZOrder();
    
    // *** STARTUP TEST: Write to serial to confirm it's working ***
    static bool startup_logged = false;
    if (!startup_logged) {
        kos::lib::serial_init();
        kos::lib::serial_write("\n[WM] Window manager initialized\n");
        startup_logged = true;
    }
    
    // DEBUG OVERLAY (early): show fb + window stats if no windows visible
    if (kShowDebugOverlay && !s_login_active) {
        const auto& fbinfo = kos::gfx::GetInfo();
        uint32_t winCount = kos::ui::GetWindowCount();
        bool term = kos::gfx::Terminal::IsActive();
        char buf[160];
        int bi=0; auto put=[&](char c){ if(bi<159) buf[bi++]=c; };
        auto writeStr=[&](const char* s){ while(*s) put(*s++); };
        auto writeDec=[&](uint32_t v){ char tmp[16]; int n=0; if(v==0){tmp[n++]='0';} else { char r[16]; int ri=0; while(v&&ri<16){ r[ri++]=char('0'+(v%10)); v/=10;} while(ri) tmp[n++]=r[--ri]; } for(int i=0;i<n;++i) put(tmp[i]); };
        writeStr("FB "); writeDec(fbinfo.width); put('x'); writeDec(fbinfo.height); put(' '); writeDec(fbinfo.bpp); writeStr("bpp  win:"); writeDec(winCount); writeStr(" term:"); writeStr(term?"Y":"N"); buf[bi]=0;
        // Draw line at top-left
        for (int i=0; buf[i]; ++i) {
            char ch = buf[i]; if (ch < 32 || ch > 127) ch='?';
            const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
            kos::gfx::Compositor::DrawGlyph8x8(4 + i*8, 4, glyph, 0xFFFFFFFFu, wallpaper);
        }
        // Second line: input sources (kbd/mouse) and brief key indicator
        char buf2[160]; bi=0;
        auto writeStr2 = [&](const char* s){ while(*s) buf2[bi++]=*s++; };
        auto writeSrc=[&](const char* label, uint8_t src){ writeStr2(label); writeStr2(":"); if(src==1) writeStr2("IRQ"); else if(src==2) writeStr2("POLL"); else writeStr2("-"); writeStr2("  "); };
        writeSrc("kbd", ::kos::g_kbd_input_source);
        writeSrc("mouse", ::kos::g_mouse_input_source);
        // Update keyboard event flash
        if (::kos::g_kbd_events != s_prev_kbd_ev) { s_kbd_evt_flash = 15; s_prev_kbd_ev = ::kos::g_kbd_events; }
        else if (s_kbd_evt_flash > 0) { --s_kbd_evt_flash; }
        if (s_kbd_evt_flash > 0) { writeStr2("[KEY]"); }
        buf2[bi]=0;
        for (int i=0; buf2[i]; ++i) {
            char ch = buf2[i]; if (ch < 32 || ch > 127) ch='?';
            const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
            kos::gfx::Compositor::DrawGlyph8x8(4 + i*8, 14, glyph, 0xFFFFFFFFu, wallpaper);
        }
    }
    kos::gfx::Compositor::EndFrame();
    return true;
}

// ---------------------------------------------------------------------------
// Redraw-on-change. Composing a frame means repainting the whole desktop on
// the CPU, so it is only done when something visible may have changed:
//   - a redraw was requested (kos::ui::RequestRedraw) or a window is invalid
//   - window list/geometry/state/z-order/focus changed (scene signature)
//   - terminal content changed
//   - keyboard input, mouse buttons, or pointer motion that is visible
//     (software cursor, dragging, or the Mouse diagnostics window)
//   - the wall-clock second changed (clock, login date, HUD/process data)
// ---------------------------------------------------------------------------
static uint32_t SceneSignature() {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    const uint32_t count = kos::ui::GetWindowCount();
    mix(count);
    mix(kos::ui::GetFocusedWindow());
    mix(s_login_active ? 1u : 0u);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t wid = 0; kos::gfx::WindowDesc d; kos::ui::WindowState st; uint32_t fl = 0;
        if (!kos::ui::GetWindowAt(i, wid, d, st, fl)) continue;
        mix(wid); mix(d.x); mix(d.y); mix(d.w); mix(d.h);
        mix((uint32_t)st); mix(fl); mix((uint32_t)d.title);
    }
    return h;
}

static bool NeedsRedraw(int mx, int my, uint8_t mb) {
    static bool s_first = true;
    static uint32_t s_sig = 0, s_term = 0, s_kbd = 0;
    static uint8_t s_second = 0xFFu;
    static int s_mx = -1, s_my = -1;
    static uint8_t s_mb = 0;

    bool redraw = s_first;
    s_first = false;

    if (kos::ui::ConsumeRedrawRequest()) redraw = true;

    const uint32_t sig = SceneSignature();
    if (sig != s_sig) { s_sig = sig; redraw = true; }

    for (uint32_t i = 0; i < kos::ui::GetWindowCount() && !redraw; ++i) {
        uint32_t wid = 0; kos::gfx::WindowDesc d; kos::ui::WindowState st; uint32_t fl = 0;
        if (kos::ui::GetWindowAt(i, wid, d, st, fl) && kos::ui::WindowNeedsRedraw(wid)) redraw = true;
    }

    const uint32_t term = kos::gfx::Terminal::ContentVersion();
    if (term != s_term) { s_term = term; redraw = true; }

    const uint32_t kbd = ::kos::g_kbd_events;
    if (kbd != s_kbd) { s_kbd = kbd; redraw = true; }

    if (mb != s_mb) { s_mb = mb; redraw = true; }
    if (mx != s_mx || my != s_my) {
        s_mx = mx; s_my = my;
        const bool swCursor = !kos::gfx::gpu::HardwareCursorActive();
        const bool mouseWinShown = s_mouse_win_id &&
            kos::ui::GetWindowState(s_mouse_win_id) != kos::ui::WindowState::Minimized;
        if (swCursor || mb != 0 || mouseWinShown) redraw = true;
    }

    uint16_t year = 0; uint8_t month = 0, day = 0, hour = 0, minute = 0, second = 0;
    kos::sys::get_datetime(&year, &month, &day, &hour, &minute, &second);
    if (second != s_second) { s_second = second; redraw = true; }

    return redraw;
}

// One step of the neural network's pulses: only its tile is drawn again, over
// the last frame. A whole desktop frame ten times a second would take the CPU
// the network is there to save. Not while anything is over the tile: it is
// then up to date at the next whole frame, once a second.
static void StepNeuralDock(int mx, int my) {
    kos::gfx::WindowDesc d;
    if (s_login_active || !s_neural_win_id || !kos::ui::GetWindowDesc(s_neural_win_id, d)) return;
    if (!s_neural_dock_component.WantsFrame(kos::process::telemetry::NowUs())) return;
    if (s_context_menu.open || kos::ui::IsWindowOverlapped(s_neural_win_id)) return;
    constexpr int kCursor = 32;             // larger than any software cursor
    if (!kos::gfx::gpu::HardwareCursorActive() &&
        mx + kCursor > (int)d.x && mx - kCursor < (int)(d.x + d.w) &&
        my + kCursor > (int)d.y && my - kCursor < (int)(d.y + d.h)) return;
    s_neural_dock_component.Render();
    kos::gfx::Compositor::EndFrame();
}

void WindowManager::Tick() {
    // Poll E1000 for received packets
    e1000_rx_poll();
    
    if (!kos::gfx::IsAvailable()) return;
    // Keep work area in sync with current resolution/panel reservation.
    UpdateWorkArea();
    // Kernel log lines stay out of the GUI terminal (it belongs to the shell);
    // they still reach the serial port and the journal.
    int mx, my; uint8_t mb; kos::ui::GetMouseState(mx, my, mb);
    // Ensure focus exists: prefer login when active, else terminal
    if (kos::ui::GetFocusedWindow() == 0) {
        if (s_login_active && s_login_win_id) kos::ui::SetFocusedWindow(s_login_win_id);
        else if (kos::gfx::Terminal::IsActive()) kos::ui::SetFocusedWindow(kos::gfx::Terminal::GetWindowId());
    }
    bool left = (mb & 1u) != 0;
    static bool s_prev_left = false;
    s_context_mouse_tick = s_context_menu.open || s_context_left;
    s_context_keyboard_tick = s_context_menu.open;
#ifdef KOS_NATIVE_QUEUE_DESKTOP_TEST
    if (!s_login_active && kos::gfx::Terminal::IsActive()) {
        // The shared probe image also serves unrelated tests. Admission
        // requires a marker injected only into this scenario's scratch disk.
        static bool checked = false, enabled = false;
        if (!checked) {
            checked = true;
            uint8_t bytes[9]{};
            const int32_t n = kos::fs::g_fs_ptr ? kos::fs::g_fs_ptr->ReadFile(
                reinterpret_cast<const int8_t*>("/etc/GPUQ302.TST"), bytes, sizeof(bytes)) : -1;
            constexpr char token[] = "QUEUE302";
            enabled = n == sizeof(token)-1;
            for (unsigned i=0; enabled && i<sizeof(token)-1; ++i)
                enabled = bytes[i] == static_cast<uint8_t>(token[i]);
        }
        if (enabled) {
            static kos::tests::queue_desktop::Probe probe;
            probe.Step(kos::process::telemetry::NowUs()/1000u, kos::ui::GetWindowCount(),
                       ::kos::g_kbd_events, kos::gfx::Terminal::ContentVersion());
        }
    }
#endif
    // Process a visible menu before snapshot-based window dragging/taskbar
    // clicks so a consumed click cannot also activate something underneath.
    DispatchQueuedInputEvents();
    if (!left) s_context_left = false;
    uint32_t scrollbarWindow = 0;
    const bool terminalPointer = !s_login_active && !s_context_mouse_tick &&
        !kos::ui::appgfx::MouseCapture() &&
        (!s_taskbar_enabled || my < static_cast<int>(kos::gfx::GetInfo().height) - static_cast<int>(kTaskbarHeight));
    if (terminalPointer) {
        kos::ui::HitRegion region{};
        uint32_t hit = 0;
        if (kos::ui::HitTestDetailed(mx, my, hit, region) && region == kos::ui::HitRegion::Client)
            scrollbarWindow = hit;
    }
    const bool scrollbarGesture = kos::gfx::Terminal::UpdateScrollbar(
        scrollbarWindow, mx, my, left, scrollbarWindow && left && !s_prev_left);

    static bool tabGesture = false;
    if (!left) tabGesture = false;
    if (scrollbarWindow && left && !s_prev_left && !scrollbarGesture) {
        using Terminal = kos::gfx::Terminal;
        bool close = false;
        const int32_t tab = Terminal::TabAt(scrollbarWindow, mx, my, close);
        if (tab != Terminal::kNone) {
            tabGesture = true;
            kos::ui::BringToFront(scrollbarWindow);
            kos::ui::SetFocusedWindow(scrollbarWindow);
            if (tab == Terminal::kNewTab) {
                const auto added = Terminal::Create(scrollbarWindow, 80, 25, true);
                if (added != Terminal::kNone) {
                    if (kos::console::ThreadedShellAPI::SpawnShellForTerminal(added)) Terminal::SelectTab(added);
                    else Terminal::Destroy(added);
                }
            } else if (tab >= 0) {
                if (close) kos::console::ThreadedShellAPI::StopShellForTerminal(tab);
                else Terminal::SelectTab(tab);
            }
            kos::ui::RequestRedraw();
        }
    }

    // Blocking login mode: no desktop interaction until auth succeeds.
    if (s_login_active) {
        // Re-assert only when needed: BringToFront marks the window dirty,
        // which would otherwise force a full redraw every tick.
        if (s_login_win_id && kos::ui::GetFocusedWindow() != s_login_win_id) {
            kos::ui::BringToFront(s_login_win_id);
            kos::ui::SetFocusedWindow(s_login_win_id);
        }
        if (left && !s_prev_left) {
            kos::ui::LoginScreen::OnPointerDown(mx, my);
        }
    } else if (!s_context_mouse_tick && !scrollbarGesture && !tabGesture) {
        // Taskbar gets first dibs on clicks; otherwise defer to UI interactions.
        // Only react on the press edge: acting while the button is held would
        // toggle restore/minimize every frame. A press that started on the
        // taskbar is not forwarded to the windows underneath until release.
        static bool s_press_on_taskbar = false;
        if (!left) s_press_on_taskbar = false;
        uint32_t tbWin = (left && !s_prev_left) ? TaskbarHitTest(mx, my) : 0;
        if (tbWin) s_press_on_taskbar = true;
        if (s_press_on_taskbar && !tbWin) {
            // Button still held after a taskbar press: swallow.
        } else if (tbWin) {
            if (tbWin == kTaskbarSpawnBtnId) {
                WindowManager::SpawnTerminal();
            } else if (tbWin == kTaskbarAppBtnId) {
                ShowAppMenuWindow();
            } else if (tbWin == kTaskbarKeyboardBtnId) {
                namespace kl = kos::drivers::keyboard::layout;
                const auto& fb = kos::gfx::GetInfo();
                if (kos_menu_open(&s_context_menu, mx, my, 200, 22, (int)kl::kCount,
                                  fb.width, fb.height - kTaskbarHeight)) {
                    s_context_kind = ContextKind::Keyboard;
                    s_context_menu.hover = (int)kl::Current();
                    CloseAppMenuWindow();
                    kos::ui::SetDesktopMenuActive(true);
                    s_context_mouse_tick = s_context_keyboard_tick = true;
                    kos::ui::RequestRedraw();
                }
            } else {
                if (kos::ui::GetWindowState(tbWin) == kos::ui::WindowState::Minimized) {
                    kos::ui::RestoreWindow(tbWin);
                    kos::ui::BringToFront(tbWin);
                    kos::ui::SetFocusedWindow(tbWin);
                } else {
                    // Only the window in front is minimized; one that has the
                    // keyboard but is behind another comes to the front.
                    if (kos::ui::GetFocusedWindow() == tbWin && kos::ui::IsFrontWindow(tbWin)) {
                        kos::ui::MinimizeWindow(tbWin);
                    } else {
                        kos::ui::BringToFront(tbWin);
                        kos::ui::SetFocusedWindow(tbWin);
                    }
                }
            }
        } else {
            kos::ui::UpdateInteractions();
        }
    }

    // A traceroute asked for its map window.
    if (!s_login_active) kos::ui::routemap::Service();
    // `logo32` asked for the logo window
    if (!s_login_active) kos::ui::logowin::Service();
    // The IDE: finished builds, programs to start, its window closed
    if (!s_login_active) kos::ui::ide::Service();
    // Windows opened by programs through <kos/gfx.h>
    if (!s_login_active) kos::ui::appgfx::Service(s_context_keyboard_tick);
    // 3D contexts of programs that were killed
    kos::drivers::gpu::gfx3d_device::Service();
    // Terminal windows closed by the user: stop their shell, free the buffer.
    for (int32_t t = 0; t < kos::gfx::Terminal::kMaxTerminals; ++t) {
        const uint32_t w = kos::gfx::Terminal::WindowOf(t);
        kos::gfx::WindowDesc d;
        if (w && !kos::ui::GetWindowDesc(w, d)) {
            kos::console::ThreadedShellAPI::StopShellForTerminal(t);
        }
    }
    
    kos::console::ThreadedShellAPI::ReapClosedTerminals();

    // App menu: an app was chosen, Esc, or a click elsewhere closes it
    if (s_app_menu_component.IsSelectionPending()) {
        s_app_menu_component.ClearSelectionPending();
        ProcessAppMenuSelection();
    }
    {
        const auto action = s_app_menu_component.TakeSessionAction();
        if (action != kos::ui::AppMenuComponent::SessionAction::None && s_app_menu_win_id) {
            int32_t bx = 4, by = 0;
            uint32_t bw = 0, bh = 0;
            (void)s_app_menu_component.SessionButtonRect(action, bx, by, bw, bh);
            CloseAppMenuWindow();
            // Above the button (the menu clamps it to the screen)
            const int rows = action == kos::ui::AppMenuComponent::SessionAction::LogOut ? 2 : 3;
            OpenSessionMenu(action, bx, by - rows * 22 - 2);
        }
    }
    ServiceLogOut();
    if (s_app_menu_component.IsClosePending()) {
        s_app_menu_component.ClearClosePending();
        CloseAppMenuWindow();
    }
    if (s_app_menu_win_id) {
        kos::gfx::WindowDesc d;
        if (!kos::ui::GetWindowDesc(s_app_menu_win_id, d)) {          // closed with its X
            kos::ui::WindowRegistry::Instance().UnregisterComponent(s_app_menu_win_id);
            s_app_menu_win_id = 0;
        } else if (kos::ui::GetFocusedWindow() != s_app_menu_win_id && !s_prev_left) {
            CloseAppMenuWindow();
        }
    }

    // A double-clicked icon starts its program once the button is up: before,
    // the same press would also act on the new window.
    if (s_icon_launch >= 0 && !left) {
        const DesktopAppEntry app = s_desktop_apps[s_icon_launch];
        s_icon_launch = -1;
        (void)LaunchDesktopApp(app);
    }

    s_prev_left = left;
    // Ensure login keyboard handler stays active while login is shown
    // Set handler EVERY tick to ensure it stays correct even if something else changes it
    if (s_login_active) {
        // Always set the global override - this is the most reliable method
        ::kos::g_keyboard_handler_override = &s_login_handler;
        if (::kos::g_keyboard_driver_ptr) {
            ::kos::g_keyboard_driver_ptr->SetHandler(&s_login_handler);
        }
    }
    // Consume a few UI events for diagnostics (kept lightweight to avoid spam)
    {
        kos::ui::UIEvent ev; int processed = 0; const int kMaxPerTick = 4;
        while (processed < kMaxPerTick && kos::ui::PollEvent(ev)) {
            ++processed;
            switch (ev.type) {
                case kos::ui::UIEventType::WindowClosed:
                    kos::console::Logger::Log("UI: window closed");
                    break;
                case kos::ui::UIEventType::WindowMinimized:
                    kos::console::Logger::Log("UI: window minimized");
                    break;
                case kos::ui::UIEventType::WindowRestored:
                    kos::console::Logger::Log("UI: window restored");
                    break;
                case kos::ui::UIEventType::WindowMaximized:
                    kos::console::Logger::Log("UI: window maximized");
                    break;
                case kos::ui::UIEventType::WindowFocused:
                case kos::ui::UIEventType::WindowMoved:
                case kos::ui::UIEventType::WindowResized:
                default:
                    // Skip verbose logs for frequent events
                    break;
            }
        }
    }
    // Poll mouse as a fallback only. Avoid mixing IRQ + poll streams because that can desync pointer motion.
    static uint32_t s_no_pkt_ticks = 0;
    static bool s_notified_no_irq = false;
    static bool s_seen_irq_mouse = false;
    static uint32_t s_ticks_since_irq = 0;
    if (::kos::g_mouse_driver_ptr) {
        if (::kos::g_mouse_input_source == 1) {
            s_seen_irq_mouse = true;
            s_ticks_since_irq = 0;
        } else if (s_ticks_since_irq < 0xFFFFFFFFu) {
            ++s_ticks_since_irq;
        }

        bool needPoll = false;
        if (s_mouse_poll_mode == 2) {
            // Always mode: use poll until IRQ is seen, then only if IRQ has been silent for a while.
            needPoll = (!s_seen_irq_mouse) || (s_ticks_since_irq > 8);
        } else if (s_mouse_poll_mode == 1) {
            // Compatibility mode: poll only until IRQ is seen.
            needPoll = !s_seen_irq_mouse;
        } else {
            // Never mode
            needPoll = false;
        }

        if (needPoll) {
            for (int i = 0; i < 16; ++i) {
                uint32_t before = drivers::mouse::g_mouse_packets;
                ::kos::g_mouse_driver_ptr->PollOnce();
                auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
                uint8_t status = ps2.ReadStatus();
                if ((status & 0x01) == 0 || (status & 0x20) == 0) {
                    break;
                }
                if (drivers::mouse::g_mouse_packets != before) {
                    break;
                }
            }
        }
        if (drivers::mouse::g_mouse_packets == 0) {
            if (!s_notified_no_irq) {
                if (++s_no_pkt_ticks >= 60) { // ~2 seconds at 33ms/tick
                    kos::console::Logger::Log("WINMAN: no mouse IRQ packets yet; polling fallback active");
                    s_notified_no_irq = true;
                }
            }
        } else {
            s_no_pkt_ticks = 0; s_notified_no_irq = true; // we have packets; suppress notice
        }
    }
    // Keyboard fallback polling in graphics mode: avoid mixing IRQ + poll paths.
    // Use polling only until IRQ input is seen, or if IRQ goes silent for a while.
    static bool s_seen_irq_kbd = false;
    static uint32_t s_ticks_since_kbd_irq = 0;
    if (::kos::g_kbd_input_source == 1) {
        s_seen_irq_kbd = true;
        s_ticks_since_kbd_irq = 0;
    } else if (s_ticks_since_kbd_irq < 0xFFFFFFFFu) {
        ++s_ticks_since_kbd_irq;
    }

    bool needKbdPoll = (!s_seen_irq_kbd) || (s_ticks_since_kbd_irq > 8);
    if (::kos::g_keyboard_driver_ptr && needKbdPoll) {
        for (int i = 0; i < 16 && ::kos::g_keyboard_driver_ptr->PollOnce(); ++i) {
            // Drain buffered keyboard bytes while in fallback mode.
        }
    }

    // Input watchdog: if both keyboard and mouse remain idle for several seconds,
    // re-assert PS/2 enable/reporting commands to recover from lost controller state.
    {
        static uint32_t s_prev_kbd_ev_wd = 0;
        static uint32_t s_prev_mouse_pk_wd = 0;
        static uint32_t s_idle_ticks = 0;

        const uint32_t curK = ::kos::g_kbd_events;
        const uint32_t curM = ::kos::drivers::mouse::g_mouse_packets;
        if (curK == s_prev_kbd_ev_wd && curM == s_prev_mouse_pk_wd) {
            ++s_idle_ticks;
        } else {
            s_idle_ticks = 0;
            s_prev_kbd_ev_wd = curK;
            s_prev_mouse_pk_wd = curM;
        }

        if (s_idle_ticks >= 150) { // ~5 seconds at 30Hz
            s_idle_ticks = 0;
            auto& ps2 = kos::drivers::ps2::PS2Controller::Instance();
            // The controller's replies (config byte 0x43, ACKs) arrive in the
            // keyboard's data port: with interrupts on, the keyboard handler
            // took them for keys (0x43 is F9). Nothing else reads it meanwhile.
            uint32_t irqFlags;
            asm volatile("pushfl; popl %0; cli" : "=r"(irqFlags) :: "memory");

            // Ensure both PS/2 ports are enabled
            ps2.WaitWrite(); ps2.WriteCommand(0xAE); // enable keyboard port
            ps2.WaitWrite(); ps2.WriteCommand(0xA8); // enable mouse port

            // Ensure controller command byte keeps IRQ1/IRQ12 and both clocks enabled
            ps2.WaitWrite(); ps2.WriteCommand(0x20);
            ps2.WaitRead();
            uint8_t cfg = ps2.ReadData();
            cfg |= 0x03;    // IRQ1 + IRQ12
            cfg &= ~0x30u;  // enable clocks for ports 1 and 2
            ps2.WaitWrite(); ps2.WriteCommand(0x60);
            ps2.WaitWrite(); ps2.WriteData(cfg);

            // Re-enable keyboard scanning
            ps2.WaitWrite(); ps2.WriteData(0xF4);
            for (int i = 0; i < 50000; ++i) {
                if (ps2.ReadStatus() & 0x01) {
                    (void)ps2.ReadData();
                    break;
                }
            }

            // Re-enable mouse reporting
            ps2.WaitWrite(); ps2.WriteCommand(0xD4);
            ps2.WaitWrite(); ps2.WriteData(0xF4);
            for (int i = 0; i < 50000; ++i) {
                if (ps2.ReadStatus() & 0x01) {
                    (void)ps2.ReadData();
                    break;
                }
            }
            asm volatile("pushl %0; popfl" :: "r"(irqFlags) : "memory", "cc");
        }
    }

    // Login transition: once authenticated, switch to the desktop.
    if (s_login_active) {
        // If authenticated, transition to normal terminal UI
        if (kos::ui::LoginScreen::Authenticated()) {
            // Close login window
            if (s_login_win_id) { kos::ui::CloseWindow(s_login_win_id); s_login_win_id = 0; }
            s_login_active = false;
            // Restore keyboard handler to shell - clear global override first
            ::kos::g_keyboard_handler_override = nullptr;
            static kos::console::ShellKeyboardHandler s_shell_handler;
            if (::kos::g_keyboard_driver_ptr) {
                ::kos::g_keyboard_driver_ptr->SetHandler(&s_shell_handler);
            }
            // Create desktop windows only after successful authentication.
            CreatePostLoginWindows();
            // Spawn terminal minimized so Process Monitor remains as the main view.
            // The terminal starts its own shell thread (64 KiB stack: ELF
            // commands run on it).
            WindowManager::SpawnTerminal(true);
            kos::ui::RequestRedraw();
        }
    }

    // Taskbar geometry is needed for hit-testing even on frames we skip.
    if (s_taskbar_enabled && !s_login_active) BuildTaskbarButtons();

    if (!NeedsRedraw(mx, my, mb)) {
        StepNeuralDock(mx, my);
        kos::gfx::Compositor::RefreshSurfaces();
        return;
    }

    const uint32_t wallpaper = kos::ui::theme::kDesktopBottom;
    kos::gfx::Compositor::BeginFrame(wallpaper);
    if (s_login_active) {
        RenderLoginBackdrop();
    } else {
        RenderDesktopBackdrop();
        kos::ui::desktop_icons::Render();
    }
    // Render frame and contents per window, back to front
    RenderWindowContentsByZOrder();

    // Build taskbar model and render taskbar only after login.
    if (s_taskbar_enabled && !s_login_active) {
        const auto& fbinfo = kos::gfx::GetInfo();
        uint32_t barY = fbinfo.height - kTaskbarHeight;
        namespace theme = kos::ui::theme;
        kos::gfx::Compositor::FillGradientV(0, barY, fbinfo.width, kTaskbarHeight,
                                            theme::kTaskbarTop, theme::kTaskbarBottom);
        kos::gfx::Compositor::FillRect(0, barY, fbinfo.width, 1, theme::kTaskbarEdge);
        const uint32_t btnY = barY + (kTaskbarHeight - kTaskButtonH) / 2;
        // Launcher buttons: a terminal icon spawns a shell, the KOs "K"
        // opens the applications menu; at the right, the keyboard's layout
        DrawShellButton(kTaskbarPad, btnY, 20, kTaskButtonH);
        DrawStartButton(kTaskbarPad + 20 + 4, btnY, 20, kTaskButtonH);
        DrawKeyboardButton(fbinfo.width - kTaskbarPad - kKeyboardBtnW, btnY, kKeyboardBtnW, kTaskButtonH);
        // Window buttons
        for (uint32_t i=0;i<s_taskButtonCount;++i) {
            const auto& b = s_taskButtons[i];
            kos::gfx::WindowDesc wd; kos::ui::GetWindowDesc(b.winId, wd);
            const char* title = wd.title ? wd.title : "(untitled)";
            DrawTaskbarButton(b.x, b.y, b.w, b.h, title,
                              b.minimized ? TaskBtnStyle::Minimized
                                          : (b.focused ? TaskBtnStyle::Focused : TaskBtnStyle::Normal));
        }
    }
    // DEBUG OVERLAY (live)
    if (kShowDebugOverlay && !s_login_active) {
        const auto& fbinfo = kos::gfx::GetInfo();
        uint32_t winCount = kos::ui::GetWindowCount();
        bool term = kos::gfx::Terminal::IsActive();
        char buf[160];
        int bi=0; auto put=[&](char c){ if(bi<159) buf[bi++]=c; };
        auto writeStr=[&](const char* s){ while(*s) put(*s++); };
        auto writeDec=[&](uint32_t v){ char tmp[16]; int n=0; if(v==0){tmp[n++]='0';} else { char r[16]; int ri=0; while(v&&ri<16){ r[ri++]=char('0'+(v%10)); v/=10;} while(ri) tmp[n++]=r[--ri]; } for(int i=0;i<n;++i) put(tmp[i]); };
        writeStr("FB "); writeDec(fbinfo.width); put('x'); writeDec(fbinfo.height); put(' '); writeDec(fbinfo.bpp); writeStr(" win:"); writeDec(winCount); writeStr(" term:"); writeStr(term?"Y":"N"); writeStr(" foc:"); writeDec(kos::ui::GetFocusedWindow()); buf[bi]=0;
        for (int i=0; buf[i]; ++i) {
            char ch = buf[i]; if (ch < 32 || ch > 127) ch='?';
            const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
            kos::gfx::Compositor::DrawGlyph8x8(4 + i*8, 4, glyph, 0xFFFFFFFFu, wallpaper);
        }
    }
    // Optional animation: move the demo window horizontally (simple effect)
    // For now, leave static to keep it predictable.
    if (!s_login_active && s_context_menu.open) DrawDesktopContextMenu();
    // Render cursor (style selectable) after all content
    kos::ui::RenderCursor();
    kos::gfx::Compositor::EndFrame();
    for (uint32_t i = 0; i < kos::ui::GetWindowCount(); ++i) {
        uint32_t wid = 0; kos::gfx::WindowDesc d; kos::ui::WindowState st; uint32_t fl = 0;
        if (kos::ui::GetWindowAt(i, wid, d, st, fl)) (void)kos::ui::ConsumeWindowNeedsRedraw(wid);
    }
}

}} // namespace
