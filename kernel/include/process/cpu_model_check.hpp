// The CPU model's self-check (#79), run on the host and in KOs alike
#ifndef KOS_PROCESS_CPU_MODEL_CHECK_HPP
#define KOS_PROCESS_CPU_MODEL_CHECK_HPP

#include <process/cpu_model.hpp>

namespace kos { namespace process { namespace cpumodel {

struct CheckReport {
    uint32_t checks = 0;
    uint32_t failed = 0;
    uint32_t first_failed_line = 0;   // in cpu_model_check.cpp
    uint32_t vectors = 0;
    uint32_t actions_matched = 0;
    uint32_t max_error_e9 = 0;        // largest |score - reference|, in 1e-9
};

void SelfCheck(CheckReport& report);

inline float Infinity() { return __builtin_inff(); }
inline float QuietNaN() { return __builtin_nanf(""); }

}}}  // namespace kos::process::cpumodel

#endif
