#include <drivers/keyboard/keyboard_layout.hpp>
#include <fs/filesystem.hpp>
#include <lib/serial.hpp>

using namespace kos::common;

namespace kos { namespace drivers { namespace keyboard { namespace layout {

namespace {

volatile Layout g_layout = kDefault;
volatile bool g_num_lock = true;

// One key: its character alone, with Shift and with AltGr (0: none)
struct Key { char plain, shift, altgr; };

// Set-1 codes 0x00-0x58 of the keys that give characters. Letters are
// the same on both layouts (QWERTY), and so are digits without Shift.
constexpr uint32_t kKeys = 0x59;

constexpr Key UsKey(uint8_t code) {
    switch (code) {
        case 0x02: return {'1', '!', 0}; case 0x03: return {'2', '@', 0}; case 0x04: return {'3', '#', 0};
        case 0x05: return {'4', '$', 0}; case 0x06: return {'5', '%', 0}; case 0x07: return {'6', '^', 0};
        case 0x08: return {'7', '&', 0}; case 0x09: return {'8', '*', 0}; case 0x0A: return {'9', '(', 0};
        case 0x0B: return {'0', ')', 0}; case 0x0C: return {'-', '_', 0}; case 0x0D: return {'=', '+', 0};
        case 0x1A: return {'[', '{', 0}; case 0x1B: return {']', '}', 0};
        case 0x27: return {';', ':', 0}; case 0x28: return {'\'', '"', 0}; case 0x29: return {'`', '~', 0};
        case 0x2B: return {'\\', '|', 0};
        case 0x33: return {',', '<', 0}; case 0x34: return {'.', '>', 0}; case 0x35: return {'/', '?', 0};
        case 0x56: return {'\\', '|', 0};               // the 102nd key, left of Z
        default: return {0, 0, 0};
    }
}

// Spanish (Spain). ´ ¨ º ª · ¡ ¿ ñ ç ¬ € are not ASCII: they give nothing.
// ` and ^ (dead keys on a real Spanish keyboard) are given as they are.
constexpr Key EsKey(uint8_t code) {
    switch (code) {
        case 0x29: return {0, 0, '\\'};                 // º ª \.
        case 0x02: return {'1', '!', '|'}; case 0x03: return {'2', '"', '@'}; case 0x04: return {'3', 0, '#'};
        case 0x05: return {'4', '$', '~'}; case 0x06: return {'5', '%', 0};  case 0x07: return {'6', '&', 0};
        case 0x08: return {'7', '/', 0};  case 0x09: return {'8', '(', 0};  case 0x0A: return {'9', ')', 0};
        case 0x0B: return {'0', '=', 0};  case 0x0C: return {'\'', '?', 0}; case 0x0D: return {0, 0, 0};   // ¡ ¿
        case 0x1A: return {'`', '^', '['}; case 0x1B: return {'+', '*', ']'};
        case 0x27: return {0, 0, 0};                    // ñ Ñ
        case 0x28: return {0, 0, '{'};                  // ´ ¨ {
        case 0x2B: return {0, 0, '}'};                  // ç Ç }
        case 0x33: return {',', ';', 0}; case 0x34: return {'.', ':', 0}; case 0x35: return {'-', '_', 0};
        case 0x56: return {'<', '>', 0};
        default: return {0, 0, 0};
    }
}

char Letter(uint8_t code) {
    static const char kRows[] = "qwertyuiop\0\0\0\0asdfghjkl\0\0\0\0\0zxcvbnm";   // from 0x10
    if (code < 0x10 || code >= 0x10 + sizeof(kRows) - 1) return 0;
    return kRows[code - 0x10];
}

char Lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

const int8_t* const kPath = reinterpret_cast<const int8_t*>("/ETC/KEYBOARD.CFG");

}  // namespace

Layout Current() { return g_layout; }

void Set(Layout layout) {
    if ((uint32_t)layout >= kCount) return;
    g_layout = layout;
}

const char* Name(Layout layout) { return layout == Layout::US ? "US" : "ES"; }

bool FromName(const char* name, Layout& out) {
    if (!name) return false;
    for (uint32_t i = 0; i < kCount; ++i) {
        const char* n = Name((Layout)i);
        uint32_t k = 0;
        while (n[k] && Lower(name[k]) == Lower(n[k])) ++k;
        if (!n[k] && !name[k]) { out = (Layout)i; return true; }
    }
    return false;
}

char Translate(Layout layout, uint8_t code, bool shift, bool altgr) {
    if (code >= kKeys) return 0;
    if (code == 0x39) return altgr ? 0 : ' ';
    if (const char c = Letter(code)) {
        if (altgr) return 0;                            // (AltGr+E is € on ES)
        return shift ? (char)(c - 'a' + 'A') : c;
    }
    const Key k = layout == Layout::US ? UsKey(code) : EsKey(code);
    return altgr ? k.altgr : shift ? k.shift : k.plain;
}

char Translate(uint8_t code, bool shift, bool altgr) { return Translate(g_layout, code, shift, altgr); }

bool NumLock() { return g_num_lock; }
void SetNumLock(bool on) { g_num_lock = on; }

char KeypadDigit(uint8_t code) {
    static const char kPad[] = "789-456+1230.";        // set-1 0x47..0x53
    if (code < 0x47 || code > 0x53) return 0;
    const char c = kPad[code - 0x47];
    return (c == '-' || c == '+') ? 0 : c;
}

void Load() {
    if (!kos::fs::g_fs_ptr) return;
    char text[64];
    const int32_t n = kos::fs::g_fs_ptr->ReadFile(kPath, reinterpret_cast<uint8_t*>(text), sizeof(text) - 1);
    if (n <= 0) return;
    text[n] = 0;
    // "layout=NAME", spaces and line ends around it ignored
    const char* p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    const char key[] = "layout=";
    for (uint32_t i = 0; key[i]; ++i, ++p)
        if (Lower(*p) != key[i]) return;
    char name[8];
    uint32_t k = 0;
    while (*p && *p != '\r' && *p != '\n' && *p != ' ' && k + 1 < sizeof(name)) name[k++] = *p++;
    name[k] = 0;
    Layout l;
    if (FromName(name, l)) {
        Set(l);
        kos::lib::serial_write("keyboard: layout ");
        kos::lib::serial_write(Name(l));
        kos::lib::serial_write(" (from /ETC/KEYBOARD.CFG)\n");
    }
}

bool Save() {
    if (!kos::fs::g_fs_ptr) return false;
    char text[] = "layout=xx\n";
    const char* n = Name(g_layout);
    text[7] = Lower(n[0]);
    text[8] = Lower(n[1]);
    const uint32_t len = sizeof(text) - 1;
    // Replace the file (WriteFile appends)
    return kos::fs::g_fs_ptr->WriteFileMode(kPath, reinterpret_cast<const uint8_t*>(text), len, false) == (int32_t)len;
}

}}}}
