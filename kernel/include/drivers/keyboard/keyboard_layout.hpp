#ifndef KOS_DRIVERS_KEYBOARD_LAYOUT_HPP
#define KOS_DRIVERS_KEYBOARD_LAYOUT_HPP

#include <common/types.hpp>

// Which character each key gives: the keyboard's layout (kernel/docs/keyboard.md).
// Keys are set-1 make codes without the E0 prefix, as the PS/2 driver reads
// them; they name a key by its position. Only ASCII is produced: keys whose
// character is not ASCII (Spanish ñ, ç, ´, º, ¡ ...) give nothing yet.
namespace kos { namespace drivers { namespace keyboard { namespace layout {

enum class Layout : kos::common::uint8_t { US, ES };
constexpr Layout kDefault = Layout::ES;
constexpr kos::common::uint32_t kCount = 2;

Layout Current();
void Set(Layout layout);
// "US", "ES"; and back from a name, any case. False for an unknown name.
const char* Name(Layout layout);
bool FromName(const char* name, Layout& out);

// The character of a key with Shift and AltGr (right Alt) as they are, or 0.
// Letters give their capital with Shift; Ctrl is applied by the caller.
char Translate(kos::common::uint8_t code, bool shift, bool altgr);
char Translate(Layout layout, kos::common::uint8_t code, bool shift, bool altgr);

// The numeric keypad. Its keys 7 8 9 4 5 6 1 2 3 0 . (set-1 codes
// 0x47-0x53 without E0, but not 0x4A '-' and 0x4E '+') give digits while
// Num Lock is on and act as the navigation keys printed on them while it is
// off; Shift held swaps the two, as on a PC. Num Lock starts on (the
// firmware's choice is not kept: SeaBIOS leaves it off). The keypad's own
// / * - + and Enter, and its digits, are the same on every layout.
bool NumLock();
void SetNumLock(bool on);
// The digit or '.' of a keypad key, 0 for any other key
char KeypadDigit(kos::common::uint8_t code);
// Whether keypad keys give digits now, with Shift as it is
inline bool KeypadDigits(bool shift) { return NumLock() != shift; }

// The choice on the disk: /ETC/KEYBOARD.CFG, one line "layout=es". Load
// keeps the default when the file is missing or unreadable.
void Load();
bool Save();

}}}}

#endif
