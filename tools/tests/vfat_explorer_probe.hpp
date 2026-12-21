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
    const char* c = "Mismo prefijo con espacios archivo dos.C";
    auto check = [](bool ok, const char* what) {
        if (!ok) {
            kos::lib::serial_write("vfat-explorer: FAIL ");
            kos::lib::serial_write(what);
            kos::lib::serial_write("\n");
        }
        return ok;
    };
    auto send_mouse = [&](kos::gfx::Rect r, unsigned button, input::EventType type) {
        if (!r.w || !r.h) return false;
        input::InputEvent e{};
        e.type = type;
        e.mouse_data.x = r.x + 1;
        e.mouse_data.y = r.y + r.h / 2;
        e.mouse_data.buttons = type == input::EventType::MousePress ? button : 0;
        e.mouse_data.changed_button = button;
        return b.OnInputEvent(e);
    };
    auto click = [&](kos::gfx::Rect r) {
        const bool ok = send_mouse(r, 1, input::EventType::MousePress);
        send_mouse(r, 1, input::EventType::MouseRelease);
        return ok;
    };
    auto menu = [&](kos::gfx::Rect r, FileBrowserComponent::Menu item) {
        if (!send_mouse(r, 2, input::EventType::MousePress) || !b.menu_.open) return false;
        send_mouse(r, 2, input::EventType::MouseRelease);
        b.Render();
        const uint32_t height = b.menu_.row_height;
        return click({b.client_.x + static_cast<uint32_t>(b.menu_.x),
                      b.client_.y + static_cast<uint32_t>(b.menu_.y) + static_cast<unsigned>(item) * height,
                      static_cast<uint32_t>(b.menu_.width), height});
    };
    auto key = [&](unsigned k) {
        input::InputEvent e{};
        e.type = input::EventType::KeyPress;
        e.key_data.key_code = k;
        return b.OnInputEvent(e);
    };
    auto type = [&](const char* chars) { while (*chars) key(static_cast<uint8_t>(*chars++)); };
    auto row = [&](const char* name) {
        for (unsigned i = 0; i < b.visible_count_; ++i) {
            const int32_t e = b.RowEntry(b.top_ + i);
            if (e >= 0 && names::Equal(b.entries_[e].name, name)) return b.item_rects_[i];
        }
        return kos::gfx::Rect{};
    };
    b.NavigateTo("/home/users");
    b.Render();
    bool named = false, unknown = false;
    for (unsigned i = 0; i < b.visible_count_; ++i) {
        const int32_t e = b.RowEntry(b.top_ + i);
        if (e < 0) continue;
        const auto& entry = b.entries_[e];
        if (names::Equal(entry.name, "0")) named = names::Equal(b.EntryLabel(entry), "root");
        if (names::Equal(entry.name, "4242")) unknown = names::Equal(b.EntryLabel(entry), "4242");
    }
    if (!check(named && unknown, "account labels keep unknown UIDs numeric") ||
        !check(click(row("0")) && click(row("0")), "open root home row") ||
        !check(names::Equal(b.current_path_, "/home/users/0") &&
               !fs->DirExists("/home/users/root"), "display label does not affect the disk")) return;
    b.NavigateTo("/");
    b.Render();
    if (!check(click(row(folder)), "select accented directory") ||
        !check(click(row(folder)), "open accented directory")) return;
    b.Render();
    if (!check(names::Equal(b.current_path_, "/Carpeta de edici\u00f3n"), "full path")) return;
    const auto second = row(c);
    // The real browser event opens the IDE; inspect the loaded file, not just its row.
    if (!check(click(second), "select editable .C file") ||
        !check(!ide::ProbeDocument("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.C", 'B'),
               "single click only selects") ||
        !check((b.last_click_ms_ -= 451u, click(second)), "slow click still selects") ||
        !check(!ide::ProbeDocument("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.C", 'B'),
               "slow clicks are not a double-click") ||
        !check(click(second), "double-click editable .C file with same visible prefix") ||
        !check(ide::ProbeDocument("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.C", 'B'),
               "IDE loaded the exact file and payload")) return;
    BringToFront(b.GetWindowId());
    SetFocusedWindow(b.GetWindowId());
    b.Render();
    if (!check(click(b.action_btns_[0]), "new folder action")) return;
    type("Secci\\u{F3}n nueva");
    key('\n');
    if (!check(fs->DirExists("/Carpeta de edici\u00f3n/Secci\u00f3n nueva"), "folder created with accent")) return;
    b.Render();
    using Menu = FileBrowserComponent::Menu;
    if (!check(menu(row("No editable.bin"), Menu::Open) &&
               ide::ProbeDocument("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.C", 'B'),
               "opening non-editable data from menu is disabled")) return;
    if (!check(menu(row(c), Menu::Copy) && b.has_copy_, "copy editable file via context menu")) return;
    if (!check(click(row("Secci\u00f3n nueva")) && click(row("Secci\u00f3n nueva")), "open destination folder")) return;
    b.Render();
    auto blank = [&]() {
        auto r = b.list_area_;
        r.y += r.h > 4 ? r.h - 4 : 0; r.h = 3;
        return r;
    };
    const char* copied = "/Carpeta de edici\u00f3n/Secci\u00f3n nueva/Mismo prefijo con espacios archivo dos.C";
    uint8_t bytes[8]{};
    if (!check(menu(blank(), Menu::Paste), "paste via background menu") ||
        !check(fs->ReadFile(copied, bytes, sizeof(bytes)) == 5 && bytes[0] == 'B', "copy bytes persisted")) return;
    b.Render();
    if (!check(menu(blank(), Menu::Paste) && names::Equal(b.status_, "Name already exists; nothing overwritten"),
               "second paste refuses overwrite")) return;
    b.Render();
    if (!check(menu(row(c), Menu::Open) && ide::ProbeDocument(copied, 'B'), "Edit in IDE opens copied file")) return;
    BringToFront(b.GetWindowId());
    SetFocusedWindow(b.GetWindowId());
    b.Render();
    if (!check(click(b.up_btn_), "back to source")) return;
    b.Render();
    if (!check(menu(row("Archivo vac\u00edo.txt"), Menu::Copy), "copy empty file")) return;
    if (!check(click(row("Secci\u00f3n nueva")) && click(row("Secci\u00f3n nueva")), "open destination again")) return;
    b.Render();
    if (!check(menu(blank(), Menu::Paste) &&
               fs->ReadFile("/Carpeta de edici\u00f3n/Secci\u00f3n nueva/Archivo vac\u00edo.txt", bytes, sizeof(bytes)) == 0,
               "paste empty file")) return;
    b.Render();
    if (!check(click(b.up_btn_), "return to source again")) return;
    b.Render();
    if (!check(click(row(a)) && click(b.action_btns_[1]), "rename first file")) return;
    key(21);
    type("Texto renombrado \\u{F1}.txt");
    key('\n');
    uint8_t data = 0;
    if (!check(fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) == 1 && data == 'A',
               "renamed the first file") ||
        !check(fs->ReadFile("/Carpeta de edici\u00f3n/Mismo prefijo con espacios archivo dos.C", &data, 1) == 1 && data == 'B',
               "left second file untouched")) return;
    b.Render();
    if (!check(menu(row("Texto renombrado \u00f1.txt"), Menu::Delete), "context menu prepares deletion")) return;
    b.Render();
    if (!check(b.cancel_btn_.w && b.delete_btn_.w, "confirmation has two buttons")) return;
    key('\n'); // Never delete on an accidental Enter.
    if (!check(click(b.cancel_btn_) &&
               fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) == 1,
               "Enter and Cancel did not delete")) return;
    b.Render();
    if (!check(click(row("Texto renombrado \u00f1.txt")) && key(0xf9), "Delete key requests confirmation")) return;
    b.Render();
    key(27u);
    if (!check(fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) == 1,
               "Escape did not delete")) return;
    b.Render();
    if (!check(menu(row("Texto renombrado \u00f1.txt"), Menu::Delete), "reopen confirmation")) return;
    b.Render();
    if (!check(click(b.delete_btn_) &&
               fs->ReadFile("/Carpeta de edici\u00f3n/Texto renombrado \u00f1.txt", &data, 1) < 0,
               "explicit Delete button removes file")) return;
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
