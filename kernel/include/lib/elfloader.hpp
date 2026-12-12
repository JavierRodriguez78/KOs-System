#ifndef KOS_LIB_ELFLOADER_HPP
#define KOS_LIB_ELFLOADER_HPP

#include <common/types.hpp>
using namespace kos::common;

namespace kos { 
    namespace lib {

        class ELFLoader {
        public:
            // Load an ELF32 image from memory and execute entry.
            // Returns true if executed (and returned), false on parse/load error.
            // Each program runs in its own address space (see AddressSpace),
            // on the calling thread; it starts with the caller's arguments and
            // directory. Programs in other threads run at the same time.
            static bool LoadAndExecute(const uint8_t* image, uint32_t size);
            // Value returned by the last program this thread ran (-1 if it did not run).
            static int32_t LastExitCode();
            // Gives the calling thread an address space of its own (a private
            // API page for its arguments and directory) if it has none yet.
            static bool EnsureThreadSpace();
        };

        // Called after a program returns with its address space (ends the
        // worker threads it left running there).
        extern void (*g_app_exit_hook)(uint32_t pd);

    }
}

#endif