#pragma once
// Bounded copies between the kernel and a process's memory on x86-64 (#385).
//
// The kernel never dereferences a user address in Ring 0: it walks the
// process's own page tables (vm64::Space::Query) and copies through the
// physical frame's kernel view (Phys). So SMAP stays on, the copy does not
// depend on which CR3 is loaded, and a page that is not the process's own
// (supervisor, kernel half, unmapped) is refused, never touched.
//
// Rules: at most kMaxCopy bytes; the whole range in the user half, from
// kUserFirst, not wrapping; every page present and user (and writable for
// an output). Every page is checked before the first byte moves: on error
// the destination is unchanged.
#include <memory/vm64.hpp>

namespace kos::uaccess64 {
using kos::common::uint8_t;
using kos::common::uint64_t;

constexpr uint64_t kMaxCopy = 4096;

enum class Result : uint8_t { Ok, TooLarge, OutOfRange, Unmapped, ReadOnly, Small };

inline const char* ResultName(Result r) {
    switch (r) {
    case Result::Ok: return "ok";
    case Result::TooLarge: return "more than one copy may move";
    case Result::OutOfRange: return "outside the user half";
    case Result::Unmapped: return "not the process's own page";
    case Result::ReadOnly: return "read-only page";
    case Result::Small: return "kernel buffer too small";
    }
    return "?";
}

// [user, user + bytes) is a user range (no page checked yet)
inline Result CheckRange(uint64_t user, uint64_t bytes) {
    if (bytes > kMaxCopy) return Result::TooLarge;
    if (!bytes) return Result::Ok;
    if (user < vm64::kUserFirst || user >= vm64::kUserEnd) return Result::OutOfRange;
    if (bytes > vm64::kUserEnd - user) return Result::OutOfRange;
    return Result::Ok;
}

// Every page of the range present and user (and writable when `write`)
inline Result CheckPages(const vm64::Space& s, uint64_t user, uint64_t bytes, bool write) {
    const Result r = CheckRange(user, bytes);
    if (r != Result::Ok || !bytes) return r;
    for (uint64_t page = user & ~(vm64::kPage - 1); page < user + bytes; page += vm64::kPage) {
        const vm64::Walk w = s.Query(page);
        if (!w.present || !w.user || !w.owned) return Result::Unmapped;
        if (write && !w.write) return Result::ReadOnly;
    }
    return Result::Ok;
}

namespace detail {
inline uint8_t* Byte(vm64::Phys& phys, const vm64::Space& s, uint64_t va) {
    const vm64::Walk w = s.Query(va & ~(vm64::kPage - 1));
    return reinterpret_cast<uint8_t*>(phys.Table(w.pa)) + (va & (vm64::kPage - 1));
}
}  // namespace detail

inline Result CopyFromUser(vm64::Phys& phys, const vm64::Space& s, void* dst, uint64_t capacity,
                           uint64_t user, uint64_t bytes) {
    if (bytes > capacity) return Result::Small;
    const Result r = CheckPages(s, user, bytes, false);
    if (r != Result::Ok) return r;
    uint8_t* out = static_cast<uint8_t*>(dst);
    for (uint64_t done = 0; done < bytes;) {
        const uint64_t va = user + done;
        uint64_t n = vm64::kPage - (va & (vm64::kPage - 1));
        if (n > bytes - done) n = bytes - done;
        const uint8_t* in = detail::Byte(phys, s, va);
        for (uint64_t i = 0; i < n; ++i) out[done + i] = in[i];
        done += n;
    }
    return Result::Ok;
}

inline Result CopyToUser(vm64::Phys& phys, const vm64::Space& s, uint64_t user, const void* src, uint64_t bytes) {
    const Result r = CheckPages(s, user, bytes, true);
    if (r != Result::Ok) return r;
    const uint8_t* in = static_cast<const uint8_t*>(src);
    for (uint64_t done = 0; done < bytes;) {
        const uint64_t va = user + done;
        uint64_t n = vm64::kPage - (va & (vm64::kPage - 1));
        if (n > bytes - done) n = bytes - done;
        uint8_t* out = detail::Byte(phys, s, va);
        for (uint64_t i = 0; i < n; ++i) out[i] = in[done + i];
        done += n;
    }
    return Result::Ok;
}

}  // namespace kos::uaccess64
