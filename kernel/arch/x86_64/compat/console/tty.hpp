#pragma once
// x86-64 stand-in for the i386 VGA TTY (compat/README.md): COM1 while
// kos64_fs_verbose is set, else nothing (the FAT32 driver's diagnostics).
#include <common/types.hpp>

extern "C" int kos64_fs_verbose;

namespace kos { namespace console {
class TTY {
public:
    static void Write(const kos::common::int8_t* s);
    static void PutChar(kos::common::int8_t c);
    static void WriteHex(kos::common::uint8_t v);
    static void SetColor(kos::common::uint8_t, kos::common::uint8_t) {}
    static void SetAttr(kos::common::uint8_t) {}
};
}}
