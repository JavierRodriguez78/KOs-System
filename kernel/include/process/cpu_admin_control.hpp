#pragma once
#include <kos/cpu_admin_command.h>
#include <process/cpu_adaptive.hpp>
namespace kos::process {
// Runs only on the kernel-owned, consumed foreground authorization.
int32_t FormatCpuAdmin(const kos_cpu_admin_request_t& req, const adaptive::Record& record,
                       bool has_record, uint32_t index, bool show_path, char* line);
}
