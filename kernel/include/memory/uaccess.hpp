#pragma once
#include <memory/memory.hpp>

namespace kos::memory::uaccess {
    using kos::common::uint32_t;

    // Maximum for one synchronous operation, including the NUL for strings.
    constexpr uint32_t kMaxCopy = 4096;
    enum class Result : uint32_t {
        Ok,
        NoUserContext,
        InvalidArgument,
        TooLarge,
        InvalidRange,
        Unmapped,
        PermissionDenied,
        Unterminated,
    };

    // Kernel-only API: the caller supplies an actual kernel buffer of at
    // least capacity bytes, never a pointer derived from untrusted input.
    // User addresses are values, valid only in the current Ring 3 task.
    // Zero byte copies require a user context but dereference neither side.
    // On error no destination bytes are modified.
    Result CopyFromUser(void* kernel_dst, uint32_t capacity, virt_addr_t user_src, uint32_t bytes);
    // Check an output range without changing it (up to kMaxCopy).
    Result CheckWritable(virt_addr_t user_dst, uint32_t bytes);
    // Check a whole range of any size in the program's window, to use it in
    // place. Good until the syscall returns: a Ring 3 task has one thread
    // and nothing unmaps its pages under it. Not for a kernel copy: the
    // caller bounds the work it does on it.
    Result CheckSpan(virt_addr_t user_addr, uint32_t bytes, bool write);
    Result CopyToUser(virt_addr_t user_dst, const void* kernel_src, uint32_t capacity, uint32_t bytes);

    // Copy up to capacity bytes including NUL. Only bytes up to (and
    // including) that NUL must be readable. len excludes the terminator
    // and is left unchanged on error.
    Result CopyStringFromUser(char* kernel_dst, uint32_t capacity, virt_addr_t user_src, uint32_t& len);
}
