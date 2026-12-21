// The model files' self-check (#274), run on the host and in KOs alike
#ifndef KOS_PROCESS_CPU_MODEL_FILE_CHECK_HPP
#define KOS_PROCESS_CPU_MODEL_FILE_CHECK_HPP

#include <process/cpu_model_file.hpp>

namespace kos { namespace process { namespace cpumodel {

struct FileCheckReport {
    uint32_t checks = 0;
    uint32_t failed = 0;
    uint32_t first_failed_line = 0;   // in cpu_model_file_check.cpp
    uint32_t vectors = 0;             // reference vectors run, both nets
    uint32_t actions_matched = 0;
    uint32_t max_error_e9 = 0;        // largest |score - reference|, in 1e-9
    uint32_t large_params = 0;        // parameters of the largest net loaded
    uint32_t large_reads = 0;         // the parts it was read in
};

// The memory the check needs from its caller, in FP32 values: a
// 6-128-128-5 net (18,053 parameters) and its scratch
constexpr uint32_t kFileCheckFloats = 18432;

void FileSelfCheck(FileCheckReport& report, float* storage, uint32_t storage_floats);

}}}  // namespace kos::process::cpumodel

#endif
