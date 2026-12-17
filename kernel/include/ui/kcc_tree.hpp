#ifndef KOS_UI_KCC_TREE_HPP
#define KOS_UI_KCC_TREE_HPP

#include <ui/kcc_project.hpp>

namespace kos::ui::kcc_tree {

using kos::common::uint32_t;

constexpr int kMaxNodes = 128;
constexpr int kMaxDepth = 8;
constexpr int kNone = -1;
constexpr int kRoot = 0;

enum class Kind { Root, Directory, Text, Asset };

struct Node {
    char path[kcc_project::kPathSize];
    Kind kind;
    int parent, first, last, next, depth;
    uint32_t size;
    bool size_known, expanded, listed;
};

bool EqualPath(const char* a, const char* b);
bool IsTextPath(const char* path);

class Tree {
public:
    void Reset(const kcc_project::Manifest& project);
    const Node& Get(int i) const { return nodes_[i]; }
    Node& Get(int i) { return nodes_[i]; }

    int AppendEntry(int parent, const char* visible_name, bool dir, uint32_t size);
    int Visible(int (&rows)[kMaxNodes]) const;
    bool Limited() const { return limited_; }
    void MarkLimited() { limited_ = true; }

private:
    int Add(int parent, const char* path, Kind kind, uint32_t size = 0, bool known = false);
    void Visit(int node, int (&rows)[kMaxNodes], int& count) const;
    Node nodes_[kMaxNodes]{};
    int used_ = 0;
    bool limited_ = false;
};

}  // namespace kos::ui::kcc_tree

#endif
