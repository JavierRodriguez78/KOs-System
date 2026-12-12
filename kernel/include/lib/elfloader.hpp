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
            // A program may run another one: the caller's memory is kept and
            // restored when the other program returns.
            static bool LoadAndExecute(const uint8_t* image, uint32_t size);
            // Value returned by the last program's entry point (-1 if it did not run).
            static int32_t LastExitCode();
        };

        // Called after a program returns, before its memory can be reused
        // (ends the worker threads it left running).
        extern void (*g_app_exit_hook)();

    }
}

#endif