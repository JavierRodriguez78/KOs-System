#include <ui/kcc_project.hpp>
#include <fs/vfat_name.hpp>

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
bool RelativePath(Span s) {
    namespace vfat = kos::fs::vfat;
    if (!s.size) return false;
    for (uint32_t start = 0;;) {
        uint32_t end = start;
        while (end < s.size && s.data[end] != '/') ++end;
        const auto* part = reinterpret_cast<const kos::common::int8_t*>(s.data + start);
        if (!vfat::ValidateComponent(part, end - start) || vfat::Reserved(part, end - start))
            return false; // includes empty components, "." and ".."
        if (end == s.size) return true;
        start = end + 1;
    }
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
    if (!RelativePath(relative) || base + join + relative.size >= kPathSize) return false;
    Copy(out, kPathSize, {root, base});
    if (join) out[base] = '/';
    return Copy(out + base + join, kPathSize - base - join, relative);
}
enum Field { Format, Name, Author, Entry, Output, Cwd, Dir, Asset, Arg, Target, Unknown };
Field FieldFor(Span s) {
    constexpr const char* keys[] = {"format", "name", "author", "entry", "output", "run.cwd",
                                    "tree.dir", "asset", "run.arg", "target"};
    for (uint32_t i = 0; i < sizeof(keys) / sizeof(*keys); ++i)
        if (Equals(s, keys[i])) return static_cast<Field>(i);
    return Unknown;
}

}  // namespace

bool IsManifestPath(const char* path) {
    return path && Extension({path, Length(path)}, "kcc");
}

bool AppendCommandArg(char* dst, uint32_t capacity, const char* text) {
    const uint32_t start = Length(dst), n = Length(text);
    bool quote = !n;
    for (const char* p = text; *p; ++p) {
        if (*p == '"' || static_cast<unsigned char>(*p) < 32 || *p == 127) return false;
        if (*p == ' ') quote = true;
    }
    const uint32_t need = (start ? 1u : 0u) + n + (quote ? 2u : 0u);
    if (start + need >= capacity) return false;
    uint32_t used = start;
    if (start) dst[used++] = ' ';
    if (quote) dst[used++] = '"';
    for (uint32_t i = 0; i < n; ++i) dst[used++] = text[i];
    if (quote) dst[used++] = '"';
    dst[used] = 0;
    return true;
}

const char* PlanBuild(const Manifest& project, bool run_after, BuildPlan& out, const char* home) {
    const auto offset = Length(project.root) + (project.root[1] ? 1u : 0u);
    char entry[kPathSize + 2], output[kPathSize + 2], target[kPathSize];
    // Compile from the project directory with bounded, relative arguments.
    // The leading "./" makes files starting with '-' ordinary operands.
    entry[0] = output[0] = '.'; entry[1] = output[1] = '/';
    if (!Copy(entry + 2, sizeof(entry) - 2, {project.entry + offset, Length(project.entry + offset)}) ||
        !Copy(output + 2, sizeof(output) - 2, {project.output + offset, Length(project.output + offset)}) ||
        !Copy(target, sizeof(target), {project.output, Length(project.output)}))
        return "Invalid project build paths";
    constexpr const char* shared = "/home/examples";
    const uint32_t shared_len = Length(shared);
    bool in_examples = Length(project.root) >= shared_len &&
                       (project.root[shared_len] == 0 || project.root[shared_len] == '/');
    for (uint32_t i = 0; in_examples && i < shared_len; ++i)
        if (Lower(project.root[i]) != shared[i]) in_examples = false;
    if (project.ring3 && home && home[0] == '/' && in_examples) {
        const char* name = project.output;
        for (const char* p = project.output; *p; ++p) if (*p == '/') name = p + 1;
        const uint32_t hl = Length(home), nl = Length(name);
        if (hl + 1 + nl >= kPathSize) return "Output path in your home exceeds 127 bytes";
        Copy(target, sizeof(target), {home, hl});
        target[hl] = '/';
        Copy(target + hl + 1, sizeof(target) - hl - 1, {name, nl});
        Copy(output, sizeof(output), {target, Length(target)});
    }
    const char* prefix = project.ring3 ? "kcc-user --project -o" : "/bin/kcc.elf --project -o";
    Copy(out.compile, sizeof(out.compile), {prefix, Length(prefix)});
    out.run[0] = 0;
    if (!AppendCommandArg(out.compile, sizeof(out.compile) - 1u, output) ||
        !AppendCommandArg(out.compile, sizeof(out.compile) - 1u, entry))
        return "Project compile command exceeds 254 bytes";
    Copy(out.output, sizeof(out.output), {target, Length(target)});
    Copy(out.cwd, sizeof(out.cwd), {project.cwd, Length(project.cwd)});
    if (!run_after) return nullptr;

    if (project.ring3 && !AppendCommandArg(out.run, sizeof(out.run), "run-kcc-user"))
        return "Cannot select isolated project launcher";
    if (!AppendCommandArg(out.run, sizeof(out.run), target))
        return "Project run command exceeds 127 bytes";
    for (uint32_t i = 0; i < project.arg_count; ++i) {
        for (const char* p = project.args[i]; *p; ++p)
            if (*p == '"' || static_cast<unsigned char>(*p) < 32 || *p == 127)
                return "run.arg cannot contain quotes or controls";
        if (!AppendCommandArg(out.run, sizeof(out.run), project.args[i]))
            return "Project run command exceeds 127 bytes";
    }
    return nullptr;
}

Result Parse(const char* path, const char* data, uint32_t size, Manifest& out) {
    const uint32_t length = Length(path);
    if (length < 2 || length >= kPathSize || path[0] != '/' || !IsManifestPath(path) ||
        !RelativePath({path + 1, length - 1})) return {"Invalid or too long .kcc path (max 127 UTF-8 bytes)", 0};
    if (!data || !size) return {"Empty .kcc manifest", 0};
    if (size > kManifestMax) return {".kcc manifest exceeds 4096 bytes", 0};
    uint32_t split = length - 1;
    while (path[split] != '/') --split;
    Copy(out.path, sizeof(out.path), {path, length});
    Copy(out.root, sizeof(out.root), {path, split ? split : 1u});
    out.author[0] = 0;
    out.ring3 = false;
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
        if (field <= Cwd || field == Target) {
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
                    return {"Entry: relative .c path required (max 127 bytes resolved)", line};
                break;
            case Output:
                if ((!Extension(val, "elf") && !Extension(val, "uelf")) ||
                    !Resolve(out.output, out.root, val))
                    return {"Output: relative .elf or .uelf path required (max 127 bytes resolved)", line};
                break;
            case Target:
                if (Equals(val, "ring3")) out.ring3 = true;
                else if (!Equals(val, "legacy")) return {"Expected target=legacy or target=ring3", line};
                break;
            case Cwd:
                if (!Resolve(out.cwd, out.root, val, true)) return {"Invalid run.cwd (relative path; max 127 bytes resolved)", line};
                break;
            case Dir:
                if (out.dir_count == kMaxDirs) return {"Too many tree.dir entries", line};
                if (!Resolve(out.dirs[out.dir_count], out.root, val)) return {"Invalid tree.dir (relative path; max 127 bytes resolved)", line};
                ++out.dir_count; break;
            case Asset:
                if (out.asset_count == kMaxAssets) return {"Too many asset entries", line};
                if (!Resolve(out.assets[out.asset_count], out.root, val)) return {"Invalid asset (relative path; max 127 bytes resolved)", line};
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
    if (!Extension({out.output, Length(out.output)}, out.ring3 ? "uelf" : "elf"))
        return {out.ring3 ? "Ring 3 requires a .uelf output" : ".uelf requires target=ring3", 0};
    return {nullptr, 0};
}

}  // namespace kos::ui::kcc_project
