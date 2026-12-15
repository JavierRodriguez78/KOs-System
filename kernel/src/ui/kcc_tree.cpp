#include <ui/kcc_tree.hpp>

namespace kos::ui::kcc_tree {
namespace {

char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 'a' - 'A') : c; }
uint32_t Length(const char* s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}
bool Extension(const char* path, const char* ext) {
    const uint32_t n = Length(path), m = Length(ext);
    return n > m + 1 && path[n - m - 1] == '.' && EqualPath(path + n - m, ext);
}
bool AppendChecked(char (&dest)[kcc_project::kPathSize], const char* dir, const char* name) {
    const uint32_t prefix = Length(dir), slash = prefix == 1 && dir[0] == '/' ? 0u : 1u;
    const uint32_t n = Length(name);
    if (!n || prefix + slash + n >= sizeof(dest)) return false;
    uint32_t base = 0, ext = 0;
    bool dot = false;
    for (uint32_t i = 0; i < n; ++i) {
        const char c = Lower(name[i]);
        if (c == '.' && base && !dot) dot = true;
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
            if (dot ? ++ext > 3 : ++base > 8) return false;
        } else return false;
    }
    if (!base || (dot && !ext)) return false;
    for (uint32_t i = 0; i < prefix; ++i) dest[i] = dir[i];
    if (slash) dest[prefix] = '/';
    for (uint32_t i = 0; i <= n; ++i) dest[prefix + slash + i] = name[i];
    return true;
}

}  // namespace

bool EqualPath(const char* a, const char* b) {
    while (*a && Lower(*a) == Lower(*b)) { ++a; ++b; }
    return Lower(*a) == Lower(*b);
}

bool IsTextPath(const char* path) {
    return Extension(path, "c") || Extension(path, "h") ||
           Extension(path, "txt") || Extension(path, "kcc") ||
           Extension(path, "md") || Extension(path, "cfg") || Extension(path, "ini");
}

int Tree::Add(int parent, const char* path, Kind kind, uint32_t size, bool known) {
    if (parent >= 0) {
        for (int i = nodes_[parent].first; i != kNone; i = nodes_[i].next)
            if (EqualPath(nodes_[i].path, path)) return i;
    }
    const int depth = parent == kNone ? 0 : nodes_[parent].depth + 1;
    if (depth > kMaxDepth || used_ >= kMaxNodes) { limited_ = true; return kNone; }
    const int i = used_++;
    Node& node = nodes_[i];
    uint32_t j = 0;
    for (; path[j]; ++j) node.path[j] = path[j];
    node.path[j] = 0;
    node.kind = kind;
    node.parent = parent;
    node.first = node.last = node.next = kNone;
    node.depth = depth;
    node.size = size;
    node.size_known = known;
    node.expanded = node.listed = kind == Kind::Root;
    if (parent != kNone) {
        auto& p = nodes_[parent];
        if (p.last != kNone) nodes_[p.last].next = i;
        else p.first = i;
        p.last = i;
    }
    return i;
}

void Tree::Reset(const kcc_project::Manifest& project) {
    used_ = 0;
    limited_ = false;
    Add(kNone, project.root, Kind::Root);
    Add(kRoot, project.path, Kind::Text);
    Add(kRoot, project.entry, Kind::Text);
    for (uint32_t i = 0; i < project.dir_count; ++i) Add(kRoot, project.dirs[i], Kind::Directory);
    for (uint32_t i = 0; i < project.asset_count; ++i)
        Add(kRoot, project.assets[i], IsTextPath(project.assets[i]) ? Kind::Text : Kind::Asset);
}

int Tree::AppendEntry(int parent, const char* short_name, bool dir, uint32_t size) {
    if (parent < 0 || parent >= used_ || nodes_[parent].kind != Kind::Directory) return kNone;
    char path[kcc_project::kPathSize];
    if (!AppendChecked(path, nodes_[parent].path, short_name)) { limited_ = true; return kNone; }
    return Add(parent, path, dir ? Kind::Directory : IsTextPath(path) ? Kind::Text : Kind::Asset, size, !dir);
}

void Tree::Visit(int node, int (&rows)[kMaxNodes], int& count) const {
    rows[count++] = node;
    if (nodes_[node].expanded) {
        for (int i = nodes_[node].first; i != kNone; i = nodes_[i].next) Visit(i, rows, count);
    }
}
int Tree::Visible(int (&rows)[kMaxNodes]) const {
    int count = 0;
    if (used_) Visit(kRoot, rows, count);
    return count;
}

}  // namespace kos::ui::kcc_tree
