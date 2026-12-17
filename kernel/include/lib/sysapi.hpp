#ifndef KOS_LIB_SYSAPI_HPP
#define KOS_LIB_SYSAPI_HPP

extern "C" void InitSysApi();

#include <common/types.hpp>
using namespace kos::common;

// Kernel-side utilities to set arguments for the next app
namespace kos { 
	namespace sys {
    // Shared policy for normalized absolute paths, including kernel UI callers.
    bool IsProtectedPath(const int8_t* path);

		void SetArgs(int argc, const int8_t** argv, const int8_t* cmdline);
		// Set current working directory path exposed to apps and used by syscalls for relative paths
		void SetCwd(const int8_t* path);
		// Run a command line like the shell (program found as the shell does,
		// relative to the API cwd) and wait for it. Output goes to out when
		// given. 0 = ran (exit code in *exit_code), -1 = not found, -2 = failed.
		// The program runs in its own memory on the calling thread; other
		// threads run programs at the same time.
		int32_t RunCommand(const int8_t* cmdline, int8_t* out, uint32_t out_size, int32_t* exit_code);
		int32_t ReadProgram(const int8_t* command, uint8_t* buf, uint32_t maxLen,
		                    int8_t* outPath, uint32_t outSize);
	}
}

#endif