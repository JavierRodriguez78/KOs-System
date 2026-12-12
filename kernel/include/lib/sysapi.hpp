#ifndef KOS_LIB_SYSAPI_HPP
#define KOS_LIB_SYSAPI_HPP

extern "C" void InitSysApi();

#include <common/types.hpp>
using namespace kos::common;

// Kernel-side utilities to set arguments for the next app
namespace kos { 
	namespace sys {
		void SetArgs(int argc, const int8_t** argv, const int8_t* cmdline);
		// Set current working directory path exposed to apps and used by syscalls for relative paths
		void SetCwd(const int8_t* path);
		int32_t ReadProgram(const int8_t* command, uint8_t* buf, uint32_t maxLen,
		                    int8_t* outPath, uint32_t outSize);
	}
}

#endif