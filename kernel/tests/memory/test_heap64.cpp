// Host test of the x86-64 kernel heap's allocator (#389): growth, splitting
// and merging, alignment, refused frees, and a random run with every live
// block's contents checked.
#include <memory/heap64.hpp>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <vector>

namespace h = kos::heap64;
using U64 = unsigned long long;

struct Arena : h::Grower {
    unsigned char* base;
    U64 cap, top;
    U64 grows = 0;
    bool refuse = false;
    explicit Arena(U64 bytes) : cap(bytes) {
        base = static_cast<unsigned char*>(aligned_alloc(4096, bytes));
        top = 0;
    }
    ~Arena() override { free(base); }
    U64 Begin() const { return reinterpret_cast<U64>(base); }
    kos::common::uint64_t Grow(kos::common::uint64_t bytes) override {
        if (refuse || bytes > cap - top) return 0;
        const U64 at = Begin() + top;
        top += bytes;
        ++grows;
        return at;
    }
};

void basics() {
    Arena a(1 << 20);
    a.top = 4096;                                   // the page mapped at boot
    h::Heap heap;
    heap.Init(a.Begin(), a.Begin() + 4096, &a);
    assert(heap.Check());
    void* p = heap.Alloc(1);
    void* q = heap.Alloc(100);
    void* r = heap.Alloc(3000);
    assert(p && q && r && heap.Check());
    for (void* x : {p, q, r}) assert(reinterpret_cast<U64>(x) % 16 == 0);
    assert(a.grows == 0 && "fits the first page");
    void* big = heap.Alloc(100000);                 // grows
    assert(big && a.grows == 1 && heap.Check());
    memset(big, 0xAB, 100000);
    assert(heap.Free(q) && heap.Check());
    assert(!heap.Free(q) && "double free refused");
    assert(!heap.Free(static_cast<char*>(r) + 16) && "interior pointer refused");
    int local;
    assert(!heap.Free(&local) && "foreign pointer refused");
    assert(heap.Counters().refused_frees == 3);
    assert(heap.Free(p) && heap.Free(r) && heap.Free(big) && heap.Check());
    h::Stats s;
    assert(heap.Check(&s) && s.blocks == 1 && s.free_blocks == 1 && s.live == 0 && s.used == 0);
    // a smashed header: refused, never followed
    void* x = heap.Alloc(64);
    static_cast<U64*>(x)[-1] = 0;
    assert(!heap.Free(x) && !heap.Check());
    static_cast<U64*>(x)[-1] = h::kMagic;
    assert(heap.Free(x) && heap.Check());
    // the grower refuses: the allocation fails, the heap stays sound
    a.refuse = true;
    assert(!heap.Alloc(4u << 20) && heap.Check() && heap.Counters().failed_allocs == 1);
    assert(!heap.Alloc(0) && !heap.Alloc(h::kMaxRequest + 1));
    a.refuse = false;
    // an empty start: the first allocation grows
    Arena b(1 << 20);
    h::Heap empty;
    empty.Init(b.Begin(), b.Begin(), &b);
    void* e = empty.Alloc(10);
    assert(e && b.grows == 1 && empty.Check() && empty.Free(e) && empty.Check());
    printf("heap64: alignment, growth, merging, refused frees, refused growth: PASS\n");
}

void random_run() {
    Arena a(64u << 20);
    h::Heap heap;
    heap.Init(a.Begin(), a.Begin(), &a);
    std::mt19937_64 rng(389);
    std::map<void*, std::pair<U64, unsigned char>> live;
    for (int i = 0; i < 200000; ++i) {
        if (live.empty() || rng() % 100 < 55) {
            const U64 n = rng() % 4 == 0 ? 1 + rng() % 20000 : 1 + rng() % 300;
            void* p = heap.Alloc(n);
            assert(p && reinterpret_cast<U64>(p) % 16 == 0);
            const unsigned char tag = static_cast<unsigned char>(rng());
            memset(p, tag, n);
            assert(live.find(p) == live.end());
            live[p] = {n, tag};
        } else {
            auto it = live.begin();
            std::advance(it, rng() % live.size());
            const auto [n, tag] = it->second;
            const unsigned char* c = static_cast<unsigned char*>(it->first);
            for (U64 k = 0; k < n; ++k) assert(c[k] == tag && "a block was overwritten");
            assert(heap.Free(it->first));
            live.erase(it);
        }
        if (i % 5000 == 0) assert(heap.Check());
    }
    for (auto& [p, v] : live) assert(heap.Free(p));
    h::Stats s;
    assert(heap.Check(&s) && s.blocks == 1 && s.used == 0);
    printf("heap64: 200000 random operations, contents intact, all merged back to one block (%llu KiB region): PASS\n",
           static_cast<U64>(s.region / 1024));
}

int main() {
    basics();
    random_run();
    printf("heap64: all tests passed\n");
    return 0;
}
