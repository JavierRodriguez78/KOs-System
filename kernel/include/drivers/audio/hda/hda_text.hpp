#ifndef KOS_DRIVERS_AUDIO_HDA_TEXT_HPP
#define KOS_DRIVERS_AUDIO_HDA_TEXT_HPP

// A fixed-size text line for HDA diagnostics. No kernel or libc
// dependencies, so the host tests format exactly as the kernel does.

#include <common/types.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

class TextLine {
public:
    TextLine() { buf_[0] = 0; }
    TextLine& S(const char* s) { while (*s && len_ < kCap) buf_[len_++] = *s++; buf_[len_] = 0; return *this; }
    TextLine& C(char ch) { if (len_ < kCap) buf_[len_++] = ch; buf_[len_] = 0; return *this; }
    TextLine& U(kos::common::uint32_t v) {
        char t[11]; int n = 0;
        do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) C(t[--n]);
        return *this;
    }
    TextLine& H(kos::common::uint32_t v, int digits) {
        static const char k[] = "0123456789abcdef";
        S("0x");
        for (int i = digits - 1; i >= 0; --i) C(k[(v >> (4 * i)) & 0xF]);
        return *this;
    }
    const char* Str() const { return buf_; }
private:
    static constexpr kos::common::uint32_t kCap = 191;
    char buf_[kCap + 1];
    kos::common::uint32_t len_ = 0;
};

}}}} // namespace

#endif
