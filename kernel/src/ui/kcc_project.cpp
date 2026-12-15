#include <ui/kcc_project.hpp>

namespace kos::ui::kcc_project {
namespace {

struct Span { const char* data; uint32_t size; };

char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; }
bool Space(char c) { return c == ' ' || c == '\t'; }
uint32_t Length(const char* s) {
    uint32_t i = 0;
    while (s && s[i]) ++i;
    return i;
}
Span Trim(Span s) {
    while (s.size && Space(*s.data)) { ++s.data; --s.size; }
    while (s.size && Space(s.data[s.size - 1])) --s.size;
    return s;
}
bool Equals(Span s, const char* key) {
    if (s.size != Length(key)) return false;
    for (uint32_t i = 0; i < s.size; ++i) if (s.data[i] != key[i]) return false;
    return true;
}
bool Extension(Span s, const char* ext) {
    const uint32_t len = Length(ext);
    if (s.size <= len || s.data[s.size - len - 1] != '.') return false;
    for (uint32_t i = 0; i < len; ++i) if (Lower(s.data[s.size - len + i]) != ext[i]) return false;
    return true;
}
bool NameChar(char c) {
    c = Lower(c);
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}
bool ShortPath(Span s) {
    if (!s.size) return false;
    uint32_t base = 0, ext = 0;
    bool dot = false;
    for (uint32_t i = 0; i < s.size; ++i) {
        const char c = s.data[i];
        if (c == '/') {
            if (!base || (dot && !ext)) return false;
            base = ext = 0; dot = false;
        } else if (c == '.') {
            if (!base || dot) return false;
            dot = true;
        } else {
            if (!NameChar(c)) return false;
            if (dot ? ++ext > 3 : ++base > 8) return false;
        }
    }
    return base && (!dot || ext);
}
bool Copy(char* out, uint32_t capacity, Span s) {
    if (s.size >= capacity) return false;
    for (uint32_t i = 0; i < s.size; ++i) out[i] = s.data[i];
    out[s.size] = 0;
    return true;
}
bool Resolve(char* out, const char* root, Span relative, bool allow_root = false) {
    const uint32_t base = Length(root);
    if (allow_root && Equals(relative, ".")) return Copy(out, kPathSize, {root, base});
    const uint32_t join = base == 1 ? 0u : 1u;
    if (!ShortPath(relative) || base + join + relative.size >= kPathSize) return false;
    Copy(out, kPathSize, {root, base});
    if (join) out[base] = '/';
    return Copy(out + base + join, kPathSize - base - join, relative);
}
enum Field { Format, Name, Author, Entry, Output, Cwd, Dir, Asset, Arg, Unknown };
Field FieldFor(Span s) {
    constexpr const char* keys[] = {"format", "name", "author", "entry", "output", "run.cwd",
                                    "tree.dir", "asset", "run.arg"};
    for (uint32_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i)
        if (Equals(s, keys[i])) return static_cast<Field>(i);
    return Unknown;
}

}  // namespace

bool IsManifestPath(const char* path) {
    return path && Extension({path, Length(path)}, "kcc");
}

const char* PlanBuild(const Manifest& project, bool run_after, BuildPlan& out) {
    auto append = [](char* dst, uint32_t capacity, const char* text) {
        const auto n = Length(dst);
        return Copy(dst + n, capacity - n, {text, Length(text)});
    };
    out.compile[0] = out.run[0] = 0;
    if (!append(out.compile, sizeof(out.compile), "/bin/kcc.elf -o ") ||
        !append(out.compile, sizeof(out.compile), project.output) ||
        !append(out.compile, sizeof(out.compile), " ") ||
        !append(out.compile, sizeof(out.compile), project.entry))
        return "Project compile command exceeds 255 bytes";
    Copy(out.output, sizeof(out.output), {project.output, Length(project.output)});
    Copy(out.cwd, sizeof(out.cwd), {project.cwd, Length(project.cwd)});
    if (!run_after) return nullptr;

    if (!append(out.run, sizeof(out.run), project.output))
        return "Project run command exceeds 127 bytes";
    for (uint32_t i = 0; i < project.arg_count; ++i) {
        bool quote = false;
        for (const char* p = project.args[i]; *p; ++p) {
            if (*p == '"' || *p == '\t') return "run.arg cannot contain quotes or tabs";
            if (*p == ' ') quote = true;
        }
        // RunCommand removes double quotes while preserving spaces inside them.
        if (!append(out.run, sizeof(out.run), quote ? " \"" : " ") ||
            !append(out.run, sizeof(out.run), project.args[i]) ||
            (quote && !append(out.run, sizeof(out.run), "\"")))
            return "Project run command exceeds 127 bytes";
    }
    return nullptr;
}

Result Parse(const char* path, const char* data, uint32_t size, Manifest& out) {
    const uint32_t length = Length(path);
    if (length < 2 || length >= kPathSize || path[0] != '/' || !IsManifestPath(path) ||
        !ShortPath({path + 1, length - 1})) return {"Invalid .kcc path (FAT 8.3)", 0};
    if (!data || !size) return {"Empty .kcc manifest", 0};
    if (size > kManifestMax) return {".kcc manifest exceeds 4096 bytes", 0};
    uint32_t split = length - 1;
    while (path[split] != '/') --split;
    Copy(out.path, sizeof(out.path), {path, length});
    Copy(out.root, sizeof(out.root), {path, split ? split : 1u});
    out.author[0] = 0;
    out.dir_count = out.asset_count = out.arg_count = 0;
    uint32_t seen = 0, line = 0;
    for (uint32_t pos = 0; pos < size;) {
        const uint32_t start = pos;
        while (pos < size && data[pos] != '\n') ++pos;
        uint32_t end = pos;
        if (pos < size) ++pos;
        if (end > start && data[end - 1] == '\r') --end;
        ++line;
        for (uint32_t i = start; i < end; ++i) {
            const auto c = static_cast<unsigned char>(data[i]);
            if ((c < 32 && c != '\t') || c == 127) return {"Invalid character in .kcc manifest", line};
        }
        const Span row = Trim({data + start, end - start});
        if (!row.size || row.data[0] == '#') continue;
        uint32_t eq = 0;
        while (eq < row.size && row.data[eq] != '=') ++eq;
        if (eq == row.size) return {"Expected key=value", line};
        const Field field = FieldFor(Trim({row.data, eq}));
        const Span val = Trim({row.data + eq + 1, row.size - eq - 1});
        if (field == Unknown) return {"Unknown .kcc field", line};
        if (!val.size) return {"Empty .kcc field", line};
        if (field <= Cwd) {
            const uint32_t bit = 1u << field;
            if (seen & bit) return {"Duplicate .kcc field", line};
            seen |= bit;
        }
        switch (field) {
            case Format: if (!Equals(val, "1")) return {"Unsupported .kcc format", line}; break;
            case Name: if (!Copy(out.name, sizeof(out.name), val)) return {"Project name is too long", line}; break;
            case Author: if (!Copy(out.author, sizeof(out.author), val)) return {"Author is too long", line}; break;
            case Entry:
                if (!Extension(val, "c") || !Resolve(out.entry, out.root, val))
                    return {"Entry must be a relative 8.3 .c path", line};
                break;
            case Output:
                if (!Extension(val, "elf") || !Resolve(out.output, out.root, val))
                    return {"Output must be a relative 8.3 .elf path", line};
                break;
            case Cwd:
                if (!Resolve(out.cwd, out.root, val, true)) return {"Invalid run.cwd (relative 8.3 path)", line};
                break;
            case Dir:
                if (out.dir_count == kMaxDirs) return {"Too many tree.dir entries", line};
                if (!Resolve(out.dirs[out.dir_count], out.root, val)) return {"Invalid tree.dir (relative 8.3 path)", line};
                ++out.dir_count; break;
            case Asset:
                if (out.asset_count == kMaxAssets) return {"Too many asset entries", line};
                if (!Resolve(out.assets[out.asset_count], out.root, val)) return {"Invalid asset (relative 8.3 path)", line};
                ++out.asset_count; break;
            case Arg:
                if (out.arg_count == kMaxArgs) return {"Too many run.arg entries", line};
                if (!Copy(out.args[out.arg_count], kArgSize, val)) return {"run.arg is too long", line};
                ++out.arg_count; break;
            default: break;
        }
    }
    constexpr uint32_t required = (1u << Format) | (1u << Name) | (1u << Entry) |
                                  (1u << Output) | (1u << Cwd);
    if ((seen & required) != required) return {"Required: format, name, entry, output, run.cwd", 0};
    return {nullptr, 0};
}

}  // namespace kos::ui::kcc_project
