#pragma once
#include <kos/user_syscall.h>

namespace kos::lib::user_exec {
    inline bool Decode(const kos_user_exec_request_t& req, const char** argv) {
        if (!argv || !req.argc || req.argc > KOS_SC_EXEC_MAX_ARGS ||
            !req.bytes || req.bytes > KOS_SC_EXEC_ARGS || !req.argv[0]) return false;
        uint32_t offset = 0;
        for (uint32_t i = 0; i < req.argc; ++i) {
            if (offset >= req.bytes) return false;
            argv[i] = req.argv + offset;
            uint32_t length = 0;
            while (offset < req.bytes && req.argv[offset]) {
                if (++length >= KOS_SC_EXEC_ARG_BYTES) return false;
                ++offset;
            }
            if (offset >= req.bytes) return false;
            ++offset;
        }
        // Verify all padding is zero; only explicit arguments are accepted.
        if (offset != req.bytes) return false;
        for (; offset < KOS_SC_EXEC_ARGS; ++offset) if (req.argv[offset]) return false;
        return true;
    }
}
