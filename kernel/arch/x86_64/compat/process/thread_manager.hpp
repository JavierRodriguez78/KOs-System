#pragma once
// x86-64 stand-in for the i386 thread manager (compat/README.md): no
// per-thread disk counters yet, so g_thread_manager is always null.
#include <common/types.hpp>

namespace kos { namespace process {
class ThreadManager {
public:
    void RecordThreadDiskIO(kos::common::uint32_t, kos::common::uint32_t, kos::common::uint32_t) {}
};
extern ThreadManager* g_thread_manager;   // null (compat64.cpp)
struct ThreadManagerAPI {
    static kos::common::uint32_t GetCurrentThreadId() { return 0; }
};
}}
