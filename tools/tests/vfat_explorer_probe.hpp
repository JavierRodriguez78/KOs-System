#ifndef KOS_VFAT_EXPLORER_PROBE_HPP
#define KOS_VFAT_EXPLORER_PROBE_HPP
#include <input/event_queue.hpp>
#include <lib/serial.hpp>
#include <ui/framework.hpp>
#include <ui/system_components.hpp>
#include <ui/file_browser_names.hpp>

namespace kos::ui {
namespace ide { bool ProbeDocument(const char* path, char first); }

inline void RunVfatExplorerProbe(FileBrowserComponent& b) {
    static bool ran = false;
    auto* fs = kos::fs::g_fs_ptr;
    uint8_t flag = 0;
    if (ran || !fs || fs->ReadFile("/EXPLTEST.FLG", &flag, 1) != 1 || flag != 'E') return;
    ran = true;
    namespace names = file_browser_names;
    const char* folder = "Carpeta de edici\u00f3n";
    const char* a = "Mismo prefijo con espacios archivo uno.txt";
    const char* c = "Mismo prefijo con espacios archivo dos.txt";
    auto check = [](bool ok, const char* what) {
        if (!ok) {
            kos::lib::serial_write("vfat-explorer: FAIL ");
            kos::lib::serial_write(what);
            kos::lib::serial_write("\n");
        }
        return ok;
    };
    auto click = [&](kos::gfx::Rect r) {
        if (!r.w || !r.h) return false;
        input::InputEvent e{};
        e.type = input::EventType::MousePress;
        e.mouse_data.x = r.x + 1;
        e.mouse_data.y = r.y + r.h / 2;
        e.mouse_data.buttons = 1; e.mouse_data.changed_button = 1;
        return b.OnInputEvent(e);
    };
    auto key = [&](unsigned k) {
        input::InputEvent e{};
        e.type = input::EventType::KeyPress;
        e.key_data.key_code = k;
        return b.OnInputEvent(e);
    };
    auto type = [&](const char* chars) { while (*chars) key(static_cast<uint8_t>(*chars++)); };
    auto row = [&](const char* name) {
        const unsigned start = b.page_ * b.rows_per_page_;
        for (unsigned i = 0; i < b.visible_count_; ++i)
            if (names::Equal(b.entries_[start+i].name, name)) return b.item_rects_[i];
        return kos::gfx::Rect{};
    };
    if (!check(click(row(folder)), "select accented directory") ||
        !check(click(row(folder)), "open accented directory")) return;
    b.Render();
    if (!check(names::Equal(b.current_path_, "/Carpeta de edici\u00f3n"), "full path")) return;
    const auto second = row(c);
    // The real browser event opens the IDE; inspect the loaded file, not just its row.
    if (!check(click(second) && click(second), "open second file with same visible prefix") ||
        !check(ide::ProbeDocument("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.txt", 'B'),
               "IDE loaded the exact file and payload")) return;
    BringToFront(b.GetWindowId());
    SetFocusedWindow(b.GetWindowId());
    b.Render();
    if (!check(click(b.action_btns_[0]), "new folder action")) return;
    type("Secci\\u{F3}n nueva");
    key('\n');
    if (!check(fs->DirExists("/Carpeta de edici\u00f3n/Secci\u00f3n nueva"), "folder created with accent")) return;
    b.Render();
    if (!check(click(row(a)) && click(b.action_btns_[1]), "rename first file")) return;
    key(21);
    type("Texto renombrado \\u{F1}.txt");
    key('\n');
    uint8_t data = 0;
    if (!check(fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) == 1 && data == 'A',
               "renamed the first file") ||
        !check(fs->ReadFile("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.txt", &data, 1) == 1 && data == 'B',
               "left second file untouched")) return;
    b.Render();
    if (!check(click(row("Texto renombrado \u00f1.txt")) && click(b.action_btns_[2]), "prepare deletion")) return;
    key('\n'); // Never delete on an accidental Enter.
    if (!check(fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) == 1, "Enter did not delete")) return;
    key('y');
    if (!check(fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) < 0, "confirmed deletion")) return;
    b.Render();
    char deep[180] = "Directorio con ruta de prueba ";
    unsigned len = names::Length(deep);
    for (unsigned i = 0; i < 140; ++i) deep[len++] = 'x';
    deep[len] = 0;
    if (!check(click(row(deep)) && click(row(deep)), "open path longer than 159 bytes") ||
        !check(names::Length(b.current_path_) > 159, "full deep path length")) return;
    b.Render();
    if (!check(click(b.action_btns_[0]), "new folder at full path")) return;
    type("M\\u{E1}s profundo");
    key('\n');
    char expected[kos::fs::vfat::MaxPathBytes + 1];
    if (!check(names::Join(b.current_path_, "M\u00e1s profundo", expected, sizeof(expected)) &&
               fs->DirExists(expected), "deep directory actually created")) return;
    b.Render();
    if (!check(click(b.up_btn_), "navigate up from deep folder")) return;
    b.Render();
    if (!check(click(b.up_btn_), "navigate up")) return;
    b.Render();
    if (!check(click(row("BIN")) && click(b.action_btns_[2]), "protected system-folder action")) return;
    key('y');
    if (!check(fs->DirExists("/BIN"), "protected folder retained")) return;
    kos::lib::serial_write("vfat-explorer: PASS\n");
}
} // namespace kos::ui
#endif
