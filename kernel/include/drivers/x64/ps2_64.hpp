#pragma once
// x86-64 PS/2 input (#388): the i8042's bytes into keys and pointer moves.
//
// - Keyboard: scancode set 1 (the controller translates set 2), E0
//   prefixes, make and break codes, Shift, Ctrl, Caps Lock; characters for
//   the US key positions (letters and digits are where they are on the ES
//   layout too; the shared layouts of kernel/drivers/keyboard come with the
//   common drivers, #389).
// - Mouse: standard 3-byte packets. Byte 0 must carry bit 3: a byte that
//   does not starts no packet (the stream resynchronizes). A packet with an
//   overflow bit set is dropped. Movement is 9-bit two's complement; the
//   mouse's Y grows upwards, the screen's downwards.
//
// Pure: kernel/arch/x86_64/drivers64.cpp and the host tests run the same code.
#include <common/types.hpp>

namespace kos::x64drv::ps2 {
using kos::common::int32_t;
using kos::common::uint8_t;
using kos::common::uint32_t;

struct Key {
    bool valid = false;      // a complete code
    bool pressed = false;
    bool extended = false;   // after E0
    uint8_t code = 0;        // set-1 make code, without E0
    char ch = 0;             // its character with the modifiers now, or 0
};

inline char UsChar(uint8_t code, bool shift) {
    static const char lower[0x3A] = {
        0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
        'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0, 'a', 's',
        'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
        'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' '};
    static const char upper[0x3A] = {
        0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
        'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0, 'A', 'S',
        'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
        'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' '};
    if (code >= 0x3A) return 0;
    return shift ? upper[code] : lower[code];
}
inline bool IsLetter(uint8_t code) {
    return (code >= 0x10 && code <= 0x19) || (code >= 0x1E && code <= 0x26) || (code >= 0x2C && code <= 0x32);
}

class Keyboard {
public:
    Key Feed(uint8_t b) {
        Key k;
        if (skip_) { --skip_; return k; }
        if (b == 0xE0) { e0_ = true; return k; }
        if (b == 0xE1) { skip_ = 5; return k; }          // Pause: E1 1D 45 E1 9D C5, no key
        // controller answers, not keys (0xAA, the self-test pass, is also
        // left Shift's break code: it is kept as a key)
        if (b == 0xFA || b == 0xFE || b == 0xEE || b == 0x00 || b == 0xFF) {
            e0_ = false;
            return k;
        }
        k.valid = true;
        k.extended = e0_;
        e0_ = false;
        k.pressed = !(b & 0x80);
        k.code = b & 0x7F;
        if (k.extended && (k.code == 0x2A || k.code == 0x36)) { k.valid = false; return k; }  // fake shifts
        switch (k.code) {
        case 0x2A: lshift_ = k.pressed; return k;
        case 0x36: rshift_ = k.pressed; return k;
        case 0x1D: ctrl_ = k.pressed; return k;
        case 0x3A: if (k.pressed && !k.extended) caps_ = !caps_; return k;
        default: break;
        }
        if (!k.pressed) return k;
        if (k.extended) {
            k.ch = k.code == 0x1C ? '\n' : k.code == 0x35 ? '/' : 0;   // keypad Enter and /
            return k;
        }
        const bool shift = lshift_ || rshift_;
        char c = UsChar(k.code, IsLetter(k.code) ? shift != caps_ : shift);
        if (ctrl_ && c >= 'a' && c <= 'z') c = char(c - 'a' + 1);
        else if (ctrl_ && c >= 'A' && c <= 'Z') c = char(c - 'A' + 1);
        k.ch = c;
        return k;
    }
    bool Shift() const { return lshift_ || rshift_; }
    bool Caps() const { return caps_; }
private:
    bool e0_ = false, lshift_ = false, rshift_ = false, ctrl_ = false, caps_ = false;
    uint8_t skip_ = 0;
};

struct Move {
    bool valid = false;
    int32_t dx = 0, dy = 0;      // screen directions: right, down
    uint8_t buttons = 0;         // bit 0 left, 1 right, 2 middle
};

class Mouse {
public:
    Move Feed(uint8_t b) {
        Move m;
        if (n_ == 0 && !(b & 0x08)) { ++resyncs_; return m; }   // not a first byte
        p_[n_++] = b;
        if (n_ < 3) return m;
        n_ = 0;
        if (p_[0] & 0xC0) { ++dropped_; return m; }              // overflow: the counts are wrong
        int32_t dx = p_[1], dy = p_[2];
        if (p_[0] & 0x10) dx -= 256;
        if (p_[0] & 0x20) dy -= 256;
        m.valid = true;
        m.dx = dx;
        m.dy = -dy;
        m.buttons = p_[0] & 7;
        return m;
    }
    uint32_t Resyncs() const { return resyncs_; }
    uint32_t Dropped() const { return dropped_; }
private:
    uint8_t p_[3] = {0, 0, 0};
    uint8_t n_ = 0;
    uint32_t resyncs_ = 0, dropped_ = 0;
};

// A pointer kept on the screen
inline int32_t Clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

}  // namespace kos::x64drv::ps2
