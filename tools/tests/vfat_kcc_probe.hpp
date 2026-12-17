// Included in the IDE's translation unit only in VFAT test builds.
static void run_vfat_kcc_probe() {
    static unsigned step = 0;
    static bool checked = false;
    auto* fs = kos::fs::g_fs_ptr;
    if (!g_win || !fs || step == 99u) return;
    if (!checked) {
        uint8_t flag = 0;
        checked = true;
        if (fs->ReadFile("/KCCTEST.FLG", &flag, 1) != 1 || flag != 'K') { step = 99; return; }
    }

    auto check = [&](bool ok, const char* cause) {
        if (ok) return true;
        step = 99;
        kos::lib::serial_write("vfat-kcc: FAIL ");
        kos::lib::serial_write(cause);
        kos::lib::serial_write("\n");
        if (g_out_len) kos::lib::serial_write(g_out);
        if (g_msg[0]) { kos::lib::serial_write(g_msg); kos::lib::serial_write("\n"); }
        return false;
    };
    auto key = [](uint8_t code) {
        input::InputEvent e{};
        e.type = input::EventType::KeyPress;
        e.key_data.key_code = code;
        return g_ide.OnInputEvent(e);
    };
    const char* main_path = "/Faro de edici\u00f3n/Inicio de Faro.c";
    const char* header_path = "/Faro de edici\u00f3n/faro-src/game/Prueba de edici\u00f3n.h";
    const char* output = "/Faro de edici\u00f3n/Faro de bruma.elf";
    uint8_t data[8];
    if (build_state() != 0) return;
    if (step == 0) {
        ide::Open("/LEGACY/FARO.KCC");
        if (!check(kcc_tree::EqualPath(g_path, "/LEGACY/FARO.C") && key(0xe5) && build_state() == 1,
                   "legacy 8.3 project starts F5")) return;
        ++step;
    } else if (step == 1) {
        if (!check(g_panel_ok && fs->ReadFile("/LEGACY/FARO.ELF", data, sizeof(data)) == sizeof(data) && data[0] == 0x7f,
                   "legacy 8.3 project compiles")) return;
        ide::Open("/Faro de edici\u00f3n/FARO.KCC");
        if (!check(kcc_tree::EqualPath(g_path, main_path), "open VFAT manifest and entry")) return;
        int dir = kcc_tree::kNone, child = kcc_tree::kNone, file = kcc_tree::kNone, entry = kcc_tree::kNone;
        auto find = [](const char* path) {
            int rows[kcc_tree::kMaxNodes];
            const int count = g_tree.Visible(rows);
            for (int i = 0; i < count; ++i) if (kcc_tree::EqualPath(path, g_tree.Get(rows[i]).path)) return rows[i];
            return kcc_tree::kNone;
        };
        dir = find("/Faro de edici\u00f3n/faro-src");
        if (!check(dir >= 0, "tree has source directory")) return;
        tree_activate(dir);
        child = find("/Faro de edici\u00f3n/faro-src/game");
        if (!check(child >= 0, "tree lists the nested source directory")) return;
        tree_activate(child);
        file = find(header_path);
        if (!check(file >= 0, "tree lists full accented header")) return;
        tree_activate(file);
        if (!check(kcc_tree::EqualPath(g_path, header_path), "tree opens the exact header")) return;
        entry = find(main_path);
        if (!check(entry >= 0, "tree retains project entry")) return;
        tree_activate(entry);
        if (!check(key(0xe5) && build_state() == 1, "start failing build from entry")) return;
        ++step;
    } else if (step == 2) {
        if (!check(!g_panel_ok && g_ndiags > 0 && key(0xe8) &&
                   kcc_tree::EqualPath(g_path, header_path) && g_err_line == 1,
                   "F8 jumps to the exact long-path header and line")) return;
        const char fix[] = "/* fixed */\n#define VFAT_PROBE_OK 1\n";
        set_text(fix, sizeof(fix)-1);
        g_mod = true;
        if (!check(key(0xe5) && build_state() == 1, "F5 saves header and builds project entry")) return;
        ++step;
    } else if (step == 3) {
        if (!check(g_panel_ok && fs->ReadFile(output, data, sizeof(data)) == sizeof(data) && data[0] == 0x7f,
                   "F5 produced the explicit VFAT ELF")) return;
        if (!check(key(0xe9) && build_state() == 1, "F9 starts from a frozen project plan")) return;
        ++step;
    } else if (step == 4) {
        if (!check(g_panel_ok, "F9 compiled successfully")) return;
        if (fs->ReadFile("/Faro de edici\u00f3n/Recursos de juego/Atlas validado.txt", data, sizeof(data)) != sizeof(data) ||
            data[0] != 'F' || data[7] != 'K') return;
        if (!check(fs->ReadFile("/home/examples/faro-art.bmp", data, sizeof(data)) < 0,
                   "no stock Faro atlas fallback on the test disk")) return;
        step = 99;
        kos::lib::serial_write("vfat-kcc: PASS\n");
    }
}
