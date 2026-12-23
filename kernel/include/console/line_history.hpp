#ifndef KOS_CONSOLE_LINE_HISTORY_HPP
#define KOS_CONSOLE_LINE_HISTORY_HPP

#include <common/types.hpp>

// The command lines a shell ran, for Up and Down at its prompt
// (kernel/docs/shell_history.md). No locks and no allocation: the shells
// edit their line from the keyboard interrupt.
namespace kos { namespace console {

class LineHistory {
public:
    static constexpr kos::common::uint32_t kLines = 50;     // the newest are kept
    static constexpr kos::common::uint32_t kWidth = 256;    // a shell's line, its 0 included

    void Clear() { count_ = next_ = 0; browse_ = -1; }

    // A line that was run. Empty lines and a repeat of the newest are not kept.
    void Add(const char* line) {
        browse_ = -1;
        if (!line || !line[0]) return;
        if (count_ && Same(At(0), line)) return;
        char* slot = lines_[next_];
        kos::common::uint32_t i = 0;
        for (; line[i] && i + 1 < kWidth; ++i) slot[i] = line[i];
        slot[i] = 0;
        next_ = (next_ + 1) % kLines;
        if (count_ < kLines) ++count_;
    }

    kos::common::uint32_t Count() const { return count_; }
    // Line `back` from the newest (0 = the last one run), or nullptr
    const char* At(kos::common::uint32_t back) const {
        if (back >= count_) return nullptr;
        return lines_[(next_ + kLines - 1 - back) % kLines];
    }

    // Up: the line to show instead of `current` (an older one), or nullptr
    // at the oldest. The first Up keeps `current` for the way back down.
    const char* Older(const char* current) {
        if ((kos::common::uint32_t)(browse_ + 1) >= count_) return nullptr;
        if (browse_ < 0) Keep(current);
        return At((kos::common::uint32_t)++browse_);
    }
    // Down: a newer line, the kept line after the newest, or nullptr when
    // not browsing
    const char* Newer() {
        if (browse_ < 0) return nullptr;
        return --browse_ < 0 ? draft_ : At((kos::common::uint32_t)browse_);
    }
    // The line was edited: it is the user's own line again
    void StopBrowsing() { browse_ = -1; }

private:
    char lines_[kLines][kWidth];
    char draft_[kWidth] = {};
    kos::common::uint32_t count_ = 0, next_ = 0;
    kos::common::int32_t browse_ = -1;     // the line shown, back from the newest; -1: the user's own

    static bool Same(const char* a, const char* b) {
        kos::common::uint32_t i = 0;
        for (; a[i] && a[i] == b[i]; ++i) {}
        return a[i] == b[i];
    }
    void Keep(const char* line) {
        kos::common::uint32_t i = 0;
        for (; line && line[i] && i + 1 < kWidth; ++i) draft_[i] = line[i];
        draft_[i] = 0;
    }
};

}}

#endif
