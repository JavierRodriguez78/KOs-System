// QEMU fw_cfg over I/O ports 0x510 (selector, 16-bit) and 0x511 (data).
// See QEMU docs/specs/fw_cfg.rst. Multi-byte directory fields are big-endian.

#include <drivers/qemu/fw_cfg.hpp>

using namespace kos::common;

namespace kos { namespace drivers { namespace qemu {

namespace {

constexpr uint16_t kSelectorPort = 0x510;
constexpr uint16_t kDataPort = 0x511;
constexpr uint16_t kKeySignature = 0x0000;
constexpr uint16_t kKeyFileDir = 0x0019;
constexpr uint32_t kNameBytes = 56;
constexpr uint32_t kMaxFiles = 4096;      // sanity bound on the directory walk

inline void Select(uint16_t key) { asm volatile("outw %0, %1" :: "a"(key), "Nd"(kSelectorPort)); }
inline uint8_t ReadByte() { uint8_t v; asm volatile("inb %1, %0" : "=a"(v) : "Nd"(kDataPort)); return v; }

uint32_t ReadBe32() {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v = (v << 8) | ReadByte();
    return v;
}
uint16_t ReadBe16() {
    uint16_t v = ReadByte();
    return (uint16_t)((v << 8) | ReadByte());
}

} // namespace

bool FwCfgPresent() {
    Select(kKeySignature);
    return ReadByte() == 'Q' && ReadByte() == 'E' && ReadByte() == 'M' && ReadByte() == 'U';
}

int32_t FwCfgRead(const char* name, char* buf, uint32_t max) {
    if (!name || !buf || max == 0 || !FwCfgPresent()) return -1;
    Select(kKeyFileDir);
    uint32_t count = ReadBe32();
    if (count > kMaxFiles) count = kMaxFiles;
    uint32_t size = 0;
    uint16_t key = 0;
    bool found = false;
    for (uint32_t f = 0; f < count; ++f) {
        const uint32_t fsize = ReadBe32();
        const uint16_t fkey = ReadBe16();
        (void)ReadBe16();                          // reserved
        char fname[kNameBytes];
        for (uint32_t i = 0; i < kNameBytes; ++i) fname[i] = (char)ReadByte();
        fname[kNameBytes - 1] = 0;
        if (found) continue;                       // keep reading: the stream is sequential
        uint32_t i = 0;
        while (name[i] && fname[i] == name[i]) ++i;
        if (name[i] == 0 && fname[i] == 0) { found = true; size = fsize; key = fkey; }
    }
    if (!found) return -1;
    Select(key);
    uint32_t n = size < max - 1 ? size : max - 1;
    for (uint32_t i = 0; i < n; ++i) buf[i] = (char)ReadByte();
    buf[n] = 0;
    return (int32_t)size;
}

}}} // namespace
