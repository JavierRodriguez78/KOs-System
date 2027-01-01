#pragma once
// The x86-64 kernel heap's allocator (#389, tracker #378).
//
// One growing region (kernel/arch/x86_64/compat64.cpp gives it the virtual
// range at vm64::kHeapBase, mapped page by page). Blocks cover the region
// end to end: a 16-byte header {size | used, magic} and a 16-byte footer
// {size | used, ~magic} around each payload, so a free block merges with
// both neighbours in O(1), and a payload is always 16-byte aligned.
// First fit; a block is split when the rest can hold another one. A free
// of a pointer that is not a live block (foreign, double free, a smashed
// header) is refused and counted, never followed.
//
// Pure: the kernel and the host test (kernel/tests/memory/test_heap64.cpp)
// run the same code. Not thread-safe: the kernel calls it under its lock.
#include <common/types.hpp>

namespace kos::heap64 {
using kos::common::uint64_t;

constexpr uint64_t kAlign = 16, kHeader = 16, kFooter = 16;
constexpr uint64_t kMinBlock = kHeader + kFooter + kAlign;
constexpr uint64_t kMagic = 0x4B4F533648454150ull;     // "KOS6HEAP"
constexpr uint64_t kGrowStep = 64 * 1024;
constexpr uint64_t kMaxRequest = 1ull << 30;

// More memory right after the region's end: the address it starts at
// (the old end), 0 when there is none
struct Grower {
    virtual uint64_t Grow(uint64_t bytes) = 0;
    virtual ~Grower() = default;
};

struct Stats {
    uint64_t region = 0, used = 0, live = 0, blocks = 0, free_blocks = 0, largest_free = 0;
    uint64_t allocs = 0, frees = 0, refused_frees = 0, failed_allocs = 0;
};

class Heap {
public:
    // [begin, end) is memory the heap owns from the start (may be empty);
    // begin 16-byte aligned
    void Init(uint64_t begin, uint64_t end, Grower* g) {
        begin_ = begin;
        end_ = begin;
        grow_ = g;
        stats_ = Stats{};
        if (end - begin >= kMinBlock) Append(begin, (end - begin) & ~(kAlign - 1));
    }

    void* Alloc(uint64_t n) {
        if (!n || n > kMaxRequest) { ++stats_.failed_allocs; return nullptr; }
        const uint64_t need = Round(n) + kHeader + kFooter;
        uint64_t b = Find(need);
        if (!b) {
            uint64_t want = need;
            if (LastFree()) want -= Size(LastBlock());       // the free tail grows
            want = (want + kGrowStep - 1) / kGrowStep * kGrowStep;
            const uint64_t at = grow_ ? grow_->Grow(want) : 0;
            if (!at || at != end_) { ++stats_.failed_allocs; return nullptr; }
            Append(at, want);
            b = Find(need);
            if (!b) { ++stats_.failed_allocs; return nullptr; }
        }
        const uint64_t size = Size(b);
        if (size - need >= kMinBlock) {
            Set(b, need, true);
            Set(b + need, size - need, false);
        } else {
            Set(b, size, true);
        }
        ++stats_.allocs;
        stats_.live += 1;
        stats_.used += Size(b);
        return reinterpret_cast<void*>(b + kHeader);
    }

    // False (and nothing changed) when p is not a live block's payload
    bool Free(void* p) {
        if (!p) return true;
        const uint64_t b = reinterpret_cast<uint64_t>(p) - kHeader;
        if (!Live(b)) { ++stats_.refused_frees; return false; }
        uint64_t size = Size(b), start = b;
        stats_.used -= size;
        stats_.live -= 1;
        ++stats_.frees;
        const uint64_t next = b + size;
        if (next < end_ && !Used(next)) size += Size(next);
        if (b > begin_) {
            const uint64_t* pf = reinterpret_cast<const uint64_t*>(b - kFooter);
            const uint64_t psize = pf[0] & ~1ull;
            if (!(pf[0] & 1) && psize >= kMinBlock && psize <= b - begin_) {
                start = b - psize;
                size += psize;
            }
        }
        Set(start, size, false);
        return true;
    }

    // A walk over every block: sizes and tags agree, end to end
    bool Check(Stats* out = nullptr) const {
        Stats s = stats_;
        s.region = end_ - begin_;
        s.blocks = s.free_blocks = s.largest_free = 0;
        uint64_t used = 0, live = 0;
        bool prev_free = false;
        for (uint64_t b = begin_; b < end_;) {
            const uint64_t* h = reinterpret_cast<const uint64_t*>(b);
            const uint64_t size = h[0] & ~1ull;
            if (h[1] != kMagic || size < kMinBlock || size % kAlign || size > end_ - b) return false;
            const uint64_t* f = reinterpret_cast<const uint64_t*>(b + size - kFooter);
            if (f[0] != h[0] || f[1] != ~kMagic) return false;
            const bool u = h[0] & 1;
            if (!u && prev_free) return false;                 // two free neighbours: not merged
            prev_free = !u;
            ++s.blocks;
            if (u) { used += size; ++live; }
            else {
                ++s.free_blocks;
                if (size > s.largest_free) s.largest_free = size;
            }
            b += size;
        }
        if (used != stats_.used || live != stats_.live) return false;
        if (out) *out = s;
        return true;
    }

    uint64_t Begin() const { return begin_; }
    uint64_t End() const { return end_; }
    const Stats& Counters() const { return stats_; }

private:
    static uint64_t Round(uint64_t n) { return (n + kAlign - 1) & ~(kAlign - 1); }
    static uint64_t Size(uint64_t b) { return *reinterpret_cast<const uint64_t*>(b) & ~1ull; }
    static bool Used(uint64_t b) { return *reinterpret_cast<const uint64_t*>(b) & 1; }
    static void Set(uint64_t b, uint64_t size, bool used) {
        uint64_t* h = reinterpret_cast<uint64_t*>(b);
        uint64_t* f = reinterpret_cast<uint64_t*>(b + size - kFooter);
        h[0] = size | (used ? 1 : 0);
        h[1] = kMagic;
        f[0] = h[0];
        f[1] = ~kMagic;
    }
    // b is the header of a used block inside the region, its tags intact
    bool Live(uint64_t b) const {
        if (b < begin_ || b >= end_ || (b - begin_) % kAlign) return false;
        const uint64_t* h = reinterpret_cast<const uint64_t*>(b);
        const uint64_t size = h[0] & ~1ull;
        if (h[1] != kMagic || !(h[0] & 1) || size < kMinBlock || size % kAlign || size > end_ - b) return false;
        const uint64_t* f = reinterpret_cast<const uint64_t*>(b + size - kFooter);
        return f[0] == h[0] && f[1] == ~kMagic;
    }
    uint64_t Find(uint64_t need) const {
        for (uint64_t b = begin_; b < end_; b += Size(b))
            if (!Used(b) && Size(b) >= need) return b;
        return 0;
    }
    uint64_t LastBlock() const {
        const uint64_t* f = reinterpret_cast<const uint64_t*>(end_ - kFooter);
        return end_ - (f[0] & ~1ull);
    }
    bool LastFree() const { return end_ > begin_ && !Used(LastBlock()); }
    // New memory at the end: a free block, merged with a free tail
    void Append(uint64_t at, uint64_t bytes) {
        if (LastFree()) {
            const uint64_t last = LastBlock();
            end_ = at + bytes;
            Set(last, end_ - last, false);
        } else {
            end_ = at + bytes;
            Set(at, bytes, false);
        }
    }

    uint64_t begin_ = 0, end_ = 0;
    Grower* grow_ = nullptr;
    Stats stats_;
};

}  // namespace kos::heap64
