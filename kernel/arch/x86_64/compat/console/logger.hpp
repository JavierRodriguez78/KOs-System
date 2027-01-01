#pragma once
// x86-64 stand-in for the i386 logger (compat/README.md): lines on COM1.
namespace kos { namespace console {
class Logger {
public:
    static bool IsDebugEnabled() { return false; }
    static void Log(const char* msg);
    static void LogKV(const char* key, const char* value);
};
}}
