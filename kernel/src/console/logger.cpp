#include <console/logger.hpp>

namespace kos { 
	namespace console {
		bool Logger::s_debugEnabled = false;
		bool Logger::s_mutedTTY = false;
		volatile uint32_t Logger::s_mutedWord = 0;
		volatile uint32_t Logger::s_ttyWriters = 0;
	}
}

// Most implementations are inline in the header for simplicity.
