#pragma once
// x86-64 stand-in for the i386 kernel stdio (compat/README.md)
#include <common/types.hpp>

namespace kos { namespace sys {
int printf(const char* fmt, ...);
}}
