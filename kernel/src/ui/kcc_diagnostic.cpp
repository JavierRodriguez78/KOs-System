#include <ui/kcc_diagnostic.hpp>
#include <fs/vfat_name.hpp>

namespace kos::ui::kcc_diagnostic {
namespace {

constexpr int kPathSize = kcc_project::kPathSize;


bool parts(char* out, int& used, const char* src, int size) {
    for (int i = 0; i < size;) {
        if (src[i] == '/') { ++i; continue; }
        const int start = i;
        while (i < size && src[i] != '/') {
            const auto c = static_cast<unsigned char>(src[i++]);
            if (c < 32 || c == 127 || c == '\\' || c == ':') return false;
        }
        const int n = i - start;
        if (n == 1 && src[start] == '.') continue;
        if (n == 2 && src[start] == '.' && src[start + 1] == '.') {
            if (used == 1) return false;
            while (used > 1 && out[used - 1] != '/') --used;
            if (used > 1) --used;
            continue;
        }
        if (!kos::fs::vfat::ValidateComponent(src + start, n) ||
            used + (used > 1 ? 1 : 0) + n >= kPathSize) return false;
        if (used > 1) out[used++] = '/';
        for (int p = start; p < i; ++p) out[used++] = src[p];
    }
    out[used] = 0;
    return true;
}

int length(const char* s) {
    int n = 0;
    while (s && s[n]) ++n;
    return n;
}

bool normalize(const char* src, int size, const char* cwd, char* out) {
    if (!size) return false;
    int used = 1;
    out[0] = '/';
    if (src[0] != '/' && (!cwd || cwd[0] != '/' || !parts(out, used, cwd, length(cwd)))) return false;
    return parts(out, used, src, size) && used > 1;
}

bool matches(const char* path, const char* root, bool subtree) {
    if (!root || root[0] != '/') return false;
    if (subtree && !root[1]) return path[0] == '/' && path[1] != 0;
    const int n = length(root);
    const int pn = length(path);
    if (pn < n || (subtree ? path[n] != '/' : path[n] != 0)) return false;
    return kos::fs::vfat::Equal(root, path, n);
}

bool prefix(const char* text, int n, const char* word) {
    for (int i = 0; word[i]; ++i) if (i >= n || text[i] != word[i]) return false;
    return true;
}

} // namespace

bool Parse(const char* text, int n, const char* caret, int cn, const char* cwd,
           const char* root, const char* standalone, int row, Diagnostic& out) {
    int p = 0;
    while (p < n && text[p] != ':') ++p;
    const int path_size = p++;
    if (!path_size || p >= n || text[p] < '0' || text[p] > '9') return false;
    int line = 0;
    while (p < n && text[p] >= '0' && text[p] <= '9') {
        if (line > 214748364 || (line == 214748364 && text[p] > '7')) return false;
        line = line * 10 + (text[p++] - '0');
    }
    if (line < 1 || p >= n || text[p++] != ':') return false;
    while (p < n && text[p] == ' ') ++p;
    if (prefix(text + p, n - p, "error:")) out.severity = Severity::Error;
    else if (prefix(text + p, n - p, "warning:")) out.severity = Severity::Warning;
    else if (prefix(text + p, n - p, "note:")) out.severity = Severity::Note;
    else return false;

    if (!normalize(text, path_size, cwd, out.path)) out.path[0] = 0;
    char single[kPathSize];
    out.navigable = out.path[0] && (root ? matches(out.path, root, true) :
        (normalize(standalone, length(standalone), cwd, single) && matches(out.path, single, false)));
    out.line = line - 1;
    out.col = 0;
    out.row = out.end_row = row;
    // KCC prints two margin spaces before the caret. Match the editor's
    // four-column tab stops, excluding that margin.
    if (cn >= 3 && caret[0] == ' ' && caret[1] == ' ') {
        int i = 2, col = 0;
        for (; i < cn && (caret[i] == ' ' || caret[i] == '\t'); ++i)
            col += caret[i] == '\t' ? 4 - (col & 3) : 1;
        if (i < cn && caret[i] == '^' && (i + 1 == cn || (i + 2 == cn && caret[i + 1] == '\r'))) {
            out.col = col;
            out.end_row = row + 2;
        }
    }
    return true;
}

} // namespace kos::ui::kcc_diagnostic
