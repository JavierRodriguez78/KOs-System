// Included in the IDE's translation unit only in VFAT test builds.
static void run_vfat_kcc_probe() {
    static unsigned step = 0;
    static char mode = 0;
    auto* fs = kos::fs::g_fs_ptr;
    if (!g_win || !fs || build_state() != 0 || step == 99u) return;
    if (!mode) {
        uint8_t flag = 0;
        if (fs->ReadFile("/KCCTEST.FLG", &flag, 1) != 1 || (flag != 'K' && flag != 'R')) {
            step = 99;
            return;
        }
        mode = static_cast<char>(flag);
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
    auto exact = [&](const char* path, const char* expected) {
        uint8_t buf[80];
        const auto n = slen(expected);
        if (n >= sizeof(buf) || fs->ReadFile(path, buf, sizeof(buf)) != static_cast<int32_t>(n)) return false;
        for (unsigned i = 0; i < n; ++i) if (buf[i] != static_cast<uint8_t>(expected[i])) return false;
        return true;
    };
    auto elf = [&](const char* path) {
        uint8_t data[4];
        return fs->ReadFile(path, data, sizeof(data)) == sizeof(data) &&
            data[0] == 0x7f && data[1] == 'E' && data[2] == 'L' && data[3] == 'F';
    };
    const char* main_path = "/Faro de edici\u00f3n/Inicio de Faro.c";
    const char* header_path = "/Faro de edici\u00f3n/faro-src/game/Prueba de edici\u00f3n.h";
    const char* output = "/Faro de edici\u00f3n/Faro de bruma.elf";
    const char* proof = "/Faro de edici\u00f3n/Recursos de juego/Atlas validado.txt";
    const char first[] = "/* fixed */\n#define VFAT_PROBE_OK 1\n";
    const char second[] = "/* saved after reboot */\n#define VFAT_PROBE_OK 2\n";
    if (mode == 'R') {
        if (step == 0) {
            if (!check(exact(header_path, first), "first save survived a fresh kernel boot")) return;
            ide::Open("/Faro de edici\u00f3n/FARO.KCC");
            if (!check(kcc_tree::EqualPath(g_path, main_path), "open saved project after reboot")) return;
            guarded(Pending::ProjectDocument, header_path);
            if (!check(kcc_tree::EqualPath(g_path, header_path), "reopen exact saved header")) return;
            set_text(second, sizeof(second)-1);
            g_mod = true;
            if (!check(key(0xe5) && build_state() == 1, "save and rebuild after reboot")) return;
        } else if (step == 1) {
            if (!check(g_panel_ok && exact(header_path, second) && elf(output) && key(0xe9) && build_state() == 1,
                       "launch the newly saved project after reboot")) return;
        } else if (step == 2) {
            if (!check(g_panel_ok, "second F9 compile")) return;
            if (!exact(proof, "FARO- OK")) return;
            step = 99;
            kos::lib::serial_write("vfat-kcc-remount: PASS\n");
            return;
        }
        ++step;
        return;
    }
    if (step == 0) {
        ide::Open("/LEGACY/FARO.KCC");
        if (!check(kcc_tree::EqualPath(g_path, "/LEGACY/FARO.C") && key(0xe5) && build_state() == 1,
                   "legacy 8.3 Faro starts F5")) return;
    } else if (step == 1) {
        if (!check(g_panel_ok && elf("/LEGACY/FARO.ELF") && key(0xe9) && build_state() == 1,
                   "legacy 8.3 Faro compiles and starts F9")) return;
    } else if (step == 2) {
        if (!check(g_panel_ok, "legacy 8.3 F9 compiled successfully")) return;
        if (!exact("/LEGACY/ATLAS.OK", "FARO- OK")) return;
        ide::Open("/Faro de edici\u00f3n/FARO.KCC");
        if (!check(kcc_tree::EqualPath(g_path, main_path), "open VFAT manifest and entry")) return;
        auto find = [](const char* path) {
            int rows[kcc_tree::kMaxNodes];
            const int count = g_tree.Visible(rows);
            for (int i = 0; i < count; ++i) if (kcc_tree::EqualPath(path, g_tree.Get(rows[i]).path)) return rows[i];
            return kcc_tree::kNone;
        };
        const int dir = find("/Faro de edici\u00f3n/faro-src");
        if (!check(dir >= 0, "tree has source directory")) return;
        tree_activate(dir);
        const int child = find("/Faro de edici\u00f3n/faro-src/game");
        if (!check(child >= 0, "tree lists the nested source directory")) return;
        tree_activate(child);
        const int file = find(header_path);
        if (!check(file >= 0, "tree lists full accented header")) return;
        tree_activate(file);
        if (!check(kcc_tree::EqualPath(g_path, header_path), "tree opens the exact header")) return;
        const int entry = find(main_path);
        if (!check(entry >= 0, "tree retains project entry")) return;
        tree_activate(entry);
        if (!check(key(0xe5) && build_state() == 1, "start failing build from entry")) return;
    } else if (step == 3) {
        if (!check(!g_panel_ok && g_ndiags > 0 && key(0xe8) &&
                   kcc_tree::EqualPath(g_path, header_path) && g_err_line == 1,
                   "F8 jumps to the exact long-path header and line")) return;
        set_text(first, sizeof(first)-1);
        g_mod = true;
        if (!check(key(0xe5) && build_state() == 1, "F5 saves header and builds project entry")) return;
    } else if (step == 4) {
        if (!check(g_panel_ok && exact(header_path, first) && elf(output),
                   "F5 saved the exact header and produced the VFAT ELF")) return;
        if (!check(key(0xe9) && build_state() == 1, "F9 starts from a frozen project plan")) return;
    } else if (step == 5) {
        if (!check(g_panel_ok, "F9 compiled successfully")) return;
        if (!exact(proof, "FARO- OK")) return;
        uint8_t data = 0;
        if (!check(fs->ReadFile("/home/examples/faro-art.bmp", &data, 1) < 0,
                   "no stock Faro atlas fallback on the test disk")) return;
        step = 99;
        kos::lib::serial_write("vfat-kcc: PASS\n");
        return;
    }
    ++step;
}
