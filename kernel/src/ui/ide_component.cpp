#include <services/user_service.hpp>
#include <kernel/boot_options.hpp>
// Graphical IDE: write, compile (kcc) and run C programs from a desktop window.
//
// The editor keeps one document in static buffers, so closing the window does
// not lose it: opening the IDE again shows it as it was. Builds run kcc in a
// background thread (the desktop keeps responding) and their output fills a
// panel whose errors can be clicked. Programs run in a terminal window, in
// the folder of the source, so they can read the keyboard and print.

#include <ui/ide_component.hpp>
#include <lib/cert_store_syscall.hpp>
#include <ui/kcc_project.hpp>
#include <ui/kcc_scaffold.hpp>
#include <kos/context_menu.h>
#include <ui/kcc_diagnostic.hpp>
#include <ui/file_browser_names.hpp>
#if defined(KOS_VFAT_READ_TEST) || defined(KOS_RING3_KCC_TEST)
#include <lib/serial.hpp>
#endif
#include <ui/kcc_tree.hpp>
#include <ui/framework.hpp>
#include <ui/input.hpp>
#include <ui/window_registry.hpp>
#include <ui/theme.hpp>
#include <input/event_queue.hpp>
#include <graphics/compositor.hpp>
#include <graphics/framebuffer.hpp>
#include <graphics/font8x8_basic.hpp>
#include <fs/filesystem.hpp>
#include <lib/stdio.hpp>
#include <lib/sysapi.hpp>
#include <console/threaded_shell.hpp>
#include <process/thread_manager.hpp>
#include <services/window_manager.hpp>

namespace kos { namespace ui {

namespace {

// ------------------------------------------------------------------ helpers

uint32_t slen(const char* s) { uint32_t n = 0; while (s && s[n]) ++n; return n; }
void scopy(char* d, uint32_t size, const char* s) {
    uint32_t i = 0;
    for (; s && s[i] && i + 1 < size; ++i) d[i] = s[i];
    d[i] = 0;
}
void sappend(char* d, uint32_t size, const char* s) {
    uint32_t n = slen(d);
    for (uint32_t i = 0; s && s[i] && n + 1 < size; ++i) d[n++] = s[i];
    d[n] = 0;
}
void utoa10(uint32_t v, char* out) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; ++i) out[i] = t[n - 1 - i];
    out[n] = 0;
}
void move_bytes(char* dst, const char* src, int n) {
    if (n <= 0 || dst == src) return;
    if (dst < src) for (int i = 0; i < n; ++i) dst[i] = src[i];
    else for (int i = n - 1; i >= 0; --i) dst[i] = src[i];
}
char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

// ------------------------------------------------------------------ colours

constexpr uint32_t kEdBg       = 0xFF141A24u;
constexpr uint32_t kCurLineBg  = 0xFF1C2433u;
constexpr uint32_t kGutterBg   = 0xFF10151Du;
constexpr uint32_t kGutterFg   = 0xFF4E5B6Eu;
constexpr uint32_t kGutterCur  = 0xFFC8D0DCu;
constexpr uint32_t kGutterErr  = 0xFFB0303Au;
constexpr uint32_t kText       = 0xFFD8DEE9u;
constexpr uint32_t kKeyword    = 0xFFC792EAu;
constexpr uint32_t kType       = 0xFF82AAFFu;
constexpr uint32_t kString     = 0xFFC3E88Du;
constexpr uint32_t kNumber     = 0xFFF78C6Cu;
constexpr uint32_t kComment    = 0xFF697098u;
constexpr uint32_t kPreproc    = 0xFF89DDFFu;
constexpr uint32_t kCursor     = 0xFFFFCC00u;
constexpr uint32_t kFoundBg    = 0xFF6B5A1Eu;
constexpr uint32_t kBarBg      = 0xFF1A2130u;
constexpr uint32_t kBtnBg      = theme::kSurfaceRaised;
constexpr uint32_t kBtnBorder  = theme::kBorderStrong;
constexpr uint32_t kBtnText    = theme::kTextPrimary;
constexpr uint32_t kBtnKey     = theme::kTextMuted;
constexpr uint32_t kStatusBg   = 0xFF243350u;
constexpr uint32_t kPanelBg    = 0xFF0E131Bu;
constexpr uint32_t kPanelText  = 0xFFB8C2D0u;
constexpr uint32_t kPanelSel   = 0xFF27406Au;
constexpr uint32_t kOkBg       = 0xFF1F6B3Au;
constexpr uint32_t kFailBg     = 0xFF8E2A33u;
constexpr uint32_t kMsgText    = 0xFFFDE68Au;
constexpr uint32_t kErrText    = 0xFFFCA5A5u;
constexpr uint32_t kScrollBg   = 0xFF10151Du;
constexpr uint32_t kScrollFg   = 0xFF3A465Au;

constexpr uint32_t kCharW = 8, kLineH = 16;
constexpr uint32_t kTreeHeadH = 20, kTreeWidth = 224;
constexpr uint32_t kToolbarH = 26, kStatusH = 18, kPanelHeadH = 18, kScrollW = 10;

// 8x8 font drawn twice as tall (as in the terminals)
void draw_char(uint32_t x, uint32_t y, char c, uint32_t fg) {
    if (c < 32 || c > 126) c = '?';
    const uint8_t* g = kos::gfx::kFont8x8Basic[c - 32];
    uint8_t top[8], bot[8];
    for (int i = 0; i < 4; ++i) {
        top[2 * i] = top[2 * i + 1] = g[i];
        bot[2 * i] = bot[2 * i + 1] = g[4 + i];
    }
    kos::gfx::Compositor::DrawGlyph8x8(x, y, top, fg, 0);
    kos::gfx::Compositor::DrawGlyph8x8(x, y + 8, bot, fg, 0);
}
uint32_t draw_text(uint32_t x, uint32_t y, const char* s, uint32_t fg, uint32_t max = 0xFFFFu) {
    for (uint32_t i = 0; s && s[i] && i < max; ++i, x += kCharW) draw_char(x, y, s[i], fg);
    return x;
}

// ------------------------------------------------------------------ document

constexpr int kTextMax = 128 * 1024;
constexpr int kMaxLines = 8192;
char g_txt[kTextMax];
int g_len = 0;
int g_ls[kMaxLines + 1];
int g_nl = 1;
int g_cur = 0, g_want = -1, g_top = 0, g_left = 0;
bool g_mod = false;
uint32_t g_gen = 1;
char g_path[128];
char g_elf[136];
char g_args[96];
char g_iobuf[kTextMax];
kcc_project::Manifest g_project{}, g_project_candidate{};
uint32_t g_project_session = 0;
char g_manifest_buf[kcc_project::kManifestMax];
kcc_tree::Tree g_tree;
int g_tree_selected = kcc_tree::kRoot, g_tree_top = 0;
bool g_tree_open = false, g_tree_focus = false;

void reindex() {
    g_nl = 0;
    g_ls[g_nl++] = 0;
    for (int i = 0; i < g_len && g_nl < kMaxLines; ++i)
        if (g_txt[i] == '\n') g_ls[g_nl++] = i + 1;
    g_ls[g_nl] = g_len + 1;
}
int line_of(int pos) {
    int lo = 0, hi = g_nl - 1;
    while (lo < hi) { int mid = (lo + hi + 1) / 2; if (g_ls[mid] <= pos) lo = mid; else hi = mid - 1; }
    return lo;
}
int line_end(int l) { return (l + 1 < g_nl) ? g_ls[l + 1] - 1 : g_len; }
int line_len(int l) { return line_end(l) - g_ls[l]; }

// Undo: inserted or deleted text; consecutive typing is one step
struct Undo { bool ins; int pos, len, off; };
constexpr int kMaxUndo = 2048;
Undo g_undo[kMaxUndo];
int g_nundo = 0;
char g_upool[64 * 1024];
int g_upool_used = 0;

void record(bool ins, int pos, const char* s, int n) {
    if (n <= 0) return;
    if (g_nundo && ins && n == 1 && s[0] != '\n') {
        Undo& u = g_undo[g_nundo - 1];
        if (u.ins && u.pos + u.len == pos && u.off + u.len == g_upool_used &&
            g_upool_used < (int)sizeof(g_upool)) {
            g_upool[g_upool_used++] = s[0]; ++u.len;
            return;
        }
    }
    if (n > (int)sizeof(g_upool)) { g_nundo = 0; g_upool_used = 0; return; }
    if (g_nundo == kMaxUndo || g_upool_used + n > (int)sizeof(g_upool)) { g_nundo = 0; g_upool_used = 0; }
    g_undo[g_nundo] = {ins, pos, n, g_upool_used};
    move_bytes(g_upool + g_upool_used, s, n);
    g_upool_used += n;
    ++g_nundo;
}

char g_msg[128];
uint32_t g_msg_color = kMsgText;
void say(const char* m, uint32_t color = kMsgText) { scopy(g_msg, sizeof(g_msg), m); g_msg_color = color; }

bool ins_text(int pos, const char* s, int n, bool rec = true) {
    if (n <= 0) return false;
    if (g_len + n > kTextMax) { say("The file is too big for the editor", kErrText); return false; }
    move_bytes(g_txt + pos + n, g_txt + pos, g_len - pos);
    move_bytes(g_txt + pos, s, n);
    g_len += n;
    if (rec) record(true, pos, s, n);
    g_mod = true; ++g_gen;
    reindex();
    return true;
}
void del_text(int pos, int n, bool rec = true) {
    if (pos < 0 || n <= 0 || pos + n > g_len) return;
    if (rec) record(false, pos, g_txt + pos, n);
    move_bytes(g_txt + pos, g_txt + pos + n, g_len - pos - n);
    g_len -= n;
    g_mod = true; ++g_gen;
    reindex();
}
void do_undo() {
    if (!g_nundo) { say("Nothing to undo"); return; }
    Undo u = g_undo[--g_nundo];
    if (u.ins) { del_text(u.pos, u.len, false); g_cur = u.pos; }
    else { ins_text(u.pos, g_upool + u.off, u.len, false); g_cur = u.pos + u.len; }
    g_upool_used = u.off;
    g_want = -1;
}

void set_text(const char* s, int n) {
    g_len = 0;
    for (int i = 0; i < n && g_len < kTextMax - 4; ++i) {
        char c = s[i];
        if (c == '\r') continue;
        if (c == '\t') {                       // tabs become spaces (stops of 4)
            int col = 0, j = g_len;
            while (j > 0 && g_txt[j - 1] != '\n') { --j; ++col; }
            do { g_txt[g_len++] = ' '; ++col; } while ((col & 3) && g_len < kTextMax - 4);
            continue;
        }
        g_txt[g_len++] = c;
    }
    reindex();
    g_cur = 0; g_want = -1; g_top = 0; g_left = 0;
    g_nundo = 0; g_upool_used = 0;
    g_mod = false; ++g_gen;
}

// ------------------------------------------------------------------ build output panel

char g_out[16 * 1024];
int g_out_len = 0;
int g_out_ls[256];
int g_out_nl = 0;
bool g_panel = false, g_panel_ok = false;
int g_panel_top = 0, g_panel_sel = -1;
// The mouse wheel moves the view away from the cursor (or the build output's
// selection); a key or a click brings them back into view
bool g_follow_cursor = true, g_follow_panel = true;
char g_panel_title[160];
kcc_diagnostic::Diagnostic g_diags[64];
int g_ndiags = 0, g_diag_cur = -1, g_err_line = -1;
uint32_t g_built_gen = 0;

int out_line_len(int l) {
    int s = g_out_ls[l], e = s;
    while (e < g_out_len && g_out[e] != '\n') ++e;
    return e - s;
}
void index_output() {
    g_out_nl = 0;
    if (!g_out_len) return;
    g_out_ls[g_out_nl++] = 0;
    for (int i = 0; i < g_out_len && g_out_nl < 255; ++i)
        if (g_out[i] == '\n' && i + 1 < g_out_len) g_out_ls[g_out_nl++] = i + 1;
}
bool diag_in_current_document(const kcc_diagnostic::Diagnostic& d) {
    return d.navigable && (!g_project.path[0] || kcc_tree::EqualPath(d.path, g_path));
}

void refresh_error_line() {
    g_err_line = -1;
    for (int d = 0; d < g_ndiags; ++d)
        if (g_diags[d].severity == kcc_diagnostic::Severity::Error &&
            diag_in_current_document(g_diags[d])) {
            g_err_line = g_diags[d].line;
            return;
        }
}

void parse_diags(const char* cwd, const char* root) {
    g_ndiags = 0; g_diag_cur = -1;
    for (int l = 0; l < g_out_nl && g_ndiags < 64; ++l) {
        const int cn = l + 2 < g_out_nl ? out_line_len(l + 2) : 0;
        auto& d = g_diags[g_ndiags];
        if (kcc_diagnostic::Parse(g_out + g_out_ls[l], out_line_len(l),
                                  cn ? g_out + g_out_ls[l + 2] : nullptr, cn,
                                  cwd, root, g_path, l, d)) {
            ++g_ndiags;
            l = d.end_row;
        }
    }
    refresh_error_line();
}

void goto_line_col(int line, int col) {
    if (line >= g_nl) line = g_nl - 1;
    if (line < 0) line = 0;
    if (col > line_len(line)) col = line_len(line);
    g_cur = g_ls[line] + col;
    g_want = -1;
}
void select_diag(int d);
void next_diag() {
    if (!g_ndiags) { say("No diagnostics"); return; }
    select_diag((g_diag_cur + 1) % g_ndiags);
}

// ------------------------------------------------------------------ syntax colours

const char* const kKeywords[] = {
    "if", "else", "while", "for", "do", "switch", "case", "default", "break", "continue",
    "return", "goto", "sizeof", "typedef", "struct", "union", "enum", "static", "extern",
    "const", "volatile", "register", "auto", "inline", "NULL", "true", "false", nullptr
};
const char* const kTypes[] = {
    "int", "char", "short", "long", "void", "unsigned", "signed", "float", "double",
    "size_t", "FILE", "bool", "uint8_t", "uint16_t", "uint32_t", "int8_t", "int16_t",
    "int32_t", "va_list", nullptr
};
bool in_list(const char* const* list, const char* s, int n) {
    for (int i = 0; list[i]; ++i) {
        if ((int)slen(list[i]) != n) continue;
        int k = 0;
        while (k < n && list[i][k] == s[k]) ++k;
        if (k == n) return true;
    }
    return false;
}
bool ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
constexpr int kLineAttr = 1024;
uint32_t g_lcol[kLineAttr];

// Colours one line (into g_lcol when colour); returns whether a /* comment
// is still open at its end.
bool colour_line(const char* s, int n, bool in_comment, bool colour) {
    int first = 0;
    while (first < n && s[first] == ' ') ++first;
    const bool preproc = !in_comment && first < n && s[first] == '#';
    int i = 0;
    while (i < n) {
        uint32_t c = preproc ? kPreproc : kText;
        const int start = i;
        if (in_comment) {
            while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) ++i;
            if (i < n) { i += 2; in_comment = false; }
            c = kComment;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '/') {
            i = n; c = kComment;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2; in_comment = true;
            while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) ++i;
            if (i < n) { i += 2; in_comment = false; }
            c = kComment;
        } else if (s[i] == '"' || s[i] == '\'') {
            const char q = s[i++];
            while (i < n && s[i] != q) { if (s[i] == '\\') ++i; ++i; }
            if (i < n) ++i;
            if (i > n) i = n;
            c = kString;
        } else if (s[i] >= '0' && s[i] <= '9') {
            while (i < n && (ident_char(s[i]) || s[i] == '.')) ++i;
            if (!preproc) c = kNumber;
        } else if (ident_char(s[i])) {
            while (i < n && ident_char(s[i])) ++i;
            if (!preproc) {
                if (in_list(kKeywords, s + start, i - start)) c = kKeyword;
                else if (in_list(kTypes, s + start, i - start)) c = kType;
            }
        } else {
            ++i;
        }
        if (colour) for (int k = start; k < i && k < kLineAttr; ++k) g_lcol[k] = c;
    }
    return in_comment;
}

// ------------------------------------------------------------------ prompts

enum class Prompt : uint8_t { None, Open, SaveAs, Find, GotoLine, Args, Discard };
enum class Pending : uint8_t { None, New, CreateProject, OpenPath, ProjectDocument, Diagnostic, Run };
void open_project_setup(bool reset = true);
void create_project();
uint32_t g_setup_win = 0;
kcc_scaffold::Settings g_setup{};
uint32_t g_setup_field = 0;
bool g_setup_replace = true;
const char* g_setup_error = nullptr;
kos_context_menu_t g_context{};
bool g_context_tree = false, g_context_left = false;

class ProjectSetup final : public BaseSystemComponent {
public:
    ProjectSetup() : BaseSystemComponent("Project setup") {}
    void Bind(uint32_t id) { BindWindow(id); }
    void Render() override;
    bool OnInputEvent(const input::InputEvent& ev) override;
    bool OnCloseRequested() override;
};
ProjectSetup g_setup_ui;
Prompt g_prompt = Prompt::None;
char g_input[128];
uint32_t g_input_overflow = 0;
Pending g_pending = Pending::None;
char g_pending_path[128];
int g_pending_diag = -1;
bool g_help = false;
char g_find[64];
int g_found_len = 0;
char g_clip[8 * 1024];
int g_clip_len = 0;
bool g_last_cut = false;

const char* prompt_label() {
    switch (g_prompt) {
        case Prompt::Open: return "Open: ";
        case Prompt::SaveAs: return "Save as: ";
        case Prompt::Find: return "Find: ";
        case Prompt::GotoLine: return "Go to line: ";
        case Prompt::Args: return "Arguments for Run: ";
        case Prompt::Discard: return "Unsaved changes.  S = save   D = discard   Esc = cancel";
        default: return "";
    }
}
void start_prompt(Prompt p, const char* initial = "") {
    g_prompt = p;
    g_input_overflow = 0;
    scopy(g_input, sizeof(g_input), initial);
}

// Folder for relative names: the current file's, else /home
void base_dir(char* out, uint32_t size) {
    if (!g_path[0]) { scopy(out, size, "/home"); return; }
    scopy(out, size, g_path);
    int cut = -1;
    for (int i = 0; out[i]; ++i) if (out[i] == '/') cut = i;
    if (cut <= 0) scopy(out, size, "/");
    else out[cut] = 0;
}
bool make_path(const char* in, char* out, uint32_t size) {
    while (*in == ' ') ++in;
    if (in[0] == '/') {
        if (slen(in) >= size) return false;
        scopy(out, size, in);
        return true;
    }
    if (in[0] == '.' && in[1] == '/') in += 2;
    if (!in[0]) return false;
    base_dir(out, size);
    const bool slash = slen(out) > 1;
    if (slen(out) + (slash ? 1u : 0u) + slen(in) >= size) return false;
    if (slash) sappend(out, size, "/");
    sappend(out, size, in);
    return true;
}

// Use the full basename so two long source names cannot share an output.
bool make_elf_name() {
    uint32_t n = slen(g_path), base = 0, ext = n;
    for (uint32_t i = 0; i < n; ++i) {
        if (g_path[i] == '/') { base = i + 1; ext = n; }
        else if (g_path[i] == '.') ext = i;
    }
    if (ext <= base || ext + 5 > kcc_project::kPathSize) return false;
    for (uint32_t i = 0; i < ext; ++i) g_elf[i] = g_path[i];
    scopy(g_elf + ext, sizeof(g_elf) - ext, ".elf");
    return true;
}

// ------------------------------------------------------------------ build thread

struct BuildJob {
    int state = 0;            // 0 idle, 1 running, 2 finished
    char cmd[320];
    char cwd[128];
    char out[16 * 1024];
    int32_t rc = 0, code = 0;
    bool run_after = false, project = false;
    uint32_t gen = 0, project_session = 0;
    kcc_project::BuildPlan plan;
};
BuildJob g_job;
int build_state() { return __atomic_load_n(&g_job.state, __ATOMIC_ACQUIRE); }
void set_build_state(int state) { __atomic_store_n(&g_job.state, state, __ATOMIC_RELEASE); }

void build_thread_entry() {
    // kcc runs in its own memory, beside the programs running in terminals
    kos::sys::SetCwd((const int8_t*)g_job.cwd);
    int32_t code = -1;
    g_job.out[0] = 0;
    g_job.rc = kos::sys::RunCommand((const int8_t*)g_job.cmd, (int8_t*)g_job.out, sizeof(g_job.out), &code);
    g_job.code = code;
    set_build_state(2);
    kos::ui::RequestRedraw();
}

// ------------------------------------------------------------------ window and layout

IdeComponent g_ide;
uint32_t g_win = 0;
uint32_t g_run_win = 0;

struct Layout {
    bool ok = false;
    uint32_t cx, cy, cw, ch;
    uint32_t edY, edH, rows;
    uint32_t gutW, textX, cols;
    uint32_t editX, editW, treeW, treeRows;
    uint32_t sbX;                       // scrollbar
    uint32_t panelY, panelH, panelLines;
    uint32_t statusY;
};

enum Btn { B_New, B_Open, B_Save, B_Compile, B_Run, B_Args, B_Help, B_Tree, B_Count };
const char* const kBtnLabel[B_Count] = {"New", "Open", "Save", "Compile", "Run", "Args", "Help", "Tree"};
const char* const kBtnShortcut[B_Count]   = {"", "", "^S", "F5", "F9", "F6", "F1", "F4"};
kos::gfx::Rect g_btn[B_Count];

uint32_t digits(int v) { uint32_t d = 1; while (v >= 10) { v /= 10; ++d; } return d; }

Layout layout() {
    Layout L;
    kos::gfx::WindowDesc d;
    if (!g_win || !kos::ui::GetWindowDesc(g_win, d)) return L;
    const uint32_t tb = kos::ui::TitleBarHeight();
    if (d.w < 200 || d.h < tb + 120) return L;
    L.cx = d.x + 1; L.cy = d.y + tb + 1;
    L.cw = d.w - 2; L.ch = d.h - tb - 2;
    L.statusY = L.cy + L.ch - kStatusH;
    L.edY = L.cy + kToolbarH;
    uint32_t avail = L.statusY - L.edY;
    L.panelH = 0; L.panelLines = 0;
    if (g_panel && g_out_nl) {
        uint32_t lines = (uint32_t)g_out_nl;
        if (lines > 7) lines = 7;
        while (lines > 1 && avail < kPanelHeadH + lines * kLineH + 4 * kLineH) --lines;
        if (avail >= kPanelHeadH + lines * kLineH + 3 * kLineH) {
            L.panelLines = lines;
            L.panelH = kPanelHeadH + lines * kLineH;
        }
    }
    L.panelY = L.statusY - L.panelH;
    L.edH = L.panelY - L.edY;
    L.rows = L.edH / kLineH;
    if (L.rows < 1) L.rows = 1;
    L.gutW = (digits(g_nl) + 2) * kCharW;
    if (L.gutW < 5 * kCharW) L.gutW = 5 * kCharW;
    L.treeW = g_project.path[0] && g_tree_open && L.cw >= 480 ? kTreeWidth : 0;
    L.treeRows = L.edH > kTreeHeadH ? (L.edH - kTreeHeadH) / kLineH : 0;
    if (!L.treeRows) L.treeW = 0;
    L.editX = L.cx + L.treeW;
    L.editW = L.cw - L.treeW;
    L.textX = L.editX + L.gutW + 4;
    L.sbX = L.cx + L.cw - kScrollW;
    L.cols = (L.sbX > L.textX) ? (L.sbX - L.textX) / kCharW : 1;
    if (L.cols < 1) L.cols = 1;
    L.ok = true;
    return L;
}

void keep_cursor_visible(const Layout& L) {
    const int cl = line_of(g_cur), cc = g_cur - g_ls[cl];
    if (cl < g_top) g_top = cl;
    if (cl >= g_top + (int)L.rows) g_top = cl - (int)L.rows + 1;
    if (g_top < 0) g_top = 0;
    if (cc < g_left) g_left = cc;
    if (cc >= g_left + (int)L.cols) g_left = cc - (int)L.cols + 1;
}

void invalidate() {
    if (g_win) kos::ui::InvalidateWindow(g_win);
    g_ide.InvalidateContent();
}

// ------------------------------------------------------------------ commands

bool save_now() {
    if (!g_path[0]) { start_prompt(Prompt::SaveAs, "/home/"); return false; }
    auto* t = kos::sys::table();
    int32_t r = (t && t->writefile) ? t->writefile((const int8_t*)g_path, (const uint8_t*)g_txt, (uint32_t)g_len, 0) : -1;
    if (r == -2) { say("Cannot save in /bin: it holds the system's programs", kErrText); return false; }
    if (r < 0 || (g_len && r != g_len)) { say("Could not save the file", kErrText); return false; }
    g_mod = false;
    char m[160] = "Saved "; sappend(m, sizeof(m), g_path);
    say(m);
    return true;
}

void reset_build_view() {
    g_panel = false; g_out_nl = 0; g_ndiags = 0; g_diag_cur = -1; g_err_line = -1; g_built_gen = 0;
}

void say_manifest_error(kcc_project::Result result) {
    char msg[128] = ".kcc: ";
    if (result.line) {
        char number[12];
        utoa10(result.line, number);
        sappend(msg, sizeof(msg), "line ");
        sappend(msg, sizeof(msg), number);
        sappend(msg, sizeof(msg), ": ");
    }
    sappend(msg, sizeof(msg), result.error);
    say(msg, kErrText);
}

// set_text expands tabs and drops CRs. Verify that opening the entry will not
// silently discard text or lines before we replace the current document.
bool project_text_fits(const char* data, uint32_t size) {
    uint32_t len = 0, col = 0, lines = 1;
    for (uint32_t i = 0; i < size; ++i) {
        const auto c = static_cast<unsigned char>(data[i]);
        if (c == '\r') continue;
        if (c == '\n') { ++lines; ++len; col = 0; }
        else if (c == '\t') { const uint32_t spaces = 4 - (col & 3); len += spaces; col += spaces; }
        else {
            if (c < 32 || c == 127) return false;
            ++len; ++col;
        }
        if (len >= kTextMax - 4 || lines > kMaxLines) return false;
    }
    return true;
}

// FAT32::DirExists only tests name resolution, not the directory bit.
bool project_has_path(kos::fs::Filesystem& fs, const char* path, bool directory = false) {
    char dir[kcc_project::kPathSize];
    scopy(dir, sizeof(dir), path);
    uint32_t split = slen(dir);
    while (split > 0 && dir[split - 1] != '/') --split;
    if (!split) return false;
    dir[split > 1 ? split - 1 : 1] = 0;
    struct Lookup { const char* name; bool directory, found; } lookup{path + split, directory, false};
    const int32_t count = fs.EnumDirV2(reinterpret_cast<const int8_t*>(dir),
        [](const kos::fs::DirEntryV2* e, void* context) {
            auto& match = *static_cast<Lookup*>(context);
            if (!kcc_tree::EqualPath(e->name, match.name) &&
                !kcc_tree::EqualPath(e->shortName, match.name)) return true;
            match.found = e->isDir == match.directory && !(e->attr & 0x08u);
            return false;
        }, &lookup);
    return count >= 0 && lookup.found;
}

bool load_project_text(const char* path, bool keep_output = true) {
    auto* fs = kos::fs::g_fs_ptr;
    uint32_t size = 0;
    const int32_t n = fs && project_has_path(*fs, path) ?
        fs->ReadAt(reinterpret_cast<const int8_t*>(path), 0,
            reinterpret_cast<uint8_t*>(g_iobuf), sizeof(g_iobuf), &size) : -1;
    if (n < 0) { say("Cannot read the project file", kErrText); return false; }
    if (size >= sizeof(g_iobuf) || static_cast<uint32_t>(n) != size ||
        !project_text_fits(g_iobuf, size)) {
        say("Project file is not editable text or exceeds editor limits", kErrText);
        return false;
    }
    scopy(g_path, sizeof(g_path), path);
    set_text(g_iobuf, n);
    if (keep_output) refresh_error_line();
    else reset_build_view();
    g_tree_focus = false;
    say("");
    return true;
}

void load_project(const char* path) {
    if (build_state() != 0) { say("Wait for the current build to finish", kErrText); return; }
    auto* fs = kos::fs::g_fs_ptr;
    uint32_t size = 0;
    const auto* manifest_path = reinterpret_cast<const int8_t*>(path);
    const int32_t n = fs ? fs->ReadAt(manifest_path, 0,
        reinterpret_cast<uint8_t*>(g_manifest_buf), sizeof(g_manifest_buf), &size) : -1;
    if (n < 0) { say("Cannot read .kcc manifest", kErrText); return; }
    if (size > sizeof(g_manifest_buf)) { say(".kcc manifest exceeds 4096 bytes", kErrText); return; }
    if (static_cast<uint32_t>(n) != size) { say("Incomplete .kcc read", kErrText); return; }
    const auto result = kcc_project::Parse(path, g_manifest_buf, size, g_project_candidate);
    if (result.error) { say_manifest_error(result); return; }

    if (!load_project_text(g_project_candidate.entry, false)) return;
    g_project = g_project_candidate;
    ++g_project_session;
    g_tree.Reset(g_project);
    g_tree_selected = kcc_tree::kRoot;
    g_tree_top = 0;
    g_tree_open = true;
    say("Project opened (entry loaded)");
#ifdef KOS_RING3_KCC_TEST
    if (g_project.ring3) {
        kos::lib::serial_write("kcc-test: opened ");
        kos::lib::serial_write(g_project.name);
        kos::lib::serial_write("\n");
    }
#endif
}

void load_path(const char* path) {
    if (slen(path) >= sizeof(g_path)) { say("File path is too long", kErrText); return; }
    // The certificate store (#620) is the kernel's alone
    if (kos::lib::IsCertStorePath(path)) { say("Protected file", kErrText); return; }
    if (kcc_project::IsManifestPath(path)) { load_project(path); return; }
    g_project.path[0] = 0;
    ++g_project_session;
    scopy(g_path, sizeof(g_path), path);
    int32_t n = kos::fs::g_fs_ptr ? kos::fs::g_fs_ptr->ReadFile((const int8_t*)g_path, (uint8_t*)g_iobuf, sizeof(g_iobuf)) : -1;
    if (n < 0) { set_text("", 0); say("New file: it is created when you save"); }
    else {
        set_text(g_iobuf, n);
        if (n >= (int32_t)sizeof(g_iobuf)) say("The file was cut: it is too big for the editor", kErrText);
        else say("");
    }
    reset_build_view();
}

void new_document() {
    static const char kTemplate[] =
        "#include <stdio.h>\n\nint main(void) {\n    printf(\"Hello from KOs!\\n\");\n    return 0;\n}\n";
    g_project.path[0] = 0;
    ++g_project_session;
    g_path[0] = 0;
    set_text(kTemplate, (int)sizeof(kTemplate) - 1);
    g_cur = g_ls[4] + 4;
    reset_build_view();
    say("New program: Run (F9) asks where to save it");
}

void start_build(bool run_after);

void jump_to_diag(int index) {
    if (index < 0 || index >= g_ndiags) return;
    const auto& d = g_diags[index];
    g_panel = true;
    g_panel_sel = d.row;
    g_diag_cur = index;
    if (!d.navigable) { say("Diagnostic is outside the project or has an invalid path", kErrText); return; }
    if (!diag_in_current_document(d)) {
        if (!g_project.path[0] || !ide::IsEditableFile(d.path)) {
            say("Diagnostic file is not editable in this project", kErrText);
            return;
        }
        if (!load_project_text(d.path)) return;
    }
    goto_line_col(d.line, d.col);
#ifdef KOS_RING3_KCC_TEST
    if (g_project.ring3) {
        kos::lib::serial_write("kcc-test: diagnostic ");
        kos::lib::serial_write(g_path);
        kos::lib::serial_write("\n");
    }
#endif
    g_found_len = 0;
    g_tree_focus = false;
    say("");
}

void do_pending() {
    const Pending p = g_pending;
    g_pending = Pending::None;
    switch (p) {
        case Pending::New: new_document(); break;
        case Pending::CreateProject: create_project(); break;
        case Pending::OpenPath: load_path(g_pending_path); break;
        case Pending::ProjectDocument: load_project_text(g_pending_path); break;
        case Pending::Diagnostic: jump_to_diag(g_pending_diag); break;
        case Pending::Run: start_build(true); break;
        default: break;
    }
}

// Runs the pending action, asking first when there are unsaved changes
void guarded(Pending p, const char* path = nullptr) {
    if (path && slen(path) >= sizeof(g_pending_path)) { say("File path is too long", kErrText); return; }
    g_pending = p;
    if (path) scopy(g_pending_path, sizeof(g_pending_path), path);
    if (g_mod) start_prompt(Prompt::Discard);
    else do_pending();
}

// New is a real transient window. Cancel, Escape and the title-bar X
// never touch disk or the current editor buffer.
void close_project_setup() {
    if (!g_setup_win) return;
    const auto id = g_setup_win;
    g_setup_win = 0;
    WindowRegistry::Instance().UnregisterComponent(id);
    CloseWindow(id);
    g_setup_ui.Bind(0);
    SetFocusedWindow(g_win);
    invalidate();
}

void open_project_setup(bool reset) {
    if (build_state() != 0) { say("Wait for the current build to finish", kErrText); return; }
    if (g_setup_win) { BringToFront(g_setup_win); SetFocusedWindow(g_setup_win); return; }
    if (reset) {
        g_setup = {};
        if (kos::kernel::LegacyExecutionEnabled()) {
            scopy(g_setup.parent, sizeof(g_setup.parent), "/home");
            scopy(g_setup.output, sizeof(g_setup.output), "main.elf");
        } else {
            const auto* users = kos::services::GetUserService();
            const auto* actor = users ? users->CurrentUser() : nullptr;
            if (!actor) { say("Sign in to create a protected project", kErrText); return; }
            kos::sys::snprintf(g_setup.parent, sizeof(g_setup.parent), "/home/users/%u", actor->uid);
            scopy(g_setup.output, sizeof(g_setup.output), "main.uelf");
        }
        g_setup_field = 0;
        g_setup_replace = true;
        g_setup_error = nullptr;
    }
    kos::gfx::Rect work{};
    if (!GetWorkArea(work) || work.w < 292 || work.h < 258) {
        say("Not enough space to open New Project", kErrText); return;
    }
    const uint32_t width = work.w < 492 ? work.w : 492;
    g_setup_win = CreateDialogWindow(g_win, width, 258, kPanelBg, "New Project", WF_Closable);
    if (!g_setup_win) { say("Could not open New Project", kErrText); return; }
    g_setup_ui.Bind(g_setup_win);
    if (!WindowRegistry::Instance().RegisterComponent(&g_setup_ui, g_setup_win)) {
        close_project_setup();
        say("Could not register New Project window", kErrText);
        return;
    }
    SetWindowComponent(g_setup_win, &g_setup_ui);
    BringToFront(g_setup_win);
    SetFocusedWindow(g_setup_win);
}

void create_project() {
    if (build_state() != 0) { say("Wait for the current build to finish", kErrText); return; }
    char path[kcc_project::kPathSize] = {};
    if (const char* error = kcc_scaffold::Create(g_setup, path)) {
        g_setup_error = error;
        open_project_setup(false);
        if (!g_setup_win) say(error, kErrText);
        return;
    }
    load_project(path);
    if (kcc_tree::EqualPath(g_project.path, path)) say("Project created (main.c opened)");
}

char* setup_value(uint32_t& cap) {
    switch (g_setup_field) {
        case 0: cap = sizeof(g_setup.name); return g_setup.name;
        case 1: cap = sizeof(g_setup.author); return g_setup.author;
        case 2: cap = sizeof(g_setup.parent); return g_setup.parent;
        default: cap = sizeof(g_setup.output); return g_setup.output;
    }
}

void ProjectSetup::Render() {
    using kos::gfx::Compositor;
    kos::gfx::WindowDesc d;
    if (!GetWindowDesc(g_setup_win, d)) return;
    const uint32_t x = d.x + 1, y = d.y + TitleBarHeight() + 1;
    const uint32_t w = d.w - 2;
    Compositor::FillRect(x, y, w, d.h - TitleBarHeight() - 2, kPanelBg);
    draw_text(x + 10, y + 7, "Project settings", kText);
    const char* labels[] = {"Project name / folder", "Author (optional)", "Parent folder", "Executable"};
    const char* values[] = {g_setup.name, g_setup.author, g_setup.parent, g_setup.output};
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t row = y + 28 + i * 36;
        draw_text(x + 10, row, labels[i], theme::kTextSecondary);
        Compositor::FillRect(x + 9, row + 16, w - 18, 19, g_setup_field == i ? kPanelSel : kBtnBg);
        const uint32_t chars = (w - 30) / kCharW;
        const uint32_t len = slen(values[i]);
        const char* text = values[i] + (len > chars - 1 ? len - (chars - 1) : 0);
        const uint32_t cursor = draw_text(x + 13, row + 17, text, kText, chars);
        if (g_setup_field == i) Compositor::FillRect(cursor, row + 18, 2, 14, kCursor);
    }
    draw_text(x + 10, y + 176, g_setup_error ? g_setup_error : "Creates project.kcc and main.c",
              g_setup_error ? kErrText : kMsgText, (w - 20) / kCharW);
    Compositor::FillRect(x + 10, y + 199, 110, 22, g_setup_field == 4 ? kPanelSel : kBtnBg);
    Compositor::FillRect(x + 128, y + 199, 100, 22, g_setup_field == 5 ? kPanelSel : kBtnBg);
    draw_text(x + 18, y + 202, "Create", kText);
    draw_text(x + 136, y + 202, "Cancel", kText);
    ClearRedrawFlag();
}

bool ProjectSetup::OnInputEvent(const input::InputEvent& ev) {
    if (!g_setup_win) return false;
    bool submit = false;
    if (ev.type == input::EventType::KeyPress) {
        const auto key = static_cast<uint8_t>(ev.key_data.key_code);
        if (key == 27) { close_project_setup(); return true; }
        if (key == 9 || key == 0xF4 || key == 0xF3) {
            g_setup_field = (g_setup_field + (key == 0xF3 ? 5 : 1)) % 6;
            g_setup_replace = true;
        } else if (key == 13 || key == 10) {
            if (g_setup_field == 5) { close_project_setup(); return true; }
            submit = true;
        } else if (g_setup_field < 4) {
            uint32_t cap = 0;
            char* value = setup_value(cap);
            const uint32_t n = slen(value);
            if (key == 8 || key == 127) {
                if (n) value[n - 1] = 0;
                g_setup_replace = false;
            } else if (key == 21) { // Ctrl+U clears the active field.
                value[0] = 0;
                g_setup_replace = false;
            } else if (key >= 32 && key < 127) {
                const uint32_t pos = g_setup_replace ? 0 : n;
                if (pos + 1 < cap) { value[pos] = key; value[pos + 1] = 0; }
                g_setup_replace = false;
            }
        }
    } else if (ev.type == input::EventType::MousePress && ev.mouse_data.changed_button == 1u) {
        kos::gfx::WindowDesc d;
        if (!GetWindowDesc(g_setup_win, d)) return false;
        const int x = ev.mouse_data.x - (int)d.x - 1;
        const int y = ev.mouse_data.y - (int)d.y - (int)TitleBarHeight() - 1;
        if (x >= 9 && x < (int)d.w - 11 && y >= 28 && y < 172) {
            g_setup_field = (y - 28) / 36;
            g_setup_replace = true;
        } else if (y >= 199 && y < 221) {
            if (x >= 10 && x < 120) submit = true;
            if (x >= 128 && x < 228) { close_project_setup(); return true; }
        }
    } else return false;
    if (submit) {
        close_project_setup();
        guarded(Pending::CreateProject);
    } else {
        InvalidateContent();
        InvalidateWindow(g_setup_win);
    }
    return true;
}

bool ProjectSetup::OnCloseRequested() {
    close_project_setup();
    return true;
}

void select_diag(int index) {
    if (index < 0 || index >= g_ndiags) return;
    if (build_state() != 0) { say("Wait for the current build to finish"); return; }
    const auto& d = g_diags[index];
    if (d.navigable && g_project.path[0] && ide::IsEditableFile(d.path) &&
        !diag_in_current_document(d)) {
        g_pending_diag = index;
        guarded(Pending::Diagnostic);
    } else {
        jump_to_diag(index);
    }
}

const char* path_base(const char* path) {
    const char* base = path;
    for (const char* p = path; *p; ++p) if (*p == '/') base = p + 1;
    return base;
}

const char* tree_label(int id) {
    const auto& node = g_tree.Get(id);
    if (id == kcc_tree::kRoot) return g_project.name;
    return node.parent == kcc_tree::kRoot ?
        node.path + slen(g_project.root) + (g_project.root[1] ? 1u : 0u) : path_base(node.path);
}

void tree_toggle(int id) {
    auto& node = g_tree.Get(id);
    if (node.kind == kcc_tree::Kind::Root) { node.expanded = !node.expanded; return; }
    if (node.kind != kcc_tree::Kind::Directory) return;
    if (node.expanded) { node.expanded = false; return; }
    if (!node.listed) {
        if (node.depth >= kcc_tree::kMaxDepth) {
            g_tree.MarkLimited();
            say("Project tree depth limit reached", kErrText);
            return;
        }
        auto* fs = kos::fs::g_fs_ptr;
        struct Scan { int parent, seen; } scan{id, 0};
        const int32_t count = fs && project_has_path(*fs, node.path, true) ?
            fs->EnumDirV2(reinterpret_cast<const int8_t*>(node.path),
            [](const kos::fs::DirEntryV2* e, void* context) {
                auto& scan = *static_cast<Scan*>(context);
                if (kcc_tree::EqualPath(e->name, ".") || kcc_tree::EqualPath(e->name, "..")) return true;
                if (++scan.seen > kcc_tree::kMaxNodes) { g_tree.MarkLimited(); return false; }
                if (!(e->attr & 0x08u)) g_tree.AppendEntry(scan.parent, e->name, e->isDir, e->size);
                return true;
            }, &scan) : -1;
        if (count < 0) { say("Could not list the project directory", kErrText); return; }
        node.listed = true;
    }
    node.expanded = true;
}

void tree_activate(int id) {
    const auto& node = g_tree.Get(id);
    if (node.kind == kcc_tree::Kind::Root || node.kind == kcc_tree::Kind::Directory) {
        tree_toggle(id);
    } else if (node.kind == kcc_tree::Kind::Text) {
        if (kcc_tree::EqualPath(node.path, g_path)) g_tree_focus = false;
        else guarded(Pending::ProjectDocument, node.path);
    } else {
        uint32_t size = node.size;
        uint8_t dummy = 0;
        auto* fs = kos::fs::g_fs_ptr;
        const auto* path = reinterpret_cast<const int8_t*>(node.path);
        const bool known = node.size_known || (fs && project_has_path(*fs, node.path) &&
            fs->ReadAt(path, 0, &dummy, 0, &size) >= 0);
        char msg[128] = "Read-only asset: ";
        sappend(msg, sizeof(msg), path_base(node.path));
        if (known) {
            char bytes[12];
            utoa10(size, bytes);
            sappend(msg, sizeof(msg), " (");
            sappend(msg, sizeof(msg), bytes);
            sappend(msg, sizeof(msg), " bytes)");
        } else sappend(msg, sizeof(msg), " (unavailable)");
        say(msg, known ? kMsgText : kErrText);
    }
}

int tree_row(const int* rows, int count) {
    for (int i = 0; i < count; ++i) if (rows[i] == g_tree_selected) return i;
    g_tree_selected = kcc_tree::kRoot;
    return 0;
}

void tree_scroll(int delta, int rows, int count) {
    int max = count > rows ? count - rows : 0;
    g_tree_top += delta;
    if (g_tree_top < 0) g_tree_top = 0;
    if (g_tree_top > max) g_tree_top = max;
}

void tree_visibility() {
    if (!g_project.path[0]) return;
    g_tree_open = !g_tree_open;
    g_tree_focus = g_tree_open;
}

bool tree_key(uint8_t c, const Layout& L) {
    if (!L.treeW || !g_tree_focus) return false;
    int rows[kcc_tree::kMaxNodes];
    const int count = g_tree.Visible(rows), page = static_cast<int>(L.treeRows);
    int index = tree_row(rows, count);
    auto& node = g_tree.Get(g_tree_selected);
    switch (c) {
        case 27: case 9: g_tree_focus = false; return true; // Esc, Tab: back to editor
        case 0xF3: --index; break; // up
        case 0xF4: ++index; break; // down
        case 0xF1: index -= page; break;
        case 0xF2: index += page; break;
        case 0xF7: index = 0; break; // home
        case 0xF8: index = count - 1; break; // end
        case 0xF5: // left: close folder or go to parent
            if (node.expanded) tree_toggle(g_tree_selected);
            else if (node.parent != kcc_tree::kNone) g_tree_selected = node.parent;
            index = tree_row(rows, count);
            break;
        case 0xF6: // right: open folder or select first child
            if (node.kind == kcc_tree::Kind::Root || node.kind == kcc_tree::Kind::Directory) {
                if (!node.expanded) tree_toggle(g_tree_selected);
                else if (node.first != kcc_tree::kNone) ++index;
            }
            break;
        case '\n': case '\r': case ' ': tree_activate(g_tree_selected); return true;
        default: return c >= 32 && c < 127; // don't type into the document while the tree has focus
    }
    if (index < 0) index = 0;
    if (index >= count) index = count - 1;
    g_tree_selected = rows[index];
    if (index < g_tree_top) g_tree_top = index;
    if (index >= g_tree_top + page) g_tree_top = index - page + 1;
    return true;
}

void start_build(bool run_after) {
    if (build_state() != 0) { say("A build is already running"); return; }
    const bool project = g_project.path[0] != 0;
    if (project) {
        char home[kcc_project::kPathSize] = {};
        const auto* users = kos::services::GetUserService();
        if (const auto* actor = users ? users->CurrentUser() : nullptr)
            kos::sys::snprintf(home, sizeof(home), "/home/users/%u", actor->uid);
        const auto* error = kcc_project::PlanBuild(g_project, run_after, g_job.plan, home[0] ? home : nullptr);
        if (error) { say(error, kErrText); return; }
        // an example's program goes to the user's home: make it if it is not there yet
        if (home[0]) {
            const uint32_t hl = slen(home);
            bool in_home = true;
            for (uint32_t i = 0; i < hl && in_home; ++i) in_home = g_job.plan.output[i] == home[i];
            if (in_home && g_job.plan.output[hl] == '/' &&
                kos::fs::WithMountedFilesystem([](kos::fs::Filesystem& disk, void* raw) -> int32_t {
                    const auto* dir = static_cast<const char*>(raw);
                    if (disk.DirExists(dir)) return 0;
                    if (!disk.DirExists("/home/users") && disk.Mkdir("/home/users", 0) != 0) return -1;
                    return disk.Mkdir(dir, 0);
                }, home) != 0) {
                say("Could not create your folder for the program", kErrText);
                return;
            }
        }
        auto* fs = kos::fs::g_fs_ptr;
        if (run_after && (!fs || (g_job.plan.cwd[1] && !project_has_path(*fs, g_job.plan.cwd, true)))) {
            say("Project run.cwd is not a directory", kErrText);
            return;
        }
    }
    const bool reopen = project && g_mod && kcc_project::IsManifestPath(g_path);
    if (g_mod || !g_path[0]) {
        if (!g_path[0]) { g_pending = run_after ? Pending::Run : Pending::None; start_prompt(Prompt::SaveAs, "/home/"); return; }
        if (!save_now()) return;
    }
    if (reopen) {
        say("Manifest saved. Reopen it before compiling or running", kErrText);
        return;
    }
    if (project) {
        scopy(g_job.cmd, sizeof(g_job.cmd), g_job.plan.compile);
        scopy(g_job.cwd, sizeof(g_job.cwd), g_project.root);
    } else {
        if (!make_elf_name()) { say("Output path is too long", kErrText); return; }
        scopy(g_job.cmd, sizeof(g_job.cmd), "/bin/kcc.elf -o");
        if (!kcc_project::AppendCommandArg(g_job.cmd, 255, g_elf) ||
            !kcc_project::AppendCommandArg(g_job.cmd, 255, g_path)) {
            say("Build command exceeds 254 bytes or contains invalid characters", kErrText);
            return;
        }
        base_dir(g_job.cwd, sizeof(g_job.cwd));
        scopy(g_job.plan.output, sizeof(g_job.plan.output), g_elf);
    }
    g_job.run_after = run_after;
    g_job.project = project;
    g_job.project_session = g_project_session;
    g_job.gen = g_gen;
    set_build_state(1);
    uint32_t tid = kos::process::ThreadManagerAPI::CreateSystemThread(
        (void*)build_thread_entry, kos::process::THREAD_SYSTEM_SERVICE, 32 * 1024,
        kos::process::PRIORITY_NORMAL, "ide-build");
    if (!tid) { set_build_state(0); say("Could not start the build", kErrText); return; }
    say("Compiling...");
}

void launch_program(const kcc_project::BuildPlan* plan = nullptr) {
    if (!kos::kernel::LegacyExecutionEnabled() && (!plan || !g_project.ring3)) {
        say("Protected mode: use a project with target=ring3 and a .uelf output", kErrText);
        return;
    }
    char dir[kcc_project::kPathSize], run[128] = {};
    if (!plan) {
        base_dir(dir, sizeof(dir));
        if (!kcc_project::AppendCommandArg(run, sizeof(run), g_elf) ||
            (g_args[0] && slen(run) + 1u + slen(g_args) >= sizeof(run))) {
            say("Run command exceeds 127 bytes", kErrText);
            return;
        }
        if (g_args[0]) { sappend(run, sizeof(run), " "); sappend(run, sizeof(run), g_args); }
    }

    kos::console::ThreadedShell* sh = nullptr;
    kos::gfx::WindowDesc d;
    if (g_run_win && kos::ui::GetWindowDesc(g_run_win, d)) {
        sh = kos::console::ThreadedShellAPI::ShellForWindow(g_run_win);
        if (sh && sh->IsRunningCommand()) sh = nullptr;     // still busy: use another one
    }
    if (sh) {
        if (kos::ui::GetWindowState(g_run_win) == WindowState::Minimized) kos::ui::RestoreWindow(g_run_win);
        kos::ui::BringToFront(g_run_win);
        kos::ui::SetFocusedWindow(g_run_win);
    } else {
        g_run_win = kos::services::WindowManager::SpawnTerminal(false);
        sh = g_run_win ? kos::console::ThreadedShellAPI::ShellForWindow(g_run_win) : nullptr;
    }
    if (!sh) { say("Could not open a terminal to run the program", kErrText); return; }
    const bool queued = !plan ? sh->QueueProgram(run, dir)
        : g_project.ring3 ? sh->QueueIsolatedKcc(plan->run, plan->cwd)
                          : sh->QueueProgram(plan->run, plan->cwd);
    if (!queued) { say("Could not queue the program in the terminal", kErrText); return; }
    char m[160] = "Running ";
    sappend(m, sizeof(m), plan ? plan->output : g_elf);
    sappend(m, sizeof(m), " in a terminal");
    say(m);
}

void finish_build() {
    // Switching documents within the same project does not retarget the job.
    // Leaving the project (or changing a single-file target) drops its UI result and auto-run.
    if (g_job.project_session != g_project_session || (!g_job.project && g_job.gen != g_gen)) return;
    g_out_len = 0;
    for (; g_out_len < (int)sizeof(g_out) - 1 && g_job.out[g_out_len]; ++g_out_len) g_out[g_out_len] = g_job.out[g_out_len];
    g_out[g_out_len] = 0;
    if (g_job.rc == -1) { scopy(g_out, sizeof(g_out), "kcc was not found in /bin\n"); g_out_len = (int)slen(g_out); }
    index_output();
    parse_diags(g_job.cwd, g_job.project ? g_job.cwd : nullptr);
    g_panel = true; g_panel_top = 0; g_panel_sel = -1;
    g_panel_ok = (g_job.rc == 0 && g_job.code == 0);
#ifdef KOS_RING3_KCC_TEST
    if (g_job.project && g_project.ring3)
        kos::lib::serial_write(g_panel_ok ? "kcc-test: build ok\n" : "kcc-test: build failed\n");
#endif
    if (g_panel_ok) {
        scopy(g_panel_title, sizeof(g_panel_title), "Build OK: ");
        sappend(g_panel_title, sizeof(g_panel_title), g_job.project ? g_job.plan.output : g_elf);
        if (!g_job.project) g_built_gen = g_job.gen;
        say("");
        if (g_job.run_after) launch_program(g_job.project ? &g_job.plan : nullptr);
    } else {
        scopy(g_panel_title, sizeof(g_panel_title), "Build failed");
        g_built_gen = 0;
        say("");
        // Preserve the familiar automatic jump, but only within this document.
        // Opening another file is an explicit click or F8, so it cannot discard edits.
        if (g_prompt == Prompt::None && !g_mod)
            for (int i = 0; i < g_ndiags; ++i)
                if (g_diags[i].severity == kcc_diagnostic::Severity::Error &&
                    diag_in_current_document(g_diags[i])) {
                    jump_to_diag(i);
                    break;
                }
    }
}

void run_program() {
    if (build_state() != 0) { say("A build is running"); return; }
    if (!g_project.path[0] && !g_mod && g_path[0] && g_built_gen == g_gen) { launch_program(); return; }
    start_build(true);
}

void prompt_run_args() {
    if (g_project.path[0]) say("Set project arguments with run.arg in the manifest");
    else start_prompt(Prompt::Args, g_args);
}

void cut_line() {
    const int l = line_of(g_cur);
    const int s = g_ls[l], e = (l + 1 < g_nl) ? g_ls[l + 1] : g_len;
    if (s == e) return;
    if (!g_last_cut) g_clip_len = 0;
    const int n = e - s;
    if (g_clip_len + n > (int)sizeof(g_clip)) { say("Too much text to cut at once", kErrText); return; }
    move_bytes(g_clip + g_clip_len, g_txt + s, n);
    g_clip_len += n;
    del_text(s, n);
    g_cur = s; g_want = -1;
}

void find_next(int from) {
    const int n = (int)slen(g_find);
    if (!n) return;
    for (int pass = 0; pass < 2; ++pass) {
        const int start = pass ? 0 : from;
        const int end = pass ? from : g_len;
        for (int i = start; i + n <= g_len && i < end + n; ++i) {
            int k = 0;
            while (k < n && g_txt[i + k] == g_find[k]) ++k;
            if (k == n) {
                g_cur = i; g_want = -1; g_found_len = n;
                if (pass) say("Search wrapped to the beginning");
                return;
            }
        }
    }
    char m[100] = "Not found: "; sappend(m, sizeof(m), g_find);
    say(m, kErrText);
}

void insert_newline() {
    const int l = line_of(g_cur);
    int indent = 0;
    while (g_ls[l] + indent < g_cur && g_txt[g_ls[l] + indent] == ' ') ++indent;
    int p = g_cur - 1;
    while (p >= g_ls[l] && g_txt[p] == ' ') --p;
    if (p >= g_ls[l] && g_txt[p] == '{') indent += 4;
    if (indent > 120) indent = 120;
    char buf[124];
    buf[0] = '\n';
    for (int i = 0; i < indent; ++i) buf[1 + i] = ' ';
    if (ins_text(g_cur, buf, indent + 1)) g_cur += indent + 1;
}

void insert_char(char c) {
    if (c == '}') {                          // on a blank line: one level back
        const int l = line_of(g_cur);
        bool blank = true;
        for (int i = g_ls[l]; i < g_cur; ++i) if (g_txt[i] != ' ') blank = false;
        if (blank && g_cur - g_ls[l] >= 4) { del_text(g_cur - 4, 4); g_cur -= 4; }
    }
    if (ins_text(g_cur, &c, 1)) ++g_cur;
}

void accept_prompt() {
    const Prompt p = g_prompt;
    g_prompt = Prompt::None;
    if (g_input_overflow) {
        g_pending = Pending::None;
        say("Input is too long", kErrText);
        return;
    }
    switch (p) {
        case Prompt::Open: {
            if (!g_input[0]) break;
            char path[128];
            if (!make_path(g_input, path, sizeof(path))) { say("Invalid or too long file path", kErrText); break; }
            guarded(Pending::OpenPath, path);
            break;
        }
        case Prompt::SaveAs: {
            if (!g_input[0] || g_input[slen(g_input) - 1] == '/') { say("Write a file name, like /home/prog.c", kErrText); g_pending = Pending::None; break; }
            char path[128], previous[128];
            if (!make_path(g_input, path, sizeof(path)) || kcc_project::IsManifestPath(path)) {
                say("Invalid source path (use .c, .h or .txt)", kErrText);
                g_pending = Pending::None;
                break;
            }
            scopy(previous, sizeof(previous), g_path);
            scopy(g_path, sizeof(g_path), path);
            if (save_now()) do_pending();
            else { scopy(g_path, sizeof(g_path), previous); g_pending = Pending::None; }
            break;
        }
        case Prompt::Find:
            scopy(g_find, sizeof(g_find), g_input);
            find_next(g_cur);
            break;
        case Prompt::GotoLine: {
            int v = 0;
            for (int i = 0; g_input[i] >= '0' && g_input[i] <= '9'; ++i) v = v * 10 + (g_input[i] - '0');
            if (v > 0) goto_line_col(v - 1, 0);
            break;
        }
        case Prompt::Args:
            scopy(g_args, sizeof(g_args), g_input);
            say(g_args[0] ? "Run (F9) passes these arguments" : "Run (F9) passes no arguments");
            break;
        default: break;
    }
}

bool prompt_key(uint8_t c) {
    if (g_prompt == Prompt::Discard) {
        if (c == 's' || c == 'S') {
            g_prompt = Prompt::None;
            if (!g_path[0]) { start_prompt(Prompt::SaveAs, "/home/"); return true; }
            if (save_now()) do_pending(); else g_pending = Pending::None;
        } else if (c == 'd' || c == 'D') {
            g_prompt = Prompt::None;
            // The new document clears g_mod on success. If opening a project
            // fails, keep the old document and its dirty state.
            do_pending();
        } else if (c == 27) {
            g_prompt = Prompt::None;
            g_pending = Pending::None;
        }
        return true;
    }
    const uint32_t n = slen(g_input);
    if (c == '\n' || c == '\r') accept_prompt();
    else if (c == 27) { g_prompt = Prompt::None; g_pending = Pending::None; }
    else if (c == 8 || c == 127) {
        if (g_input_overflow) --g_input_overflow;
        else if (n) g_input[n - 1] = 0;
    } else if (c >= 32 && c < 127) {
        if (n + 1 < sizeof(g_input)) { g_input[n] = (char)c; g_input[n + 1] = 0; }
        else if (g_input_overflow < 0xFFFFFFFFu) ++g_input_overflow;
    }
    return true;
}

void button(Btn b) {
    switch (b) {
        case B_New: open_project_setup(); break;
        case B_Open: start_prompt(Prompt::Open); break;
        case B_Save: save_now(); break;
        case B_Compile: start_build(false); break;
        case B_Run: run_program(); break;
        case B_Args: prompt_run_args(); break;
        case B_Tree: tree_visibility(); break;
        case B_Help: g_help = true; break;
        default: break;
    }
}

bool edit_key(uint8_t c, const Layout& L) {
    const int l = line_of(g_cur), col = g_cur - g_ls[l];
    bool cut = false;
    switch (c) {
        case 0xF3: case 0xF4: case 0xF1: case 0xF2: {        // Up Down PgUp PgDn
            if (g_want < 0) g_want = col;
            int step = (c == 0xF3 || c == 0xF4) ? 1 : (int)L.rows - 1;
            if (step < 1) step = 1;
            int nl = (c == 0xF3 || c == 0xF1) ? l - step : l + step;
            if (nl < 0) nl = 0;
            if (nl >= g_nl) nl = g_nl - 1;
            g_cur = g_ls[nl] + (g_want < line_len(nl) ? g_want : line_len(nl));
            if (c == 0xF1) g_top -= step;
            if (c == 0xF2) g_top += step;
            if (g_top > g_nl - 1) g_top = g_nl - 1;
            if (g_top < 0) g_top = 0;
            g_last_cut = false;
            return true;
        }
        case 0xF5: if (g_cur > 0) --g_cur; g_want = -1; break;          // Left
        case 0xF6: if (g_cur < g_len) ++g_cur; g_want = -1; break;      // Right
        case 0xF7: {                                                     // Home
            int first = 0;
            while (first < line_len(l) && g_txt[g_ls[l] + first] == ' ') ++first;
            g_cur = g_ls[l] + (col == first ? 0 : first);
            g_want = -1;
            break;
        }
        case 0xF8: g_cur = line_end(l); g_want = -1; break;             // End
        case 0xF9: if (g_cur < g_len) del_text(g_cur, 1); g_want = -1; break;   // Delete
        case 8: case 127: if (g_cur > 0) { del_text(g_cur - 1, 1); --g_cur; } g_want = -1; break;
        case '\n': case '\r': insert_newline(); g_want = -1; break;
        case '\t': {
            const char sp[4] = {' ', ' ', ' ', ' '};
            const int n = 4 - (col & 3);
            if (ins_text(g_cur, sp, n)) g_cur += n;
            g_want = -1;
            break;
        }
        case 0xE1: g_help = true; break;                                 // F1
        case 0xE2: case 19: save_now(); break;                           // F2, Ctrl+S
        case 0xE3: case 15: start_prompt(Prompt::Open); break;         // F3, Ctrl+O
        case 0xE5: start_build(false); break;                            // F5
        case 0xE6: prompt_run_args(); break;            // F6
        case 0xE7: case 14:                                              // F7, Ctrl+N
            if (!g_find[0]) start_prompt(Prompt::Find, "");
            else find_next(g_cur + 1);
            break;
        case 0xE8: next_diag(); break;                                   // F8
        case 0xE9: run_program(); break;                                 // F9
        case 6: start_prompt(Prompt::Find, g_find); break;               // Ctrl+F
        case 7: start_prompt(Prompt::GotoLine, ""); break;               // Ctrl+G
        case 26: do_undo(); break;                                       // Ctrl+Z
        case 11: cut_line(); cut = true; break;                          // Ctrl+K
        case 21: if (g_clip_len && ins_text(g_cur, g_clip, g_clip_len)) g_cur += g_clip_len; g_want = -1; break;
        case 27: if (g_panel) { g_panel = false; g_panel_sel = -1; } break;
        default:
            if (c >= 32 && c < 127) { insert_char((char)c); g_want = -1; }
            else return false;
            break;
    }
    g_last_cut = cut;
    return true;
}

// ------------------------------------------------------------------ drawing

uint32_t button_width(Btn b) {
    return (slen(kBtnLabel[b]) + (kBtnShortcut[b][0] ? slen(kBtnShortcut[b]) + 1 : 0)) * kCharW + 12;
}

void draw_button(uint32_t x, uint32_t y, Btn b) {
    const uint32_t w = button_width(b);
    const uint32_t h = kToolbarH - 6;
    kos::gfx::Compositor::FillRect(x, y, w, h, kBtnBg);
    kos::gfx::Compositor::FillRect(x, y, w, 1, kBtnBorder);
    kos::gfx::Compositor::FillRect(x, y + h - 1, w, 1, theme::kBorder);
    uint32_t tx = draw_text(x + 6, y + 2, kBtnLabel[b], kBtnText);
    if (kBtnShortcut[b][0]) draw_text(tx + kCharW, y + 2, kBtnShortcut[b], kBtnKey);
    g_btn[b] = {x, y, w, h};
}

static const char* const kEditorMenu[] = {
    "Save file", "Compile", "Run", "Find", "Cut line", "Paste", "New file (standalone)"
};
static const char* const kTreeMenu[] = {
    "Open / toggle / details", "Copy path", "Refresh project tree", "Compile project", "Run project"
};

void context_action(int row) {
    if (g_context_tree) {
        switch (row) {
            case 0: tree_activate(g_tree_selected); break;
            case 1:
                scopy(g_clip, sizeof(g_clip), g_tree.Get(g_tree_selected).path);
                g_clip_len = slen(g_clip);
                g_last_cut = false;
                say("Path copied (paste in editor with Ctrl+U)");
                break;
            case 2:
                g_tree.Reset(g_project);
                g_tree_selected = kcc_tree::kRoot;
                g_tree_top = 0;
                g_tree_focus = true;
                say("Project tree refreshed");
                break;
            case 3: button(B_Compile); break;
            case 4: button(B_Run); break;
        }
    } else {
        switch (row) {
            case 0: button(B_Save); break;
            case 1: button(B_Compile); break;
            case 2: button(B_Run); break;
            case 3: start_prompt(Prompt::Find, g_find); break;
            case 4: edit_key(11, layout()); break;
            case 5: edit_key(21, layout()); break;
            case 6: guarded(Pending::New); break;
        }
    }
}

void draw_context_menu(const Layout& L) {
    using kos::gfx::Compositor;
    const auto& m = g_context;
    const auto* labels = g_context_tree ? kTreeMenu : kEditorMenu;
    const int x = L.cx + m.x, y = L.cy + m.y, h = m.rows * m.row_height;
    Compositor::FillRect(x, y, m.width, h, theme::kBorder);
    Compositor::FillRect(x + 1, y + 1, m.width - 2, h - 2, kPanelBg);
    for (int i = 0; i < m.rows; ++i) {
        const int top = y + i * m.row_height;
        if (i == m.hover) Compositor::FillRect(x + 2, top + 2, m.width - 4, m.row_height - 4, kPanelSel);
        draw_text(x + 8, top + (m.row_height - 16) / 2, labels[i], kText, (m.width - 16) / kCharW);
    }
}

bool context_input(const input::InputEvent& ev, const Layout& L) {
    using input::EventType;
    if (!g_context.open && (g_help || g_prompt != Prompt::None)) return false;
    if (ev.type == EventType::KeyPress && g_context.open) {
        const uint8_t key = ev.key_data.key_code;
        if (key == 27) kos_menu_close(&g_context);
        else if (key == 10 || key == 13) {
            const int row = g_context.hover;
            kos_menu_close(&g_context);
            context_action(row);
        } else if (key == 0xF3 || key == 0xF4) {
            const int d = key == 0xF3 ? -1 : 1;
            const int n = g_context.rows;
            g_context.hover = g_context.hover < 0 ? (d < 0 ? n - 1 : 0) : (g_context.hover + n + d) % n;
        }
        return true;
    }
    if (ev.type != EventType::MousePress && ev.type != EventType::MouseRelease &&
        ev.type != EventType::MouseMove) return false;
    const int mx = ev.mouse_data.x, my = ev.mouse_data.y;
    const int x = mx - (int)L.cx, y = my - (int)L.cy;
    const uint8_t button_bit = ev.mouse_data.changed_button;
    if (ev.type == EventType::MousePress && button_bit == 2u) {
        kos_menu_close(&g_context);
        if (ev.mouse_data.buttons & 1u) return true;
        if (x < 0 || x >= (int)L.cw || my < (int)L.edY || my >= (int)(L.edY + L.edH))
            return false;
        g_context_tree = L.treeW && x < (int)L.treeW;
        if (g_context_tree) {
            int rows[kcc_tree::kMaxNodes];
            const int count = g_tree.Visible(rows);
            const int row = my < (int)(L.edY + kTreeHeadH) ? -1 :
                g_tree_top + (my - (int)(L.edY + kTreeHeadH)) / (int)kLineH;
            g_tree_selected = row >= 0 && row < count ? rows[row] : kcc_tree::kRoot;
            g_tree_focus = true;
        } else {
            g_tree_focus = false;
            if (mx < (int)L.sbX) {
                int line = g_top + (my - (int)L.edY) / (int)kLineH;
                if (line >= g_nl) line = g_nl - 1;
                const int col = mx < (int)L.textX ? 0 :
                    g_left + (mx - (int)L.textX + (int)kCharW / 2) / (int)kCharW;
                goto_line_col(line, col);
                g_found_len = 0;
            }
        }
        const int rows = g_context_tree ? sizeof(kTreeMenu) / sizeof(*kTreeMenu) :
                                         sizeof(kEditorMenu) / sizeof(*kEditorMenu);
        const int row_height = L.ch >= (uint32_t)(22 * rows) ? 22 : 16;
        if (kos_menu_open(&g_context, x, y, L.cw < 210 ? L.cw : 210,
                          row_height, rows, L.cw, L.ch)) {
            BringToFront(g_win);
            SetFocusedWindow(g_win);
        }
        return true;
    }
    if (ev.type == EventType::MouseRelease && button_bit == 1u && g_context_left) {
        g_context_left = false;
        if (g_context.open) context_action(kos_menu_release(&g_context, x, y));
        return true;
    }
    if (!g_context.open) return false;
    const int row = kos_menu_item_at(&g_context, x, y);
    if (ev.type == EventType::MouseMove) g_context.hover = row;
    if (ev.type == EventType::MousePress && button_bit == 1u) {
        g_context_left = true;
        if (row < 0) kos_menu_close(&g_context);
        else g_context.pressed = g_context.hover = row;
    }
    return true;
}

void draw_help(const Layout& L) {
    static const char* const lines[] = {
        "KOs IDE - write, compile and run C programs",
        "",
        "F5        Compile with kcc. Click an error to go to it",
        "F9        Run in a terminal; projects always rebuild",
        "F6        Arguments for the program",
        "F8        Next diagnostic          Esc    close the output",
        "Ctrl+S    Save                Ctrl+O Open",
        "Ctrl+F    Find   F7 next      Ctrl+G Go to line",
        "Ctrl+Z    Undo                Ctrl+K Cut line  Ctrl+U Paste",
        "",
        "hola.c is compiled to hola.elf next to it,",
        "never into /bin: it holds the system's programs.",
        "Closing the window keeps the text for next time.",
        "",
        "Press a key or click to continue.",
        nullptr
    };
    uint32_t n = 0; while (lines[n]) ++n;
    uint32_t bw = 62 * kCharW, bh = (n + 2) * kLineH;
    if (bw > L.cw - 20) bw = L.cw - 20;
    if (bh > L.ch - 20) bh = L.ch - 20;
    const uint32_t bx = L.cx + (L.cw - bw) / 2, by = L.cy + (L.ch - bh) / 2;
    kos::gfx::Compositor::DrawDropShadow(bx, by, bw, bh);
    kos::gfx::Compositor::FillRect(bx, by, bw, bh, theme::kSurfaceRaised);
    kos::gfx::Compositor::FillRect(bx, by, bw, 1, theme::kAccent);
    for (uint32_t i = 0; i < n; ++i)
        draw_text(bx + 12, by + kLineH / 2 + i * kLineH, lines[i], i == 0 ? theme::kAccentHover : theme::kTextPrimary,
                  (bw - 24) / kCharW);
}

void draw_tree(const Layout& L) {
    if (!L.treeW) return;
    using kos::gfx::Compositor;
    const uint32_t right = L.editX - 1, stripX = right - kScrollW;
    const uint32_t body = L.edY + kTreeHeadH;
    Compositor::FillRect(L.cx, L.edY, L.treeW, L.edH, kPanelBg);
    Compositor::FillRect(right, L.edY, 1, L.edH, theme::kBorder);
    Compositor::FillRect(L.cx, L.edY, L.treeW - 1, kTreeHeadH - 1, kBarBg);
    draw_text(L.cx + 6, L.edY + 2, g_tree.Limited() ? "PROJECT (limited)" : "PROJECT",
              g_tree_focus ? theme::kAccentHover : theme::kTextSecondary);
    draw_text(right - 31, L.edY + 2, "[-]", kBtnKey);
    int rows[kcc_tree::kMaxNodes];
    const int count = g_tree.Visible(rows);
    tree_scroll(0, static_cast<int>(L.treeRows), count);
    for (uint32_t r = 0; r < L.treeRows && g_tree_top + static_cast<int>(r) < count; ++r) {
        const int id = rows[g_tree_top + r];
        const auto& node = g_tree.Get(id);
        const uint32_t y = body + r * kLineH;
        const bool dir = node.kind == kcc_tree::Kind::Root || node.kind == kcc_tree::Kind::Directory;
        const bool active = !dir && kcc_tree::EqualPath(g_path, node.path);
        if (id == g_tree_selected)
            Compositor::FillRect(L.cx + 1, y, stripX - L.cx - 1, kLineH, g_tree_focus ? kPanelSel : kCurLineBg);
        const uint32_t x = L.cx + 5 + node.depth * kCharW;
        draw_char(x, y, dir ? (node.expanded ? '-' : '+') : active ? '>' : node.kind == kcc_tree::Kind::Asset ? '#' : ' ',
                  active ? theme::kAccentHover : kBtnKey);
        file_browser_names::DrawLabel(tree_label(id), (stripX - x - 2 * kCharW) / kCharW,
            [=](unsigned col, uint32_t cp) {
                const auto accent = file_browser_names::LatinAccent(cp);
                const auto at = x + (2u + col) * kCharW;
                const auto fg = active ? theme::kAccentHover : kText;
                draw_char(at, y, accent.base ? accent.base : static_cast<char>(cp), fg);
                if (accent.mark) {
                    const uint8_t mark[8] = {
                        static_cast<uint8_t>(accent.mark == 1 ? 0x10 : accent.mark == 2 ? 0x2c : 0x24),
                        static_cast<uint8_t>(accent.mark == 1 ? 0x08 : accent.mark == 2 ? 0x1a : 0),
                    };
                    Compositor::DrawGlyph8x8(at, y, mark, fg, 0);
                }
            });
    }
    if (count > static_cast<int>(L.treeRows)) {
        Compositor::FillRect(stripX, body, kScrollW, L.edH - kTreeHeadH, kScrollBg);
        const uint32_t h = L.edH - kTreeHeadH;
        const uint32_t raw = h * L.treeRows / count;
        const uint32_t thumb = raw < 8 ? 8 : raw;
        const uint32_t y = body + (h - thumb) * g_tree_top / (count - L.treeRows);
        Compositor::FillRect(stripX + 2, y, kScrollW - 4, thumb, kScrollFg);
    }
}

bool tree_click(int x, int y, const Layout& L) {
    if (!L.treeW || x < static_cast<int>(L.cx) || x >= static_cast<int>(L.editX) ||
        y < static_cast<int>(L.edY) || y >= static_cast<int>(L.edY + L.edH)) return false;
    g_tree_focus = true;
    if (y < static_cast<int>(L.edY + kTreeHeadH)) {
        if (x >= static_cast<int>(L.editX - 34)) tree_visibility();
        return true;
    }
    int rows[kcc_tree::kMaxNodes];
    const int count = g_tree.Visible(rows);
    const int relative_y = y - static_cast<int>(L.edY + kTreeHeadH);
    if (x >= static_cast<int>(L.editX - kScrollW - 1)) {
        const int page = static_cast<int>(L.treeRows);
        tree_scroll(relative_y < static_cast<int>(L.edH - kTreeHeadH) / 2 ? -page : page, page, count);
        return true;
    }
    const int row = g_tree_top + relative_y / static_cast<int>(kLineH);
    if (row < count && relative_y / static_cast<int>(kLineH) < static_cast<int>(L.treeRows)) {
        const int id = rows[row];
        const auto& node = g_tree.Get(id);
        const bool dir = node.kind == kcc_tree::Kind::Root || node.kind == kcc_tree::Kind::Directory;
        const bool activate = id == g_tree_selected || (dir && x < static_cast<int>(L.cx + 21 + node.depth * kCharW));
        g_tree_selected = id;
        if (activate) tree_activate(id);
    }
    return true;
}

#ifdef KOS_VFAT_READ_TEST
#include "vfat_kcc_probe.hpp"
#endif
}  // namespace

// ------------------------------------------------------------------ component

bool IdeComponent::IsModified() const { return g_mod; }
void IdeComponent::Load(const char* path) { load_path(path); InvalidateContent(); }
void IdeComponent::OnWindowResized(uint32_t, uint32_t) { InvalidateContent(); }

void IdeComponent::Render() {
    Layout L = layout();
    if (!L.ok) return;
    using kos::gfx::Compositor;
    if (g_follow_cursor) keep_cursor_visible(L);
    if (g_top > g_nl - (int)L.rows) g_top = g_nl - (int)L.rows;
    if (g_top < 0) g_top = 0;

    // Toolbar
    Compositor::FillRect(L.cx, L.cy, L.cw, kToolbarH, kBarBg);
    Compositor::FillRect(L.cx, L.cy + kToolbarH - 1, L.cw, 1, theme::kBorder);
    uint32_t bx = L.cx + 4;
    const uint32_t by = L.cy + 3;
    for (int b = 0; b < B_Count; ++b) {
        if (b == B_Tree && !g_project.path[0]) { g_btn[b] = {}; continue; }
        if (b == B_Compile || b == B_Help) bx += 8;
        if (bx + button_width((Btn)b) > L.cx + L.cw) { g_btn[b] = {}; continue; }
        draw_button(bx, by, (Btn)b);
        bx += g_btn[b].w + 4;
    }
    {
        char name[160];
        scopy(name, sizeof(name), g_project.path[0] ? g_project.name : (g_path[0] ? g_path : "(untitled)"));
        if (g_mod) sappend(name, sizeof(name), " *");
        const uint32_t room = (L.cx + L.cw > bx + 16) ? (L.cx + L.cw - bx - 16) / kCharW : 0;
        uint32_t len = slen(name);
        const char* shown = name;
        if (len > room) {
            if (g_project.path[0]) {
                name[room] = 0;
                if (g_mod && room) name[room - 1] = '*';
            } else shown = name + (len - room);
        }
        if (room) draw_text(L.cx + L.cw - 8 - slen(shown) * kCharW, by + 2, shown, g_mod ? kMsgText : theme::kTextSecondary);
    }

    // Editor
    draw_tree(L);
    Compositor::FillRect(L.editX, L.edY, L.editW, L.edH, kEdBg);
    Compositor::FillRect(L.editX, L.edY, L.gutW, L.edH, kGutterBg);
    bool in_comment = false;
    for (int l = 0; l < g_top && l < g_nl; ++l) in_comment = colour_line(g_txt + g_ls[l], line_len(l), in_comment, false);
    const int cl = line_of(g_cur), cc = g_cur - g_ls[cl];
    for (uint32_t r = 0; r < L.rows; ++r) {
        const int l = g_top + (int)r;
        if (l >= g_nl) break;
        const uint32_t y = L.edY + r * kLineH;
        if (l == cl) Compositor::FillRect(L.editX + L.gutW, y, L.sbX - L.editX - L.gutW, kLineH, kCurLineBg);
        char num[12]; utoa10((uint32_t)l + 1, num);
        if (l == g_err_line) Compositor::FillRect(L.editX, y, L.gutW, kLineH, kGutterErr);
        draw_text(L.editX + L.gutW - (slen(num) + 1) * kCharW, y, num,
                  l == g_err_line ? 0xFFFFFFFFu : (l == cl ? kGutterCur : kGutterFg));
        const char* s = g_txt + g_ls[l];
        const int n = line_len(l);
        in_comment = colour_line(s, n < kLineAttr ? n : kLineAttr, in_comment, true);
        for (int c = g_left; c < n && c - g_left < (int)L.cols; ++c) {
            const uint32_t x = L.textX + (uint32_t)(c - g_left) * kCharW;
            if (g_found_len && g_ls[l] + c >= g_cur && g_ls[l] + c < g_cur + g_found_len)
                Compositor::FillRect(x, y, kCharW, kLineH, kFoundBg);
            if (s[c] != ' ') draw_char(x, y, s[c], c < kLineAttr ? g_lcol[c] : kText);
        }
    }
    // Cursor
    if (g_prompt == Prompt::None && !(L.treeW && g_tree_focus) && cl >= g_top && cl < g_top + (int)L.rows && cc >= g_left) {
        const uint32_t x = L.textX + (uint32_t)(cc - g_left) * kCharW;
        if (x < L.sbX) Compositor::FillRect(x, L.edY + (uint32_t)(cl - g_top) * kLineH, 2, kLineH, kCursor);
    }
    // Scrollbar
    Compositor::FillRect(L.sbX, L.edY, kScrollW, L.edH, kScrollBg);
    if (g_nl > (int)L.rows) {
        uint32_t th = L.edH * L.rows / (uint32_t)g_nl;
        if (th < 12) th = 12;
        const uint32_t ty = L.edY + (L.edH - th) * (uint32_t)g_top / (uint32_t)(g_nl - (int)L.rows > 0 ? g_nl - (int)L.rows : 1);
        Compositor::FillRect(L.sbX + 2, ty, kScrollW - 4, th, kScrollFg);
    }

    // Build output
    if (L.panelH) {
        const uint32_t hb = g_panel_ok ? kOkBg : kFailBg;
        Compositor::FillRect(L.cx, L.panelY, L.cw, kPanelHeadH, hb);
        draw_text(L.cx + 6, L.panelY + 1, g_panel_title, 0xFFFFFFFFu, (L.cw - 200) / kCharW);
        const char* hint = g_ndiags ? "F8 next   Esc close" : "Esc close";
        draw_text(L.cx + L.cw - (slen(hint) + 1) * kCharW, L.panelY + 1, hint, 0xFFE5E7EBu);
        if (g_panel_sel >= 0 && g_follow_panel) {
            if (g_panel_sel < g_panel_top) g_panel_top = g_panel_sel;
            if (g_panel_sel >= g_panel_top + (int)L.panelLines) g_panel_top = g_panel_sel - (int)L.panelLines + 1;
        }
        if (g_panel_top > g_out_nl - (int)L.panelLines) g_panel_top = g_out_nl - (int)L.panelLines;
        if (g_panel_top < 0) g_panel_top = 0;
        const uint32_t py = L.panelY + kPanelHeadH;
        Compositor::FillRect(L.cx, py, L.cw, L.panelLines * kLineH, kPanelBg);
        for (uint32_t r = 0; r < L.panelLines; ++r) {
            const int l = g_panel_top + (int)r;
            if (l >= g_out_nl) break;
            const uint32_t y = py + r * kLineH;
            if (l == g_panel_sel) Compositor::FillRect(L.cx, y, L.cw, kLineH, kPanelSel);
            const char* s = g_out + g_out_ls[l];
            const int n = out_line_len(l);
            for (int c = 0; c < n && (uint32_t)(c + 2) * kCharW < L.cw; ++c)
                if (s[c] != ' ') draw_char(L.cx + 6 + (uint32_t)c * kCharW, y, s[c] == '\t' ? ' ' : s[c], kPanelText);
        }
    }

    // Status bar: prompt, message or position
    Compositor::FillRect(L.cx, L.statusY, L.cw, kStatusH, kStatusBg);
    const uint32_t sy = L.statusY + 1;
    if (g_prompt != Prompt::None) {
        const uint32_t right = L.cx + L.cw - 4;
        uint32_t x = draw_text(L.cx + 6, sy, prompt_label(), kMsgText, (right - L.cx - 6) / kCharW);
        if (g_prompt != Prompt::Discard && x + kCharW <= right) {
            const uint32_t available = (right - x) / kCharW - 1;
            const uint32_t len = slen(g_input);
            const char* visible = g_input + (len > available ? len - available : 0);
            x = draw_text(x, sy, visible, 0xFFFFFFFFu, available);
            Compositor::FillRect(x, sy, kCharW, kLineH, kCursor);
        }
    } else {
        const char* m = g_msg;
        char busy[96];
        if (build_state() == 1) {
            scopy(busy, sizeof(busy), "Compiling...");
            m = busy;
        }
        draw_text(L.cx + 6, sy, m, (build_state() == 1) ? kMsgText : g_msg_color, (L.cw - 180) / kCharW);
        char pos[48] = "Ln ", num[12];
        utoa10((uint32_t)cl + 1, num); sappend(pos, sizeof(pos), num);
        sappend(pos, sizeof(pos), ", Col ");
        utoa10((uint32_t)cc + 1, num); sappend(pos, sizeof(pos), num);
        draw_text(L.cx + L.cw - (slen(pos) + 1) * kCharW, sy, pos, theme::kTextPrimary);
    }

    if (g_help) draw_help(L);
    if (g_context.open) draw_context_menu(L);
    ClearRedrawFlag();
}

bool IdeComponent::OnInputEvent(const input::InputEvent& ev) {
    if (g_setup_win) {
        SetFocusedWindow(g_setup_win);
        return true;
    }
    Layout L = layout();
    if (!L.ok) return false;
    if (ev.type == input::EventType::KeyPress || ev.type == input::EventType::MousePress)
        g_follow_cursor = g_follow_panel = true;
    if (context_input(ev, L)) { InvalidateContent(); return true; }
    if (ev.type == input::EventType::KeyPress) {
        const uint8_t c = (uint8_t)(ev.key_data.key_code & 0xFFu);
        if (!c) return false;
        g_found_len = 0;
        if (g_help) { g_help = false; InvalidateContent(); return true; }
        if (g_prompt != Prompt::None) { prompt_key(c); InvalidateContent(); return true; }
        g_msg[0] = 0;
        if (c == 0xE4 && g_project.path[0]) { tree_visibility(); InvalidateContent(); return true; } // F4
        const bool handled = tree_key(c, L) || edit_key(c, L);
        if (handled) InvalidateContent();
        return handled;
    }
    if (ev.type == input::EventType::MouseScroll) {
        // Three lines a notch, in the part under the pointer
        if (g_prompt != Prompt::None || g_help || g_context.open || !ev.scroll_data.dy) return false;
        const int mx = ev.scroll_data.x, my = ev.scroll_data.y;
        const int delta = -3 * ev.scroll_data.dy;
        if (my < (int)L.edY || my >= (int)L.statusY) return false;
        if (L.panelH && my >= (int)L.panelY) {
            g_follow_panel = false;
            g_panel_top += delta;      // Render keeps it in range
        } else if (L.treeW && mx < (int)L.editX) {
            int rows[kcc_tree::kMaxNodes];
            tree_scroll(delta, static_cast<int>(L.treeRows), g_tree.Visible(rows));
        } else {
            g_follow_cursor = false;
            g_top += delta;            // Render keeps it in range
        }
        InvalidateContent();
        return true;
    }

    if (ev.type != input::EventType::MousePress || ev.mouse_data.changed_button != 1u) return false;
    const int mx = ev.mouse_data.x, my = ev.mouse_data.y;
    if (g_help) { g_help = false; InvalidateContent(); return true; }
    auto in = [](int x, int y, const kos::gfx::Rect& r) {
        return x >= (int)r.x && x < (int)(r.x + r.w) && y >= (int)r.y && y < (int)(r.y + r.h);
    };
    for (int b = 0; b < B_Count; ++b) {
        if (in(mx, my, g_btn[b])) {
            if (g_prompt != Prompt::None && g_prompt != Prompt::Discard) g_prompt = Prompt::None;
            if (g_prompt == Prompt::None) { g_msg[0] = 0; button((Btn)b); }
            InvalidateContent();
            return true;
        }
    }
    if (g_prompt == Prompt::Discard) return true;
    if (g_prompt == Prompt::None && tree_click(mx, my, L)) { InvalidateContent(); return true; }
    // Output panel: a click on a message line goes to its error
    if (L.panelH && my >= (int)(L.panelY + kPanelHeadH) && my < (int)L.statusY) {
        const int l = g_panel_top + (my - (int)(L.panelY + kPanelHeadH)) / (int)kLineH;
        for (int d = 0; d < g_ndiags; ++d) {
            const int first = g_diags[d].row;
            const int last = g_diags[d].end_row;
            if (l >= first && l <= last) { select_diag(d); break; }
        }
        InvalidateContent();
        return true;
    }
    // Scrollbar: a page up or down
    if (mx >= (int)L.sbX && my >= (int)L.edY && my < (int)(L.edY + L.edH)) {
        const int half = (int)(L.edY + L.edH / 2);
        g_top += (my < half) ? -(int)L.rows : (int)L.rows;
        if (g_top > g_nl - (int)L.rows) g_top = g_nl - (int)L.rows;
        if (g_top < 0) g_top = 0;
        const int cl = line_of(g_cur);
        if (cl < g_top || cl >= g_top + (int)L.rows) goto_line_col(g_top, 0);
        InvalidateContent();
        return true;
    }
    // Text: place the cursor
    if (my >= (int)L.edY && my < (int)(L.edY + L.rows * kLineH) && mx >= (int)L.editX && mx < (int)L.sbX) {
        g_tree_focus = false;
        if (g_prompt != Prompt::None) g_prompt = Prompt::None;
        int l = g_top + (my - (int)L.edY) / (int)kLineH;
        if (l >= g_nl) l = g_nl - 1;
        int col = (mx < (int)L.textX) ? 0 : g_left + (mx - (int)L.textX + (int)kCharW / 2) / (int)kCharW;
        goto_line_col(l, col);
        g_found_len = 0;
        InvalidateContent();
        return true;
    }
    return false;
}

void IdeComponent::Service() {
    if (build_state() == 2) {
        finish_build();
        set_build_state(0);
        invalidate();
    }
}

// ------------------------------------------------------------------ window management

namespace ide {

#ifdef KOS_VFAT_READ_TEST
bool ProbeDocument(const char* path, char first) {
    for (unsigned i = 0;; ++i) {
        if (path[i] != g_path[i]) return false;
        if (!path[i]) return g_len > 0 && g_txt[0] == first;
    }
}
#endif

bool CanOpenPath(const char* path) {
    return path && slen(path) < sizeof(g_path) && slen(path) < sizeof(g_pending_path);
}

bool IsEditableFile(const char* name) {
    if (kcc_project::IsManifestPath(name)) return true;
    const char* dot = nullptr;
    for (const char* p = name; p && *p; ++p) if (*p == '.') dot = p;
    if (!dot) return false;
    char ext[5] = {0};
    for (int i = 0; i < 4 && dot[1 + i]; ++i) ext[i] = lower(dot[1 + i]);
    return (ext[0] == 'c' && !ext[1]) || (ext[0] == 'h' && !ext[1]) ||
           (ext[0] == 't' && ext[1] == 'x' && ext[2] == 't' && !ext[3]);
}

void Open(const char* path) {
    kos::gfx::WindowDesc d;
    const bool exists = g_win && kos::ui::GetWindowDesc(g_win, d);
    if (!exists) {
        const auto& fb = kos::gfx::GetInfo();
        uint32_t w = 800, h = 560;
        if (fb.width && w > fb.width - 40) w = fb.width - 40;
        if (fb.height && h > fb.height - 80) h = fb.height - 80;
        g_win = kos::ui::CreateWindow(kos::ui::kAutoCoord, kos::ui::kAutoCoord, w, h, kEdBg, "IDE");
        if (!g_win) return;
        g_ide.Bind(g_win);
        kos::ui::WindowRegistry::Instance().RegisterComponent(&g_ide, g_win);
        kos::ui::SetWindowComponent(g_win, &g_ide);
        static bool s_first = true;
        if (s_first && !path) new_document();
        s_first = false;
    } else if (kos::ui::GetWindowState(g_win) == WindowState::Minimized) {
        kos::ui::RestoreWindow(g_win);
    }
    kos::ui::BringToFront(g_win);
    kos::ui::SetFocusedWindow(g_win);
    if (g_setup_win) {
        BringToFront(g_setup_win);
        SetFocusedWindow(g_setup_win);
        return;
    }
    if (path && path[0]) {
        bool same = true;
        for (uint32_t i = 0; path[i] || g_path[i]; ++i) if (lower(path[i]) != lower(g_path[i])) { same = false; break; }
        if (!same || g_project.path[0]) guarded(Pending::OpenPath, path);
    }
    invalidate();
}

void Service() {
    kos::gfx::WindowDesc d;
    if (g_setup_win && !GetWindowDesc(g_setup_win, d)) close_project_setup();
    if (g_setup_win && GetFocusedWindow() == g_win) SetFocusedWindow(g_setup_win);
    if (g_context.open && GetFocusedWindow() != g_win) {
        kos_menu_close(&g_context);
        g_context_left = false;
        invalidate();
    }
    if (g_context_left) {
        int mx, my; uint8_t buttons;
        kos::ui::GetMouseState(mx, my, buttons);
        if (!(buttons & 1u)) {
            g_context_left = false;
            kos_menu_close(&g_context);
            invalidate();
        }
    }
    if (g_win && !kos::ui::GetWindowDesc(g_win, d)) {   // closed: the text stays for next time
        kos::ui::WindowRegistry::Instance().UnregisterComponent(g_win);
        g_win = 0;
        g_help = false;
        kos_menu_close(&g_context);
        g_prompt = Prompt::None;
    }
    g_ide.Service();     // a build may finish after the window was closed
#ifdef KOS_VFAT_READ_TEST
    run_vfat_kcc_probe();
#endif
}

}  // namespace ide

}}  // namespace kos::ui
