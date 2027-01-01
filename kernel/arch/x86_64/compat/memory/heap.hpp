#pragma once
// x86-64 stand-in for the i386 heap (compat/README.md): the x86-64 kernel
// heap (memory/heap64.hpp), called under the kernel lock.
#include <common/types.hpp>

namespace kos { namespace memory {
class Heap {
public:
    static void* Alloc(kos::common::uint64_t size, kos::common::uint32_t align = 8);
    static void Free(void* ptr);
};
}}
