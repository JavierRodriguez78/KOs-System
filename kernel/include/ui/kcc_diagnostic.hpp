#ifndef KOS_UI_KCC_DIAGNOSTIC_HPP
#define KOS_UI_KCC_DIAGNOSTIC_HPP

#include <ui/kcc_project.hpp>

namespace kos::ui::kcc_diagnostic {

enum class Severity { Error, Warning, Note };
struct Diagnostic {
    char path[kcc_project::kPathSize]; // Normalized, absolute, or empty if invalid.
    int line, col, row, end_row;        // Zero-based editor coordinates and output rows.
    Severity severity;
    bool navigable;                     // In project, or the same standalone document.
};

// KCC's location header plus optional source excerpt and caret.
// Relative paths use the build thread's cwd, not the editor's current document.
bool Parse(const char* line, int size, const char* caret, int caret_size,
           const char* cwd, const char* project_root, const char* standalone,
           int row, Diagnostic& out);

} // namespace kos::ui::kcc_diagnostic

#endif
