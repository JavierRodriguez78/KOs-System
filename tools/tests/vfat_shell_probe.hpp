// Test-only: run in the actual shell thread after logging into a disposable VM.
#include <console/logger.hpp>
#include <console/tty.hpp>
#include <fs/filesystem.hpp>

template <class Run>
static void RunVfatShellProbe(const char* label, Run run) {
    auto* fs = kos::fs::g_fs_ptr;
    uint8_t bytes[32];
    if (!fs || fs->ReadFile("/SHELLTST.FLG", bytes, sizeof(bytes)) != 1) return;
    auto content = [&](const char* path) {
        return fs->ReadFile(path, bytes, sizeof(bytes)) == 8 && bytes[0] == 'L' && bytes[7] == 'S';
    };
    int8_t output[4096];
    auto check = [&](const char* command, const char* expected = nullptr) {
        kos::console::TTY::BeginCapture(output, sizeof(output));
        run(command);
        const uint32_t n = kos::console::TTY::EndCapture();
        if (!expected) return true;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t j = 0;
            while (expected[j] && i + j < n && output[i+j] == expected[j]) ++j;
            if (!expected[j]) return true;
        }
        kos::console::Logger::LogKV("vfat-shell expected", expected);
        kos::console::Logger::LogKV("vfat-shell actual", output);
        return false;
    };
    auto verify = [&](const char* description, bool passed) {
        if (!passed) kos::console::Logger::LogKV("vfat-shell disk check failed", description);
        return passed;
    };
    bool ok = true;
    ok &= check(R"(  dir -l "/Documentos de prueba/Copia de trabajo")", R"("Texto de edici\u{f3}n.txt" [TEXTOD~1.TXT])");
    ok &= check(R"(cd "/Documentos de prueba/Copia de trabajo")");
    ok &= check(R"(cat "Texto de edici\u{f3}n.txt")", "LFN PASS");
    // Exercise both the keyboard-friendly escape and raw UTF-8 arguments.
    ok &= check(R"(cat "Texto de edición.txt")", "LFN PASS");
    ok &= check("cat TEXTOD~1.TXT", "LFN PASS");
    ok &= check(R"(cat "/Documentos de prueba/Copia de trabajo/Texto de edici\u{f3}n.txt")", "LFN PASS");
    ok &= check(R"(mkdir "Secci\u{f3}n nueva")", "created:");
    ok &= verify("created directory", fs->DirExists("/Documentos de prueba/Copia de trabajo/Sección nueva"));
    ok &= check(R"(mv "Texto de edici\u{f3}n.txt" "Secci\u{f3}n nueva/Renombrado edición.txt")", "moved:");
    ok &= verify("moved payload", content("/Documentos de prueba/Copia de trabajo/Sección nueva/Renombrado edición.txt"));
    ok &= verify("source removed", !content("/Documentos de prueba/Copia de trabajo/Texto de edición.txt"));
    ok &= check(R"(rm "Sección nueva/Renombrado edición.txt")");
    if (content("/Documentos de prueba/Copia de trabajo/Sección nueva/Renombrado edición.txt")) {
        kos::console::Logger::LogKV("vfat-shell rm output", output);
        ok = false;
    }
    ok &= check("cd /");
    ok &= check("cat PLAIN.TXT", "OLD");
    ok &= check("mkdir \"No debe existir", "unclosed quote");
    ok &= !fs->DirExists("/No debe existir");
    char longPath[180];
    for (unsigned i = 0; i < sizeof(longPath)-1; ++i) longPath[i] = 'a';
    longPath[0] = 'c'; longPath[1] = 'd'; longPath[2] = ' '; longPath[3] = '/';
    longPath[sizeof(longPath)-1] = 0;
    ok &= check(longPath, "cd: path too long");
    kos::console::Logger::LogKV(label, ok ? "PASS" : "FAIL");
}
