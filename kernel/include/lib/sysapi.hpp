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
        // Trusted interactive power frontend; this only runs the isolated prompt.
        int32_t RunBundledPowerCommand(int32_t argc, const int8_t* const* argv, int32_t* code);
		// Run a command line like the shell (program found as the shell does,
		// relative to the API cwd) and wait for it. Output goes to out when
		// given. 0 = ran (exit code in *exit_code), -1 = not found, -2 = failed.
		// The program runs in its own memory on the calling thread; other
		// threads run programs at the same time.
		// Parsed shell/IDE route. Returns kNotIsolatedCommand only when a legacy route
        // may be considered (and that caller must still check boot policy).
        constexpr int32_t kNotIsolatedCommand = -4;
        bool IsIsolatedProgramName(const int8_t* path);
        // The name of a program bundled with KOs that RunIsolatedCommand
        // starts in Ring 3 (gfxdemo, top, ...), never a shell built-in: NAME
        // itself, or the one an 8.3 name of 8 characters cuts (hardware_info_app
        // for "hardware"). nullptr if none.
        const char* BundledCommand(const int8_t* name);
        int32_t RunIsolatedCommand(int32_t argc, const int8_t* const* argv,
                                   int8_t* out = nullptr, uint32_t capacity = 0, int32_t* code = nullptr,
                                   bool foreground = false, uint32_t* session_change = nullptr);
        int32_t RunCommand(const int8_t* cmdline, int8_t* out, uint32_t out_size, int32_t* exit_code);
		int32_t ReadProgram(const int8_t* command, uint8_t* buf, uint32_t maxLen,
		                    int8_t* outPath, uint32_t outSize);
		// Whether ReadProgram would find a file for this command (/bin/<cmd>.elf
		// or a path), so a shell can say "command not found" instead of
		// explaining why it may not run it.
		bool ProgramExists(const int8_t* command);
		// The shells' message for a command that is neither built in nor a program.
		void CommandNotFound(const int8_t* command, void (*write)(const int8_t*));
	}
}

#endif